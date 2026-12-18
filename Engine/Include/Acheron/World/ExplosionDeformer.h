#pragma once

#include <Acheron/Core/Types.h>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Explosion Terrain Deformer
    //
    // Stamps radial craters into a square heightfield (row-major gridSize^2)
    // for real-time deformable terrain from blasts and impacts.
    // ---------------------------------------------------------------------------

    class ExplosionDeformer final
    {
    public:
        // heights: gridSize*gridSize row-major, covering world [-half, half] on X/Z.
        // Subtracts depth*falloff-weighted amount inside radius of (worldX, worldZ).
        static void stamp(std::vector<f32>& heights, u32 gridSize, f32 worldHalfExtent,
                          f32 worldX, f32 worldZ, f32 radius, f32 depth, f32 falloff = 1.5f) noexcept;
    };
}