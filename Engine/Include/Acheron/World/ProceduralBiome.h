#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Scene/Scene.h>
#include <string>
#include <vector>

namespace acheron
{
    class AssetManager;

    struct BiomeScatterRule
    {
        std::string speciesName{ "PineTree" };
        std::string meshName{ "PineTree" };
        f32 minElevation{ 0.5f };
        f32 maxElevation{ 45.0f };
        f32 minSlopeY{ 0.72f };
        f32 minGrassSplat{ 0.30f };
        f32 maxRockSplat{ 0.65f };
        f32 minWaterClearance{ 0.45f };
        f32 minSpacing{ 4.2f };
        f32 minScale{ 0.85f };
        f32 maxScale{ 1.35f };
        u32 targetCount{ 36 };
        bool alignToSlope{ false };
        bool enableCollision{ true };
        bool castShadows{ true };
        u32 seed{ 0x517A91u };
    };

    struct BiomeScatterResult
    {
        u32 spawnedCount{ 0 };
        u32 rejectedElevation{ 0 };
        u32 rejectedSlope{ 0 };
        u32 rejectedSplat{ 0 };
        u32 rejectedSpacing{ 0 };
    };

    class BiomeScatterSystem final
    {
    public:
        [[nodiscard]] static std::vector<BiomeScatterRule> defaultOpenWorldRules();

        static BiomeScatterResult scatterBiome(
            Scene& scene,
            AssetManager& assets,
            const std::vector<BiomeScatterRule>& rules);

        static u32 clearScatteredEntities(Scene& scene);
    };
}
