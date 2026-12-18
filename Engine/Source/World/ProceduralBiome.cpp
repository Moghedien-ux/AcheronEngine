#include <Acheron/World/ProceduralBiome.h>
#include <Acheron/Assets/AssetManager.h>
#include <Acheron/ECS/Components.h>
#include <algorithm>
#include <cmath>

namespace acheron
{
    std::vector<BiomeScatterRule> BiomeScatterSystem::defaultOpenWorldRules()
    {
        std::vector<BiomeScatterRule> rules;

        BiomeScatterRule pines{};
        pines.speciesName       = "PineTree";
        pines.meshName          = "PineTree";
        pines.minElevation      = -1.0f;
        pines.maxElevation      = 28.0f;
        pines.minSlopeY         = 0.74f;
        pines.minGrassSplat     = 0.28f;
        pines.maxRockSplat      = 0.55f;
        pines.minWaterClearance = 0.55f;
        pines.minSpacing        = 5.6f;
        pines.minScale          = 0.90f;
        pines.maxScale          = 1.48f;
        pines.targetCount       = 28;
        pines.enableCollision   = true;
        pines.seed              = 0x11A091u;
        rules.push_back(pines);

        BiomeScatterRule oaks{};
        oaks.speciesName        = "OakTree";
        oaks.meshName           = "OakTree";
        oaks.minElevation       = -1.0f;
        oaks.maxElevation       = 18.0f;
        oaks.minSlopeY          = 0.80f;
        oaks.minGrassSplat      = 0.42f;
        oaks.maxRockSplat       = 0.40f;
        oaks.minWaterClearance  = 0.65f;
        oaks.minSpacing         = 6.4f;
        oaks.minScale           = 0.85f;
        oaks.maxScale           = 1.30f;
        oaks.targetCount        = 16;
        oaks.enableCollision    = true;
        oaks.seed               = 0x22B184u;
        rules.push_back(oaks);

        BiomeScatterRule boulders{};
        boulders.speciesName       = "MossyBoulder";
        boulders.meshName          = "MossyBoulder";
        boulders.minElevation      = -2.0f;
        boulders.maxElevation      = 36.0f;
        boulders.minSlopeY         = 0.55f;
        boulders.minGrassSplat     = 0.0f;
        boulders.maxRockSplat      = 1.0f;
        boulders.minWaterClearance = 0.15f;
        boulders.minSpacing        = 4.8f;
        boulders.minScale          = 0.65f;
        boulders.maxScale          = 1.45f;
        boulders.targetCount       = 22;
        boulders.alignToSlope      = true;
        boulders.enableCollision   = true;
        boulders.seed              = 0x33C277u;
        rules.push_back(boulders);

        BiomeScatterRule tufts{};
        tufts.speciesName       = "GrassTuft";
        tufts.meshName          = "GrassTuft";
        tufts.minElevation      = -1.0f;
        tufts.maxElevation      = 22.0f;
        tufts.minSlopeY         = 0.78f;
        tufts.minGrassSplat     = 0.45f;
        tufts.maxRockSplat      = 0.35f;
        tufts.minWaterClearance = 0.35f;
        tufts.minSpacing        = 2.1f;
        tufts.minScale          = 0.85f;
        tufts.maxScale          = 1.35f;
        tufts.targetCount       = 44;
        tufts.enableCollision   = false;
        tufts.seed              = 0x44D36Bu;
        rules.push_back(tufts);

        return rules;
    }

