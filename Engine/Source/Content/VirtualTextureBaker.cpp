#include <Acheron/Content/VirtualTextureBaker.h>

namespace acheron
{
    std::vector<VtPage> VirtualTextureBaker::bake(const std::vector<u8>& image, u32 width,
                                                  u32 height, u32 tileSize)
    {
        std::vector<VtPage> pages;
        if (tileSize == 0u || width < tileSize || height < tileSize) return pages;
        if (image.size() < static_cast<size_t>(width) * height * 4u) return pages;

        const u32 tilesX = width / tileSize;
        const u32 tilesY = height / tileSize;
        pages.reserve(static_cast<size_t>(tilesX) * tilesY);

        for (u32 ty = 0; ty < tilesY; ++ty)
        {
            for (u32 tx = 0; tx < tilesX; ++tx)
            {
                VtPage p;
                p.tileX = tx;
                p.tileY = ty;
                p.pixels.resize(static_cast<size_t>(tileSize) * tileSize * 4u);
                for (u32 row = 0; row < tileSize; ++row)
                {
                    const u8* src = image.data() + (static_cast<size_t>(ty * tileSize + row) * width + tx * tileSize) * 4u;
                    u8* dst = p.pixels.data() + static_cast<size_t>(row) * tileSize * 4u;
                    for (u32 col = 0; col < tileSize * 4u; ++col) dst[col] = src[col];
                }
                pages.push_back(std::move(p));
            }
        }
        return pages;
    }
}