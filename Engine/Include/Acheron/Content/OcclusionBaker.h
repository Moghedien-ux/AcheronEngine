#pragma once

#include <Acheron/Assets/Mesh.h>
#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <cstdint>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Software Occlusion / Potentially Visible Set (PVS) Baker
    //
    // Offline visibility tooling: given a set of world cells and occluder
    // geometry, bake the cell-to-cell Potentially Visible Set by shooting rays
    // between cell centres against a triangle BVH. The runtime then uses the
    // PVS to skip whole cells that cannot be seen (a cheap, deterministic
    // complement to the GPU Hi-Z occlusion already in the renderer).
    // ---------------------------------------------------------------------------

    struct OcclusionCell
    {
        AABB bounds{};
        Vec3 center() const noexcept { return bounds.center(); }
    };

    struct OcclusionBakeOptions
    {
        f32  maxVisibilityDistance{ 1000.0f };
        f32  rayEpsilon{ 0.05f };
        bool includeSelf{ true };
    };

    class OcclusionBaker final
    {
    public:
        // Returns pvs[i] = sorted list of cell indices potentially visible from i.
        static std::vector<std::vector<u32>> bakePvs(
            const std::vector<OcclusionCell>& cells,
            const std::vector<Vertex>&        occluderVertices,
            const std::vector<u32>&           occluderIndices,
            const OcclusionBakeOptions&       options);

        // Single ray visibility query (used by the runtime portal/occluder test).
        static bool isVisible(
            const Vec3& from,
            const Vec3& to,
            const std::vector<Vertex>& occluderVertices,
            const std::vector<u32>&    occluderIndices,
            const OcclusionBakeOptions& options);
    };
}