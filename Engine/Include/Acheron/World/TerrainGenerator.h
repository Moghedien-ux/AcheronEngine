#pragma once
// T11.1: makes a large terrain on the GPU (Shaders/World/TerrainGen.hlsl) and writes it as a tile pyramid.

#include <Acheron/Core/Types.h>
#include <Acheron/Gfx/GfxDevice.h>
#include <filesystem>
#include <memory>
#include <string>

namespace acheron::world
{
    struct TerrainSettings
    {
        u32 tilesPerSide{ 128 };    // level 0 tiles of 128 m: 16 = 2 km .. 128 = 16 km
        u32 seed{ 7 };
        f32 maxHeight{ 1500.0f };   // m, about the highest peaks before erosion
        f32 featureSize{ 4200.0f }; // m, distance between mountain chains
        f32 erosion{ 1.0f };        // 0 = none
        f32 detail{ 1.0f };         // relief finer than the erosion grid
        f32 snowLine{ 1000.0f };    // m
        // T16.8: heights from a picture (white = maxHeight, its border = the world's border) in place of the noise; the last stage of
        // the erosion and the fine relief still work on it. layerMap: red rock, green dirt, blue snow, the rest grass; alpha = its share.
        std::string heightmap, layerMap;  // files
        u64 mapHash{ 0 };                 // of their contents
        [[nodiscard]] u64 key() const;  // names the file; changes with the generator's version
    };

    class TerrainGenerator : NonCopyable
    {
    public:
        TerrainGenerator(gfx::GfxDevice& device, const TerrainSettings& settings, std::filesystem::path file);
        ~TerrainGenerator();

        // Works for about `budgetMs`. True when finished or failed (see error()).
        [[nodiscard]] bool step(f64 budgetMs);
        [[nodiscard]] f32 progress() const noexcept;
        [[nodiscard]] const std::string& error() const noexcept;

    private:
        struct Impl;
        std::unique_ptr<Impl> m;
    };

    [[nodiscard]] std::filesystem::path terrainCacheFile(u64 key);  // in the derived data cache
}
