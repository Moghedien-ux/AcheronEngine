#include <Acheron/Content/OcclusionCuller.h>

#include <algorithm>
#include <cmath>

namespace acheron
{
    std::vector<u32> OcclusionCuller::cull(const std::vector<ScreenRect>& rects, const HiZPyramid& hz)
    {
        std::vector<u32> visible;
        visible.reserve(rects.size());
        if (!hz.valid()) // no depth -> everything visible
        {
            for (const ScreenRect& r : rects) visible.push_back(r.id);
            std::sort(visible.begin(), visible.end());
            return visible;
        }

        for (const ScreenRect& r : rects)
        {
            // Pick a mip where the rect spans roughly one texel (reduces work,
            // keeps the test conservative).
            const f32 w = std::max(1e-4f, r.x1 - r.x0);
            const f32 h = std::max(1e-4f, r.y1 - r.y0);
            const f32 rectPx = std::min(w * static_cast<f32>(hz.width), h * static_cast<f32>(hz.height));
            u32 mip = 0;
            if (rectPx < 1.0f)
            {
                mip = static_cast<u32>(std::clamp(std::floor(std::log2(1.0f / rectPx)), 0.0f,
                                                  static_cast<f32>(hz.levels - 1u)));
            }

            if (!hz.occluded(mip, r.x0, r.y0, r.x1, r.y1, r.depth))
                visible.push_back(r.id);
        }

        std::sort(visible.begin(), visible.end());
        return visible;
    }
}