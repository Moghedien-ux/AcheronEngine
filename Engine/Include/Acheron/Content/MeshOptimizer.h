#pragma once

#include <Acheron/Assets/Mesh.h>
#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <cstdint>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Virtual Geometry Cook Toolchain
    //
    // Offline (cook-time) tooling that turns authored source meshes into the
    // GPU-driven render representation used by the runtime:
    //   * Quadric-Error-Metric (QEM) edge-collapse LOD chain generation.
    //   * Spatial cluster decomposition + cluster BVH for GPU cluster culling
    //     (Acheron's virtualized geometry pipeline).
    //
    // Everything here is pure CPU and deterministic so it can run inside the
    // content cooker, the editor "Build Virtual Geometry" command, or unit
    // tests without a D3D12 device.
    // ---------------------------------------------------------------------------

    struct SimplifiedMesh
    {
        std::vector<Vertex> vertices;
        std::vector<u32>    indices;
        f32                 normalizedError{ 0.0f }; // accumulated QEM error / original bounds diagonal
        u32                 sourceTriangleCount{ 0 };
    };

    struct MeshLodOptions
    {
        f32  targetTriangleRatio{ 0.5f }; // fraction of source triangles to keep
        f32  maxCollapseError{ 1.0f };    // clamp: stop early if normalized error exceeds this
        bool weldByPosition{ true };      // merge coincident vertices before collapsing
        u32  maxIterations{ 4000000u };   // hard safety cap
    };

    // One leaf cluster of the virtual geometry hierarchy.
    struct MeshCluster
    {
        AABB bounds{};
        u32  triangleStart{ 0 }; // index into MeshClusterSet::triangleRemap
        u32  triangleCount{ 0 };
        u32  lod{ 0 };
    };

    struct MeshClusterSet
    {
        std::vector<MeshCluster>     clusters;      // leaf clusters, ordered by BVH leaf traversal
        std::vector<u32>             triangleRemap; // original triangle index for each cluster slot
        std::vector<TriangleBvhNode> clusterBvh;    // BVH over clusters (leaf.triCount == cluster count)
        AABB                         bounds{};
        u32                          sourceTriangleCount{ 0 };

        [[nodiscard]] bool empty() const noexcept { return clusters.empty(); }
    };

    class MeshOptimizer final
    {
    public:
        // Generate a single simplified LOD at the requested triangle ratio.
        // Returns the simplified geometry plus the normalized QEM error.
        static SimplifiedMesh simplify(
            const std::vector<Vertex>& vertices,
            const std::vector<u32>&    indices,
            const MeshLodOptions&      options);

        // Build a full LOD chain. ratios are fractions of the *source* triangle
        // count (e.g. {1.0, 0.5, 0.25, 0.125}). ratios[0] is expected to be 1.0.
        static std::vector<SimplifiedMesh> buildLodChain(
            const std::vector<Vertex>& vertices,
            const std::vector<u32>&    indices,
            const std::vector<f32>&    ratios);

        // Decompose a mesh into spatial clusters for GPU-driven cluster culling.
        static MeshClusterSet buildClusters(
            const std::vector<Vertex>& vertices,
            const std::vector<u32>&    indices,
            u32                        maxTrianglesPerCluster = 128);

        // Convenience overloads operating directly on a Mesh.
        static SimplifiedMesh simplifyMesh(const Mesh& mesh, const MeshLodOptions& options);
        static MeshClusterSet buildClustersForMesh(const Mesh& mesh, u32 maxTrianglesPerCluster = 128);
    };
}