#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <Acheron/RHI/D3D12Buffer.h>
#include <string>
#include <vector>

namespace acheron
{
    struct Vertex
    {
        Vec3 position{ 0.0f };
        Vec3 normal{ 0.0f, 1.0f, 0.0f };
        Vec4 tangent{ 1.0f, 0.0f, 0.0f, 1.0f }; // xyz: tangent, w: handedness sign
        Vec2 texCoord{ 0.0f, 0.0f };
        Vec4 color{ 1.0f, 1.0f, 1.0f, 1.0f };
        u32  boneIndices[4]{ 0, 0, 0, 0 };
        Vec4 boneWeights{ 1.0f, 0.0f, 0.0f, 0.0f };
    };

    struct SubMesh
    {
        std::string name{ "Default" };
        u32 indexStart{ 0 };
        u32 indexCount{ 0 };
        u32 materialSlot{ 0 };
        std::string defaultMaterialName;
        AABB bounds{};
    };

    // Acheron 9.0: glTF Morph Target / Facial Blendshape Delta Stream
    struct MorphTarget
    {
        std::string name;
        std::vector<Vec3> positionDeltas;
        std::vector<Vec3> normalDeltas;
    };

    // Acheron 9.0: Compact Local-Space Triangle BVH Node for Exact Mesh Colliders
    struct TriangleBvhNode
    {
        AABB bounds{};
        u32 leftFirst{ 0 }; // If triCount > 0: first tri index in m_bvhTriIndices; else left child node index (right = left + 1)
        u32 triCount{ 0 };
    };

    // Acheron 12.5: Hardware Mesh-Shader Cluster & Culling Descriptors (GPU-aligned)
    struct alignas(16) GpuMeshlet
    {
        u32 vertexOffset{ 0 };
        u32 triangleOffset{ 0 };
        u32 vertexCount{ 0 };
        u32 triangleCount{ 0 };
        u32 lodLevel{ 0 };
        u32 submeshIndex{ 0 };
        u32 pad0{ 0 };
        u32 pad1{ 0 };
    };

    struct alignas(16) GpuMeshletCullData
    {
        Vec4 boundSphere{ 0.0f, 0.0f, 0.0f, 0.0f }; // xyz: local center, w: radius
        Vec4 normalCone{ 0.0f, 1.0f, 0.0f, 2.0f };  // xyz: cone axis, w: sin(halfAngle) (>= 0.99 disables cone cull)
        Vec4 lodMetrics{ 0.0f, 1e30f, 0.0f, 0.0f }; // x: lodError, y: parentError, z: maxRadius, w: hash
    };

    struct SubMeshMeshletRange
    {
        u32 firstMeshlet{ 0 };
        u32 meshletCount{ 0 };
        u32 lodCount{ 1 };
    };

    class Mesh final : NonCopyable
    {
    public:
        explicit Mesh(std::string name = "Mesh") : m_name(std::move(name)) {}

        void setGeometry(std::vector<Vertex> vertices, std::vector<u32> indices);
        void clearSubMeshes() { m_subMeshes.clear(); }
        void addSubMesh(SubMesh sm) { m_subMeshes.push_back(std::move(sm)); }

        // Morph Targets (glTF Blendshapes)
        void addMorphTarget(MorphTarget target) { m_morphTargets.push_back(std::move(target)); }
        [[nodiscard]] const std::vector<MorphTarget>& morphTargets() const noexcept { return m_morphTargets; }
        void evaluateMorphedVertices(const std::vector<f32>& weights, std::vector<Vertex>& outVerts) const;

        // Exact Triangle-Mesh BVH Acceleration Structure (for complex glTF ruins, arches & cliffs)
        void buildTriangleBvh() const;
        [[nodiscard]] bool hasTriangleBvh() const noexcept { return !m_bvhNodes.empty(); }
        [[nodiscard]] bool raycastTrianglesLocal(const Ray& localRay, f32 maxT, f32& outT, Vec3& outNormal) const;

        void calculateNormals();
        void calculateTangents();
        void calculateBounds();

        void uploadToGpu(rhi::D3D12Device& device);
        void buildMeshlets();

