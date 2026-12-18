#pragma once

#include <Acheron/Core/Types.h>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Hi-Z Depth Pyramid
    //
    // Builds a max-reduction mip pyramid over a screen-space depth buffer (the
    // "Hi-Z" used by GPU occlusion culling / screen-space shadow & reflection
    // marching). Pure CPU so the same builder serves the offline occlusion bake
    // and a runtime readback path.
    // ---------------------------------------------------------------------------

    struct HiZPyramid
    {
        u32 width{ 0 };
        u32 height{ 0 };
        u32 levels{ 0 };
        std::vector<f32> data;    // mip 0 first, then successively halved mips
        std::vector<u32>  offsets; // start index of each mip within data

        [[nodiscard]] bool valid() const noexcept { return levels > 0 && !data.empty(); }
        [[nodiscard]] u32 levelWidth(u32 mip) const noexcept;
        [[nodiscard]] u32 levelHeight(u32 mip) const noexcept;

        // Max depth in the 1x1 texel at (x,y) of the given mip (clamped).
        [[nodiscard]] f32 sampleMax(u32 mip, u32 x, u32 y) const noexcept;

        // Conservative occlusion test: is a screen-space rect at normalized
        // depth `depth` (0..1, smaller = nearer) hidden by the pyramid?
        [[nodiscard]] bool occluded(u32 mip, f32 x0, f32 y0, f32 x1, f32 y1, f32 depth) const noexcept;

        static HiZPyramid build(const std::vector<f32>& depth, u32 width, u32 height);
    };
}