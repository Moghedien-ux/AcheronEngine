#pragma once

#include <Acheron/Core/Types.h>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Virtual Texture Baker
    //
    // Splits a source RGBA8 image into fixed-size virtual-texture pages (tiles)
    // at cook time, producing the page atlas the runtime VT sampler reads.
    // ---------------------------------------------------------------------------

    struct VtPage
    {
        u32 tileX{ 0 };
        u32 tileY{ 0 };
        std::vector<u8> pixels; // tileSize*tilesize*4 RGBA8
    };

    class VirtualTextureBaker final
    {
    public:
        // image: width*height*4 RGBA8. tileSize should divide width/height.
        static std::vector<VtPage> bake(const std::vector<u8>& image, u32 width, u32 height, u32 tileSize);
    };
}