    BiomeScatterResult BiomeScatterSystem::scatterBiome(
        Scene& scene,
        AssetManager& assets,
        const std::vector<BiomeScatterRule>& rules)
    {
        BiomeScatterResult res{};
        const auto& lnd = scene.landscape();
        if (!lnd.active || lnd.heights.empty()) return res;

        const f32 waterY = scene.environment().waterLevel;
        const f32 halfW  = lnd.worldWidth * 0.46f;
        const f32 halfD  = lnd.worldDepth * 0.46f;

        struct PlacedSpot { f32 x, z, radius; };
        std::vector<PlacedSpot> placed;
        placed.reserve(512);

        // Seed exclusion spots from existing scene props/buildings so scattered foliage avoids overlapping structures
        scene.registry().each<ecs::TransformComponent>(
            [&](ecs::EntityId e, const ecs::TransformComponent& tr) {
                const auto* tag = scene.registry().tryGet<ecs::TagComponent>(e);
                if (tag && (tag->name.find("Terrain") != std::string::npos ||
                            tag->name.find("Water")   != std::string::npos ||
                            tag->name.find("Camera")  != std::string::npos))
                {
                    return;
                }
                if (tr.worldScale.x > 1.5f || tr.worldScale.z > 1.5f)
                {
                    placed.push_back({ tr.worldPosition.x, tr.worldPosition.z, 2.8f });
                }
            });

        for (const auto& rule : rules)
        {
            if (rule.targetCount == 0 || !assets.findMesh(rule.meshName).isValid()) continue;

            u32 state = rule.seed ? rule.seed : 0x517A91u;
            auto nextRand = [&]() -> f32 {
                state = state * 1664525u + 1013904223u;
                return static_cast<f32>((state >> 8) & 0xFFFFu) / 65535.0f;
            };

            u32 ruleSpawned = 0;
            const u32 maxAttempts = rule.targetCount * 16u;
            const f32 minSpacing  = (std::max)(0.4f, rule.minSpacing);
            const f32 minSpSq     = minSpacing * minSpacing;

            for (u32 a = 0; a < maxAttempts && ruleSpawned < rule.targetCount; ++a)
            {
                const f32 wx = (nextRand() * 2.0f - 1.0f) * halfW;
                const f32 wz = (nextRand() * 2.0f - 1.0f) * halfD;
                const f32 wy = lnd.sampleHeight(wx, wz);

                if (wy < (std::max)(rule.minElevation, waterY + rule.minWaterClearance) || wy > rule.maxElevation)
                {
                    ++res.rejectedElevation;
                    continue;
                }

                const Vec3 norm = lnd.sampleNormal(wx, wz);
                if (norm.y < rule.minSlopeY)
                {
                    ++res.rejectedSlope;
                    continue;
                }

                if (!lnd.splats.empty() && lnd.gridSize > 1)
                {
                    const f32 u = (wx / lnd.worldWidth + 0.5f) * static_cast<f32>(lnd.gridSize - 1);
                    const f32 v = (wz / lnd.worldDepth + 0.5f) * static_cast<f32>(lnd.gridSize - 1);
                    const u32 gx = static_cast<u32>(std::clamp(u, 0.0f, static_cast<f32>(lnd.gridSize - 1)));
                    const u32 gz = static_cast<u32>(std::clamp(v, 0.0f, static_cast<f32>(lnd.gridSize - 1)));
                    const Vec4 splat = lnd.splats[gz * lnd.gridSize + gx];
                    if (splat.x < rule.minGrassSplat || splat.y > rule.maxRockSplat)
                    {
                        ++res.rejectedSplat;
                        continue;
                    }
                }

                bool tooClose = false;
                for (const auto& sp : placed)
                {
                    const f32 dx = wx - sp.x;
                    const f32 dz = wz - sp.z;
                    const f32 minD = (std::max)(minSpacing, sp.radius);
                    if (dx * dx + dz * dz < (std::min)(minSpSq, minD * minD))
                    {
                        tooClose = true;
                        break;
                    }
                }
                if (tooClose)
                {
                    ++res.rejectedSpacing;
                    continue;
                }

                const f32 sc  = rule.minScale + (rule.maxScale - rule.minScale) * nextRand();
                const f32 yaw = nextRand() * 360.0f;
                const f32 sink = rule.alignToSlope ? 0.16f : 0.06f;

                const auto spawned = scene.spawnWorldProp(
                    assets,
                    rule.speciesName + "_Biome_" + std::to_string(ruleSpawned + 1u),
                    rule.meshName,
                    { wx, wy - sink, wz },
                    { sc, sc, sc },
                    yaw,
                    rule.enableCollision,
                    { 0.45f * sc, 2.0f * sc, 0.45f * sc });

                if (spawned.isValid())
                {
                    if (auto* t = scene.registry().tryGet<ecs::TagComponent>(spawned))
                    {
                        t->tag = "BiomeScattered";
                    }
                    if (auto* mr = scene.registry().tryGet<ecs::MeshRendererComponent>(spawned))
                    {
                        mr->castShadows = rule.castShadows;
                    }
                    if (rule.alignToSlope)
                    {
                        if (auto* tr = scene.registry().tryGet<ecs::TransformComponent>(spawned))
                        {
                            const Quat tilt = Quat::fromAxisAngle(Vec3::cross(Vec3::unitY(), norm).normalized(),
                                std::acos(std::clamp(norm.y, -1.0f, 1.0f)) * 0.55f);
                            tr->rotation = tilt * tr->rotation;
                        }
                    }
                    placed.push_back({ wx, wz, minSpacing * 0.65f });
                    ++ruleSpawned;
                    ++res.spawnedCount;
                }
            }
        }

        scene.updateWorldTransforms();
        return res;
    }

    u32 BiomeScatterSystem::clearScatteredEntities(Scene& scene)
    {
        std::vector<ecs::EntityId> toDestroy;
        scene.registry().each<ecs::TagComponent>([&](ecs::EntityId e, const ecs::TagComponent& t) {
            if (t.tag == "BiomeScattered") toDestroy.push_back(e);
        });
        for (const auto e : toDestroy)
        {
            scene.destroyEntity(e);
        }
        return static_cast<u32>(toDestroy.size());
    }
}
