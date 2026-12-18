#include <Acheron/Content/VirtualTextureMipPlanner.h>

#include <algorithm>

namespace acheron
{
    std::vector<TexturePageCoord> VirtualTextureMipPlanner::plan(const TextureAssetInfo& tex,
                                                                 u32 textureId, f32 screenCoverage,
                                                                 u32 screenWidth, u32 screenHeight)
    {
        std::vector<TexturePageCoord> coords;
        const u32 mip = TextureStreamingPlanner::desiredMip(tex, screenCoverage, screenWidth, screenHeight);
        const u32 mipW = (std::max)(1u, tex.width >> mip);
        const u32 mipH = (std::max)(1u, tex.height >> mip);
        const u32 tile = (std::max)(1u, tex.tileSize);
        const u32 tilesX = (mipW + tile - 1u) / tile;
        const u32 tilesY = (mipH + tile - 1u) / tile;
        coords.reserve(static_cast<size_t>(tilesX) * tilesY);
        for (u32 y = 0; y < tilesY; ++y)
            for (u32 x = 0; x < tilesX; ++x)
                coords.push_back(TexturePageCoord{ textureId, mip, static_cast<i32>(x), static_cast<i32>(y) });
        return coords;
    }
}