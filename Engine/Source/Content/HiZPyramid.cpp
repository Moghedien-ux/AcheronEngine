#include <Acheron/Content/HiZPyramid.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace acheron
{
    u32 HiZPyramid::levelWidth(u32 mip) const noexcept
    {
        u32 w = width;
        for (u32 i = 0; i < mip && w > 1; ++i) w = (w > 1) ? w / 2 : 1;
        return w;
    }

    u32 HiZPyramid::levelHeight(u32 mip) const noexcept
    {
        u32 h = height;
        for (u32 i = 0; i < mip && h > 1; ++i) h = (h > 1) ? h / 2 : 1;
        return h;
    }

    f32 HiZPyramid::sampleMax(u32 mip, u32 x, u32 y) const noexcept
    {
        if (mip >= levels) return 0.0f;
        const u32 w = levelWidth(mip);
        const u32 h = levelHeight(mip);
        if (x >= w) x = w - 1;
        if (y >= h) y = h - 1;
        return data[offsets[mip] + static_cast<usize>(y) * w + x];
    }

    bool HiZPyramid::occluded(u32 mip, f32 x0, f32 y0, f32 x1, f32 y1, f32 depth) const noexcept
    {
        if (mip >= levels) return false;
        const u32 w = levelWidth(mip);
        const u32 h = levelHeight(mip);
        i32 px0 = static_cast<i32>(std::floor(x0 * static_cast<f32>(w)));
        i32 py0 = static_cast<i32>(std::floor(y0 * static_cast<f32>(h)));
        i32 px1 = static_cast<i32>(std::ceil(x1 * static_cast<f32>(w)));
        i32 py1 = static_cast<i32>(std::ceil(y1 * static_cast<f32>(h)));
        px0 = std::clamp(px0, 0, static_cast<i32>(w) - 1);
        py0 = std::clamp(py0, 0, static_cast<i32>(h) - 1);
        px1 = std::clamp(px1, 0, static_cast<i32>(w) - 1);
        py1 = std::clamp(py1, 0, static_cast<i32>(h) - 1);

        const u32 base = offsets[mip];
        f32 maxDepth = -std::numeric_limits<f32>::infinity();
        for (i32 yy = py0; yy <= py1; ++yy)
            for (i32 xx = px0; xx <= px1; ++xx)
                maxDepth = (std::max)(maxDepth, data[base + static_cast<usize>(yy) * w + xx]);
        // depth is normalized device depth (smaller = nearer). If something
        // already in the buffer is nearer than the query, the rect is occluded.
        return maxDepth < depth;
    }

    HiZPyramid HiZPyramid::build(const std::vector<f32>& depth, u32 width, u32 height)
    {
        HiZPyramid p;
        p.width = width;
        p.height = height;
        if (width == 0 || height == 0 || depth.size() < static_cast<usize>(width) * height)
            return p;

        p.offsets.push_back(0);
        p.data.insert(p.data.end(), depth.begin(), depth.begin() + static_cast<std::ptrdiff_t>(width) * height);

        u32 cw = width;
        u32 ch = height;
        while (cw > 1 || ch > 1)
        {
            const u32 nw = (cw > 1) ? cw / 2 : 1;
            const u32 nh = (ch > 1) ? ch / 2 : 1;
            const u32 srcBase = p.offsets.back();
            const u32 dstBase = static_cast<u32>(p.data.size());
            for (u32 y = 0; y < nh; ++y)
            {
                for (u32 x = 0; x < nw; ++x)
                {
                    f32 m = -std::numeric_limits<f32>::infinity();
                    for (u32 dy = 0; dy < 2; ++dy)
                    {
                        for (u32 dx = 0; dx < 2; ++dx)
                        {
                            const u32 sx = std::min(cw - 1, x * 2 + dx);
                            const u32 sy = std::min(ch - 1, y * 2 + dy);
                            m = (std::max)(m, p.data[srcBase + static_cast<usize>(sy) * cw + sx]);
                        }
                    }
                    p.data.push_back(m);
                }
            }
            (void)dstBase;
            p.offsets.push_back(static_cast<u32>(p.data.size()) - nw * nh);
            cw = nw;
            ch = nh;
        }
        p.levels = static_cast<u32>(p.offsets.size());
        return p;
    }
}