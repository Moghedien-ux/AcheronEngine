#pragma once

#include <Acheron/Content/HiZPyramid.h>
#include <Acheron/Core/Types.h>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Hi-Z Occlusion Culler
    //
    // Culls screen-space bounding rects against a Hi-Z depth pyramid: a rect is
    // occluded when the pyramid already contains something nearer over its
    // footprint. CPU mirror of the GPU Hi-Z occlusion used by the renderer.
    // ---------------------------------------------------------------------------

    struct ScreenRect
    {
        f32 x0{ 0.0f }, y0{ 0.0f }, x1{ 1.0f }, y1{ 1.0f }; // normalized [0,1]
        f32 depth{ 1.0f };                                   // normalized device depth (smaller = nearer)
        u32 id{ 0 };
    };

    class OcclusionCuller final
    {
    public:
        // Returns sorted ids of rects that are NOT occluded.
        static std::vector<u32> cull(const std::vector<ScreenRect>& rects, const HiZPyramid& hz);
    };
}