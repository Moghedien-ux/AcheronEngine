#pragma once

#include <Acheron/Core/JobSystem.h>
#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Parallel Instance Culler
    //
    // Frustum-culls a large list of instance bounds (props, foliage, clusters)
    // in parallel across the JobSystem, returning the compacted, sorted set of
    // visible instance ids — the CPU stage of GPU-driven rendering.
    // ---------------------------------------------------------------------------

    struct InstanceBounds
    {
        AABB bounds{};
        u32  id{ 0 };
    };

    class InstanceCuller final
    {
    public:
        // Returns sorted visible ids. jobs may be null (serial).
        static std::vector<u32> cull(
            const std::vector<InstanceBounds>& instances,
            const Mat4&                        viewProj,
            JobSystem*                         jobs = nullptr);
    };
}