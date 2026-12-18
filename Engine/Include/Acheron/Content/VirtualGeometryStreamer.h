#pragma once

#include <Acheron/Core/Types.h>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Virtual Geometry LOD Streamer
    //
    // Chooses which LOD of a virtual-geometry mesh to stream in for the current
    // frame based on its projected screen coverage and a triangle budget — the
    // policy that drives clusterized LOD selection at runtime.
    // ---------------------------------------------------------------------------

    class VirtualGeometryStreamer final
    {
    public:
        // triangleCounts[0] is the finest LOD; each subsequent entry is coarser.
        // screenCoverage is the mesh's fraction of the screen (0..1).
        // Returns the chosen LOD index.
        static u32 selectLod(
            const std::vector<u32>& triangleCounts,
            f32                     screenCoverage,
            u32                     triangleBudget);
    };
}