        [[nodiscard]] const std::string& name() const noexcept { return m_name; }
        [[nodiscard]] const std::vector<Vertex>& vertices() const noexcept { return m_vertices; }
        [[nodiscard]] const std::vector<Vertex>& extraLodVertices() const noexcept { return m_extraLodVertices; }
        [[nodiscard]] std::vector<Vertex>& verticesMutable() noexcept { return m_vertices; }
        [[nodiscard]] const std::vector<u32>& indices() const noexcept { return m_indices; }
        [[nodiscard]] const std::vector<SubMesh>& subMeshes() const noexcept { return m_subMeshes; }
        [[nodiscard]] const AABB& bounds() const noexcept { return m_bounds; }

        [[nodiscard]] u32 vertexCount() const noexcept { return static_cast<u32>(m_vertices.size()); }
        [[nodiscard]] u32 indexCount() const noexcept { return static_cast<u32>(m_indices.size()); }
        [[nodiscard]] bool isUploaded() const noexcept { return m_vertexBuffer.isValid() && m_indexBuffer.isValid(); }
        [[nodiscard]] bool hasMeshlets() const noexcept { return !m_meshlets.empty() && m_meshletBuffer.isValid(); }
        [[nodiscard]] u32 meshletCount() const noexcept { return static_cast<u32>(m_meshlets.size()); }
        [[nodiscard]] const std::vector<GpuMeshlet>& meshlets() const noexcept { return m_meshlets; }
        [[nodiscard]] const std::vector<GpuMeshletCullData>& meshletCullData() const noexcept { return m_meshletCullData; }
        [[nodiscard]] const std::vector<u32>& meshletVertices() const noexcept { return m_meshletVertices; }
        [[nodiscard]] const std::vector<u32>& meshletTriangles() const noexcept { return m_meshletTriangles; }
        [[nodiscard]] SubMeshMeshletRange subMeshMeshletRange(u32 submeshIdx) const noexcept;

        [[nodiscard]] D3D12_VERTEX_BUFFER_VIEW vertexBufferView() const noexcept;
        [[nodiscard]] D3D12_INDEX_BUFFER_VIEW indexBufferView() const noexcept;
        [[nodiscard]] D3D12_GPU_VIRTUAL_ADDRESS meshletVertexPoolGpuAddress() const noexcept;
        [[nodiscard]] D3D12_GPU_VIRTUAL_ADDRESS meshletBufferGpuAddress() const noexcept { return m_meshletBuffer.gpuAddress(); }
        [[nodiscard]] D3D12_GPU_VIRTUAL_ADDRESS meshletCullBufferGpuAddress() const noexcept { return m_meshletCullBuffer.gpuAddress(); }
        [[nodiscard]] D3D12_GPU_VIRTUAL_ADDRESS meshletVertBufferGpuAddress() const noexcept { return m_meshletVertBuffer.gpuAddress(); }
        [[nodiscard]] D3D12_GPU_VIRTUAL_ADDRESS meshletTriBufferGpuAddress() const noexcept { return m_meshletTriBuffer.gpuAddress(); }

    private:
        std::string m_name;
        std::vector<Vertex> m_vertices;
        std::vector<u32> m_indices;
        std::vector<SubMesh> m_subMeshes;
        std::vector<MorphTarget> m_morphTargets;
        AABB m_bounds{};

        mutable std::vector<TriangleBvhNode> m_bvhNodes;
        mutable std::vector<u32> m_bvhTriIndices;

        // Multi-LOD Hardware Meshlet Hierarchy
        std::vector<Vertex> m_extraLodVertices;
        std::vector<GpuMeshlet> m_meshlets;
        std::vector<GpuMeshletCullData> m_meshletCullData;
        std::vector<u32> m_meshletVertices;
        std::vector<u32> m_meshletTriangles;
        std::vector<SubMeshMeshletRange> m_subMeshMeshletRanges;

        rhi::GpuBuffer m_vertexBuffer;
        rhi::GpuBuffer m_indexBuffer;
        rhi::GpuBuffer m_meshletVertexPoolBuffer;
        rhi::GpuBuffer m_meshletBuffer;
        rhi::GpuBuffer m_meshletCullBuffer;
        rhi::GpuBuffer m_meshletVertBuffer;
        rhi::GpuBuffer m_meshletTriBuffer;
    };
}
