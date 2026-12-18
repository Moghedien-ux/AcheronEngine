#pragma once

#include <Acheron/Content/MeshOptimizer.h>
#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Virtual Geometry Cluster Culler
    //
    // Runtime side of the virtual-geometry pipeline: given a MeshClusterSet
    // (produced by MeshOptimizer) and a camera view-projection matrix, return
    // the set of cluster indices whose bounds survive frustum culling. This is
    // the CPU pass that feeds GPU-driven cluster submission (ExecuteIndirect).
    // ---------------------------------------------------------------------------

    class ClusterCuller final
    {
    public:
        // viewProj is a row-vector (DirectX) world->clip matrix (v * M).
        static std::vector<u32> cull(const MeshClusterSet& set, const Mat4& viewProj);

        // Conservative point-vs-frustum test (used by cull and tests).
        static bool isVisible(const AABB& bounds, const Mat4& viewProj);
    };
}