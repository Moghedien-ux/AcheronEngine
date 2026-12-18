#include <Acheron/World/ExplosionDeformer.h>

#include <algorithm>
#include <cmath>

namespace acheron
{
    void ExplosionDeformer::stamp(std::vector<f32>& heights, u32 gridSize, f32 worldHalfExtent,
                                  f32 worldX, f32 worldZ, f32 radius, f32 depth, f32 falloff) noexcept
    {
        if (gridSize == 0 || heights.size() < static_cast<size_t>(gridSize) * gridSize) return;
        if (radius <= 0.0f || worldHalfExtent <= 0.0f) return;

        const f32 extent = worldHalfExtent * 2.0f;
        // World -> grid (continuous) coordinates.
        const f32 gx = (worldX + worldHalfExtent) / extent * static_cast<f32>(gridSize - 1);
        const f32 gz = (worldZ + worldHalfExtent) / extent * static_cast<f32>(gridSize - 1);
        const f32 cellsPerWorld = static_cast<f32>(gridSize - 1) / extent;
        const i32 rCells = static_cast<i32>(std::ceil(radius * cellsPerWorld)) + 1;

        const i32 cx = static_cast<i32>(std::floor(gx));
        const i32 cz = static_cast<i32>(std::floor(gz));

        for (i32 dz = -rCells; dz <= rCells; ++dz)
        {
            const i32 z = cz + dz;
            if (z < 0 || z >= static_cast<i32>(gridSize)) continue;
            for (i32 dx = -rCells; dx <= rCells; ++dx)
            {
                const i32 x = cx + dx;
                if (x < 0 || x >= static_cast<i32>(gridSize)) continue;

                const f32 wdx = (static_cast<f32>(x) - gx) / cellsPerWorld;
                const f32 wdz = (static_cast<f32>(z) - gz) / cellsPerWorld;
                const f32 dist = std::sqrt(wdx * wdx + wdz * wdz);
                if (dist >= radius) continue;

                const f32 t = 1.0f - (dist / radius);       // 1 at center -> 0 at rim
                const f32 w = std::pow(t, falloff);
                heights[static_cast<size_t>(z) * gridSize + x] -= depth * w;
            }
        }
    }
}