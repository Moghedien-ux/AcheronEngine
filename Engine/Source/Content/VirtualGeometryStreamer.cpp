#include <Acheron/Content/VirtualGeometryStreamer.h>

#include <algorithm>

namespace acheron
{
    u32 VirtualGeometryStreamer::selectLod(
        const std::vector<u32>& triangleCounts,
        f32                     screenCoverage,
        u32                     triangleBudget)
    {
        const usize n = triangleCounts.size();
        if (n == 0) return 0;
        if (n == 1) return 0;

        const f32 cov = std::clamp(screenCoverage, 0.0f, 1.0f);
        const f32 desired = cov * static_cast<f32>(triangleCounts[0]);

        // Coarsest LOD whose triangle count still meets the desired density.
        u32 chosen = static_cast<u32>(n - 1);
        for (usize i = 0; i < n; ++i)
        {
            if (static_cast<f32>(triangleCounts[i]) >= desired)
                chosen = static_cast<u32>(i);
        }

        // Enforce the triangle budget: fall back to the finest LOD that fits.
        if (triangleCounts[chosen] > triangleBudget)
        {
            u32 fit = static_cast<u32>(n - 1);
            bool found = false;
            for (usize i = 0; i < n; ++i)
            {
                if (triangleCounts[i] <= triangleBudget)
                {
                    fit = static_cast<u32>(i);
                    found = true;
                    break;
                }
            }
            chosen = found ? fit : static_cast<u32>(n - 1);
        }
        return chosen;
    }
}