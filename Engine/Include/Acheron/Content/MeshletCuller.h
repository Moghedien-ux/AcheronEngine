#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Meshlet / Cluster Culler
    //
    // CPU mirror of the GPU cluster-cull pass: culls meshlets (clusters) whose
    // bounding sphere lies outside the camera frustum, producing the visible
    // meshlet list that feeds indirect draws / the mesh-shader stage.
    // ---------------------------------------------------------------------------

    struct MeshletBounds
    {
        Vec3 center{ Vec3::zero() };
        f32  radius{ 1.0f };
        u32  meshletId{ 0 };
    };

    class MeshletCuller final
    {
    public:
        // Returns sorted ids of meshlets whose bounds intersect the frustum.
        static std::vector<u32> cull(const std::vector<MeshletBounds>& meshlets, const Frustum& frustum) noexcept;
    };
}