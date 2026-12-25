#pragma once

#include <Acheron/Gfx/GfxCommon.h>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace acheron
{
    class JobSystem;
}

namespace acheron::content
{
    // How a texture's texels are interpreted; decides the cooked format and mip filter.
    enum class TextureKind : u8
    {
        Color  = 0,  // sRGB colour (+ optional alpha)          -> BC1 / BC3 sRGB
        Linear = 1,  // linear data (metal/roughness, masks)     -> BC1 / BC3
        Normal = 2,  // tangent-space normal map (xy used)       -> BC5, renormalized mips
    };

    // ---------------------------------------------------------------------------------
    // Cooked texture file (.achtex): a header followed by the full mip chain, finest mip
    // first, each mip stored as tightly packed rows of blocks. Written by cookTexture(),
    // read mip by mip by the TextureStreamer.
    // ---------------------------------------------------------------------------------
    inline constexpr u32 kCookedTextureMagic   = 0x58455441;  // 'ATEX'
    inline constexpr u32 kCookedTextureVersion = 1;
    inline constexpr u32 kCookedMaxMips        = 16;

    struct CookedTextureHeader
    {
        u32 magic{ kCookedTextureMagic };
        u32 version{ kCookedTextureVersion };
        u32 format{ 0 };      // DXGI_FORMAT
        u32 width{ 0 }, height{ 0 }, mipCount{ 0 };
        u32 blockBytes{ 0 };  // bytes per 4x4 block (BC) or per texel (uncompressed)
        u32 blockDim{ 1 };    // 4 for block-compressed formats, 1 otherwise
        struct Mip
        {
            u64 offset{ 0 };  // from the start of the file
            u32 size{ 0 };
            u32 rowPitch{ 0 };  // bytes per row of blocks
            u32 rows{ 0 };      // rows of blocks
            u32 width{ 0 }, height{ 0 };
            u32 tiled{ 0 };     // T10.7: 1 = stored as 64 KiB tiles, row by row; rows of blocks inside a tile
        } mips[kCookedMaxMips]{};
    };
    static_assert(sizeof(CookedTextureHeader) == 32 + 32 * kCookedMaxMips);

    // Builds the mip chain, block-compresses it and writes `out` (atomically, via a temp
    // file). `rgba` is width*height RGBA8. Uses the job system for the heavy loops.
    bool cookTexture(const u8* rgba, u32 width, u32 height, TextureKind kind, const std::filesystem::path& out,
                     JobSystem* jobs, std::string* error = nullptr);

    // T16.8: gives every texel in a hole (alpha below a half) the colour of the solid ones around it, so the black many pictures
    // have there does not darken leaves in the coarser mips.
    void fillCutoutColor(std::vector<u8>& rgba, u32 width, u32 height);
    [[nodiscard]] std::string checkCutoutFill();  // self-test: empty = fine

    // T10.7: power-of-two textures from this size on are stored as tiles, so the streamer can load the visible
    // parts of a mip on their own. One tile is the 64 KiB standard tile shape of a D3D12 reserved resource.
    inline constexpr u32 kTiledTextureMinSize = 8192;
    inline constexpr u32 kTextureTileBytes    = 65536;
    [[nodiscard]] inline bool wantsTiledLayout(u32 width, u32 height)
    {
        return (width & (width - 1)) == 0 && (height & (height - 1)) == 0 && width >= 1024 && height >= 1024 &&
               (width >= kTiledTextureMinSize || height >= kTiledTextureMinSize);
    }
    struct TextureTileShape { u32 width{ 0 }, height{ 0 }; };  // texels
    [[nodiscard]] inline TextureTileShape textureTileShape(u32 blockBytes, u32 blockDim)
    {
        if (blockDim == 4) return blockBytes == 8 ? TextureTileShape{ 512, 256 } : TextureTileShape{ 256, 256 };
        return { 128, 128 };  // 4 bytes per texel
    }

    // Fills RGBA8 rows [y0, y1) of the source image; called from several threads for different rows.
    using TextureRowSource = std::function<void(u32 y0, u32 y1, u8* rgba)>;

    // Cooks a tiled power-of-two texture from rows, a strip of tiles at a time: memory use stays around 200 MiB
    // for 16384 x 16384, where the whole image and its float mips would need over 5 GiB.
    bool cookTextureTiled(u32 width, u32 height, TextureKind kind, bool alpha, const TextureRowSource& rows, const std::filesystem::path& out,
                          JobSystem* jobs, std::string* error = nullptr);

    // A mip of a cooked file as plain rows of blocks (copies linear mips unchanged).
    std::vector<u8> linearMip(const CookedTextureHeader& header, u32 mip, const u8* data);

    // Pak offsets are relative on disk, absolute after reading. Loose files are contiguous.
    // T15.2: mips stored as tiles start on a storage block, so that a tile is one block; the rest on a disk sector.
    inline constexpr u64 kPakMipAlignment = 4096, kPakTileAlignment = 65536;
    [[nodiscard]] constexpr u64 pakMipOffset(u64 end, bool tiled) noexcept
    {
        const u64 a = tiled ? kPakTileAlignment : kPakMipAlignment;
        return (end + a - 1) & ~(a - 1);
    }
    bool readCookedHeader(const std::filesystem::path& file, CookedTextureHeader& header, u64 base = 0, u64 length = 0);

    // %LOCALAPPDATA%/AcheronEngine/DerivedDataCache (outside any synced project folder).
    [[nodiscard]] std::filesystem::path derivedDataDirectory();
    // DerivedDataCache/Textures/<asset id>_<source hash>.achtex
    [[nodiscard]] std::filesystem::path cookedTexturePath(u64 assetId, u64 sourceHash, TextureKind kind);

    [[nodiscard]] u64 hashBytes(const void* data, usize size, u64 seed = 0xCBF29CE484222325ull);

    // Block encoders (4x4 texels). Exposed for tests and tools.
    void encodeBC1(const u8 rgba[64], u8 out[8]);
    void encodeBC4(const u8 values[16], u8 out[8]);
    // Self-test: a tiled cook holds the same blocks as a plain one. Empty when it passes.
    [[nodiscard]] std::string checkTiledCook();
}
