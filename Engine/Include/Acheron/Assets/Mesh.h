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

        [[nodiscard]] const std::string& name() const noexcept { return m_name; }
        [[nodiscard]] const std::vector<Vertex>& vertices() const noexcept { return m_vertices; }
        [[nodiscard]] std::vector<Vertex>& verticesMutable() noexcept { return m_vertices; }
        [[nodiscard]] const std::vector<u32>& indices() const noexcept { return m_indices; }
        [[nodiscard]] const std::vector<SubMesh>& subMeshes() const noexcept { return m_subMeshes; }
        [[nodiscard]] const AABB& bounds() const noexcept { return m_bounds; }

        [[nodiscard]] u32 vertexCount() const noexcept { return static_cast<u32>(m_vertices.size()); }
        [[nodiscard]] u32 indexCount() const noexcept { return static_cast<u32>(m_indices.size()); }
        [[nodiscard]] bool isUploaded() const noexcept { return m_vertexBuffer.isValid() && m_indexBuffer.isValid(); }

        [[nodiscard]] D3D12_VERTEX_BUFFER_VIEW vertexBufferView() const noexcept;
        [[nodiscard]] D3D12_INDEX_BUFFER_VIEW indexBufferView() const noexcept;

    private:
        std::string m_name;
        std::vector<Vertex> m_vertices;
        std::vector<u32> m_indices;
        std::vector<SubMesh> m_subMeshes;
        std::vector<MorphTarget> m_morphTargets;
        AABB m_bounds{};

        mutable std::vector<TriangleBvhNode> m_bvhNodes;
        mutable std::vector<u32> m_bvhTriIndices;

        rhi::GpuBuffer m_vertexBuffer;
        rhi::GpuBuffer m_indexBuffer;
    };
}
