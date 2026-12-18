#pragma once

#include <Acheron/Content/TextureStreaming.h>
#include <Acheron/Core/Types.h>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Virtual Texture Mip Planner
    //
    // Chooses the desired mip from screen coverage (texel:pixel density) and
    // emits the virtual-texture page coords at that mip, bridging the streaming
    // planner to the VT page table / feedback.
    // ---------------------------------------------------------------------------

    class VirtualTextureMipPlanner final
    {
    public:
        // textureId is filled into each coord; tile coords cover the mip.
        static std::vector<TexturePageCoord> plan(const TextureAssetInfo& tex, u32 textureId,
                                                  f32 screenCoverage, u32 screenWidth, u32 screenHeight);
    };
}