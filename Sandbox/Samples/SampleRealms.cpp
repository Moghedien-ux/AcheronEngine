#include <Acheron/Assets/AssetManager.h>
#include <Acheron/ECS/Components.h>
#include <Acheron/Scene/RealmTemplate.h>
#include <Acheron/Scene/Scene.h>
#include <Acheron/VFX/EmberVFX.h>
#include <algorithm>
#include <array>
#include <cmath>

namespace samples
{
    using namespace acheron;

    namespace
    {
        void buildSakuraOverlookRealm(Scene& scene, AssetManager& assets)
        {
            scene.clear();
            scene.setName("Sakura Cavern Overlook (Stylized 10.0)");
            scene.setDirectiveClass("SakuraOverlookDirective");

            // Bright crisp sunlit mountain atmosphere with gentle breeze & soft haze
            auto& env = scene.environment();
            env.sunAzimuthDeg           = 38.0f;
            env.sunElevationDeg         = 44.0f;
            env.sunIntensity            = 4.6f;
            env.sunColor                = { 1.00f, 0.95f, 0.84f };
            env.skyZenith               = { 0.20f, 0.56f, 0.98f };
            env.skyHorizon              = { 0.76f, 0.90f, 0.99f };
            env.groundBounce            = { 0.36f, 0.48f, 0.22f };
            env.ambientIblStrength      = 0.68f;
            env.shadowStrength          = 0.78f;
            env.shadowOrthoHalfSize     = 26.0f;
            env.fogStart                = 32.0f;
            env.fogDensity              = 0.0022f;
            env.volumetricFogDensity    = 0.0022f;
            env.volumetricHeightFalloff = 0.055f;
            env.volumetricMaxDistance   = 90.0f;
            env.cloudCoverage           = 0.26f;
            env.cloudSpeed              = 0.55f;
            env.windStrength            = 0.85f;
            env.snowCoverage            = 0.0f;
            env.weatherWetness          = 0.0f;
            env.snowTrailEnabled        = false;
            env.enableGpuGrass          = true;
            env.waterLevel              = -12.0f;

            // Create runtime sample materials using general Acheron 10.0 ShadingModels
            auto ensureMat = [&](const std::string& name, auto&& configure) {
                MaterialHandle mh = assets.findMaterial(name);
                if (!mh.isValid())
                {
                    Material m{};
                    m.name = name;
                    configure(m);
                    assets.createMaterial(std::move(m));
                }
            };

            ensureMat("StylizedHillsideTerrain", [&](Material& m) {
                m.shadingModel        = ShadingModel::StylizedToon;
                m.isTerrainSplat      = true;
                m.baseColor           = { 0.96f, 1.00f, 0.90f, 1.0f };
                m.roughness           = 0.86f;
                m.normalStrength      = 0.45f;
                m.toonSteps           = 3.0f;
                m.toonSmoothness      = 0.16f;
                m.rimStrength         = 0.18f;
                m.outlineWidth        = 0.0f;
                m.albedoTexture       = assets.findTexture("Grass");
                m.normalTexture       = assets.findTexture("GrassNormal");
                m.metallicRoughnessTexture = assets.whiteTexture();
            });

            ensureMat("StylizedHeroCape", [&](Material& m) {
                m.shadingModel        = ShadingModel::StylizedToon;
                m.baseColor           = { 0.98f, 0.50f, 0.16f, 1.0f };
                m.emissiveColor       = { 1.00f, 0.42f, 0.10f };
                m.emissiveStrength    = 0.32f;
                m.roughness           = 0.56f;
                m.doubleSided         = true;
                m.toonSteps           = 3.0f;
                m.toonSmoothness      = 0.10f;
                m.rimStrength         = 0.90f;
                m.outlineWidth        = 0.95f;
                m.outlineColor        = { 0.18f, 0.05f, 0.04f };
                m.albedoTexture       = assets.whiteTexture();
                m.normalTexture       = assets.flatNormalTexture();
                m.metallicRoughnessTexture = assets.whiteTexture();
            });

            ensureMat("StylizedHeroAccent", [&](Material& m) {
                m.shadingModel        = ShadingModel::StylizedToon;
                m.baseColor           = { 0.96f, 0.30f, 0.12f, 1.0f };
                m.emissiveColor       = { 1.00f, 0.48f, 0.12f };
                m.emissiveStrength    = 0.65f;
                m.metallic            = 0.35f;
                m.roughness           = 0.34f;
                m.toonSteps           = 3.0f;
                m.toonSmoothness      = 0.07f;
                m.rimStrength         = 0.85f;
                m.outlineWidth        = 1.05f;
                m.outlineColor        = { 0.10f, 0.04f, 0.04f };
                m.albedoTexture       = assets.whiteTexture();
                m.normalTexture       = assets.flatNormalTexture();
                m.metallicRoughnessTexture = assets.whiteTexture();
            });

            // 1. Sculpted Sloping Stylized Mountain Hillside Landscape
            auto& lnd = scene.landscape();
            lnd.generateFlatMeadow(92.0f, 92.0f);
            const u32 n = lnd.gridSize;
            for (u32 gz = 0; gz < n; ++gz)
            {
                const f32 wz = (static_cast<f32>(gz) / static_cast<f32>(n - 1) - 0.5f) * lnd.worldDepth;
                for (u32 gx = 0; gx < n; ++gx)
                {
                    const f32 wx = (static_cast<f32>(gx) / static_cast<f32>(n - 1) - 0.5f) * lnd.worldWidth;

                    // Gentle emerald slope descending from upper-left (-X, +Z) down across center to lower-right (+X, -Z)
                    f32 h = -wx * 0.16f + wz * 0.07f;
                    // Smooth rolling meadow undulations
                    h += std::sin(wx * 0.18f + 0.5f) * std::cos(wz * 0.16f) * 0.36f;
                    // Level small terrace around center hero overlook (x ~ 0, z ~ -0.5)
                    const f32 heroD2 = wx * wx * 0.16f + (wz + 0.5f) * (wz + 0.5f) * 0.16f;
                    const f32 terraceW = std::exp(-heroD2);
                    h = h * (1.0f - terraceW * 0.55f);

                    // Natural cavern floor depression behind right cliff mouth (x in [1..9], z in [7..20])
                    if (wx > 0.5f && wx < 11.5f && wz > 6.0f && wz < 22.0f)
                    {
                        const f32 cx = (wx - 5.2f) / 5.5f;
                        const f32 cz = (wz - 13.0f) / 7.5f;
                        const f32 caveBowl = (std::max)(0.0f, 1.0f - (cx * cx + cz * cz));
                        h -= caveBowl * 1.45f;
                    }

                    // Rising ridge far behind the cavern & far left
                    if (wz > 16.0f) h += (wz - 16.0f) * 0.42f;
                    if (wx < -12.0f) h += (-12.0f - wx) * 0.28f;

                    lnd.heights[gz * n + gx] = h;
                    // Lush emerald grass on gentle hillside; warm ochre cliff on steep slopes & deep cavern floor
                    const bool inCave = (wx > 1.2f && wx < 10.5f && wz > 8.5f && wz < 20.0f);
                    lnd.splats[gz * n + gx] = inCave
                        ? Vec4{ 0.15f, 0.0f, 0.85f, 0.0f }
                        : Vec4{ 0.92f, 0.0f, 0.08f, 0.0f };
                }
            }
            lnd.rebuildAndUpload(assets, "SakuraHillside");

            {
                const auto terrEnt = scene.createEntity("Sakura_Hillside_Terrain");
                scene.registry().get<ecs::TagComponent>(terrEnt).tag = "Landscape";
                auto& mr = scene.registry().emplace<ecs::MeshRendererComponent>(terrEnt);
                mr.mesh         = assets.findMesh("SakuraHillside");
                mr.material     = assets.findMaterial("StylizedHillsideTerrain");
                mr.meshName     = "SakuraHillside";
                mr.materialName = "StylizedHillsideTerrain";
                mr.useMeshSubmeshMaterials = false;
                mr.castShadows  = false;
            }

            auto groundY = [&](f32 x, f32 z) { return lnd.sampleHeight(x, z); };

            auto spawnStyledProp = [&](const std::string& name, const std::string& meshName,
                                       const Vec3& pos, const Vec3& rotDeg, const Vec3& scale,
                                       const std::string& matOverride = {}, const Vec4& tint = { 1, 1, 1, 1 }) {
                const auto e = scene.spawnWorldProp(assets, name, meshName, pos, scale, rotDeg.y);
                auto& tr = scene.registry().get<ecs::TransformComponent>(e);
                tr.rotation = Quat::fromEulerDegrees(rotDeg);
                if (auto* mr = scene.registry().tryGet<ecs::MeshRendererComponent>(e))
                {
                    mr->colorTint = tint;
                    if (!matOverride.empty())
                    {
                        mr->material = assets.findMaterial(matOverride);
                        mr->materialName = matOverride;
                        mr->useMeshSubmeshMaterials = false;
                    }
                }
                return e;
            };

            // 2. Warm Stratified Ochre Cliff Walls & Projecting Cavern Overhang (Hardware GPU Instanced!)
            struct CliffPlacement { const char* name; Vec3 pos; Vec3 rot; Vec3 scale; const char* mat; Vec4 tint; };
            const std::array<CliffPlacement, 13> cliffs = {{
                // Left/Center-Left sunlit ochre bluff framing stairs & tree
                { "Cliff_LeftBluff_A",   { -6.2f, 3.6f,  7.4f }, {  0.0f,  18.0f,  0.0f }, { 0.85f, 1.15f, 0.72f }, "PainterlyOchreCliff", { 1.00f, 0.97f, 0.90f, 1.0f } },
                { "Cliff_LeftBluff_B",   { -1.4f, 4.6f,  8.6f }, {  0.0f,  -8.0f,  0.0f }, { 0.88f, 1.32f, 0.76f }, "PainterlyOchreCliff", { 1.00f, 0.95f, 0.86f, 1.0f } },
                { "Cliff_LeftRidge_Far", { -11.5f, 5.2f, 6.2f }, {  0.0f,  32.0f,  0.0f }, { 0.95f, 1.20f, 0.85f }, "PainterlyOchreCliff", { 0.96f, 0.92f, 0.84f, 1.0f } },
                // Massive projecting ochre cavern overhang ceiling spanning upper-center & upper-right!
                { "Cliff_Overhang_L",    {  0.6f, 8.6f,  8.2f }, {  8.0f,   5.0f, -4.0f }, { 0.95f, 0.62f, 0.90f }, "PainterlyOchreCliff", { 1.00f, 0.96f, 0.88f, 1.0f } },
                { "Cliff_Overhang_C",    {  5.4f, 7.8f,  9.2f }, { 10.0f,  -6.0f, -3.0f }, { 1.05f, 0.65f, 1.08f }, "PainterlyOchreCliff", { 0.98f, 0.92f, 0.82f, 1.0f } },
                { "Cliff_Overhang_R",    { 10.2f, 7.2f,  9.8f }, {  6.0f, -18.0f,  2.0f }, { 0.95f, 0.68f, 0.96f }, "PainterlyOchreCliff", { 0.95f, 0.90f, 0.80f, 1.0f } },
                // Right cliff framing pillar
                { "Cliff_RightPillar_A", {  9.6f, 2.8f,  7.4f }, {  0.0f, -24.0f,  0.0f }, { 0.72f, 1.05f, 0.75f }, "PainterlyOchreCliff", { 0.94f, 0.88f, 0.78f, 1.0f } },
                { "Cliff_RightPillar_B", { 11.8f, 2.2f,  2.8f }, {  0.0f, -42.0f,  0.0f }, { 0.68f, 0.82f, 0.68f }, "PainterlyOchreCliff", { 0.96f, 0.90f, 0.80f, 1.0f } },
                // Deep cool emerald-shadowed cavern interior walls behind the overhang!
                { "Cavern_DeepWall_L",   {  1.2f, 2.6f, 15.8f }, {  0.0f,  22.0f,  0.0f }, { 0.95f, 1.25f, 0.90f }, "DarkCavernOverhang",  { 0.85f, 0.96f, 0.88f, 1.0f } },
                { "Cavern_DeepWall_Back",{  5.5f, 2.8f, 18.8f }, {  0.0f,   0.0f,  0.0f }, { 1.25f, 1.35f, 0.95f }, "DarkCavernOverhang",  { 0.78f, 0.92f, 0.85f, 1.0f } },
                { "Cavern_DeepWall_R",   {  9.8f, 2.6f, 15.2f }, {  0.0f, -26.0f,  0.0f }, { 0.95f, 1.25f, 0.90f }, "DarkCavernOverhang",  { 0.82f, 0.94f, 0.86f, 1.0f } },
                { "Cavern_DeepCeiling",  {  5.4f, 7.4f, 15.0f }, {  0.0f,   0.0f,  0.0f }, { 1.25f, 0.55f, 1.20f }, "DarkCavernOverhang",  { 0.75f, 0.88f, 0.82f, 1.0f } },
                // Foreground sculpted ochre rock ledge on lower-left framing the grassy hill
                { "Cliff_Foreground_L",  { -4.2f, -0.55f, -3.4f }, { 4.0f, 26.0f, -8.0f }, { 0.42f, 0.24f, 0.34f }, "PainterlyOchreCliff", { 0.98f, 0.92f, 0.80f, 1.0f } }
            }};
            for (const auto& c : cliffs)
            {
                spawnStyledProp(c.name, "TerracedCliff", c.pos, c.rot, c.scale, c.mat, c.tint);
            }

            // 3. Towering Sculpted Cherry Blossom Trees (trunk-only colliders so 3rd-person camera glides cleanly!)
            auto spawnBlossom = [&](const std::string& name, const Vec3& pos, f32 yaw, const Vec3& sc) {
                const auto e = spawnStyledProp(name, "BlossomTree", pos, { 0.0f, yaw, 0.0f }, sc);
                if (auto* col = scene.registry().tryGet<ecs::ColliderComponent>(e))
                {
                    col->halfExtents = { 0.42f, 2.2f, 0.42f };
                    col->offset      = { 0.0f, 2.2f, 0.0f };
                }
            };
            spawnBlossom("BlossomTree_Hero",     { -0.55f, groundY(-0.55f,  3.5f) - 0.12f,  3.5f },  24.0f, { 1.22f, 1.18f, 1.22f });
            spawnBlossom("BlossomTree_West",     { -9.20f, groundY(-9.20f,  2.2f) - 0.15f,  2.2f }, 118.0f, { 1.05f, 1.02f, 1.05f });
            spawnBlossom("BlossomTree_Overlook", {  8.80f, groundY( 8.80f, -3.8f) - 0.15f, -3.8f }, -65.0f, { 0.95f, 0.92f, 0.95f });

            // Drifting Sakura Petals VFX (canopy shower + gentle mid-ground breeze away from camera lens)
            {
                const auto p1 = scene.createEntity("VFX_SakuraPetals_Canopy");
                scene.registry().get<ecs::TransformComponent>(p1).position = { -0.3f, 4.8f, 3.0f };
                auto& em1 = scene.registry().emplace<ecs::EmberEmitterComponent>(p1);
                em1.settings = EmberEmitterSettings::fromPreset(EmberPreset::FloatingPetals);
                em1.settings.spawnRadius = 5.4f;
                em1.settings.emitRate    = 24.0f;

                const auto p2 = scene.createEntity("VFX_SakuraPetals_Foreground");
                scene.registry().get<ecs::TransformComponent>(p2).position = { -1.8f, 3.4f, -0.4f };
                auto& em2 = scene.registry().emplace<ecs::EmberEmitterComponent>(p2);
                em2.settings = EmberEmitterSettings::fromPreset(EmberPreset::FloatingPetals);
                em2.settings.spawnRadius = 2.8f;
                em2.settings.emitRate    = 10.0f;
            }

            // 4. Mossy Weathered Stone Staircase Ascending Left Slope
            spawnStyledProp("StoneStairs_Lower", "StoneStairs", { -3.8f, groundY(-3.8f, 1.8f) - 0.18f, 1.8f }, { 0.0f, -52.0f, 0.0f }, { 0.95f, 0.85f, 0.95f });
            spawnStyledProp("StoneStairs_Upper", "StoneStairs", { -6.6f, groundY(-6.6f, 3.8f) - 0.15f, 3.8f }, { 0.0f, -52.0f, 0.0f }, { 0.95f, 0.85f, 0.95f });

            // 5. Traditional Vermilion Shrine Pathway Lanterns (4 instances -> 1 GPU batch per submesh!)
            const std::array<Vec3, 4> lanternPos = {{
                { -3.15f, groundY(-3.15f, 2.35f) - 0.05f, 2.35f },
                { -5.75f, groundY(-5.75f, 4.15f) - 0.05f, 4.15f },
                { -1.35f, groundY(-1.35f, 2.55f) - 0.05f, 2.55f },
                {  7.40f, groundY( 7.40f, 4.80f) - 0.05f, 4.80f }
            }};
            for (usize i = 0; i < lanternPos.size(); ++i)
            {
                spawnStyledProp("ShrineLantern_" + std::to_string(i + 1), "StoneLantern",
                    lanternPos[i], { 0.0f, 15.0f + static_cast<f32>(i) * 28.0f, 0.0f }, { 0.82f, 0.82f, 0.82f });

                // Warm amber candle point light inside the first 3 lanterns
                if (i < 3)
                {
                    const auto le = scene.createEntity("LanternLight_" + std::to_string(i + 1));
                    scene.registry().get<ecs::TransformComponent>(le).position = lanternPos[i] + Vec3{ 0.0f, 1.55f, 0.0f };
                    auto& lc = scene.registry().emplace<ecs::LightComponent>(le);
                    lc.type        = ecs::LightType::Point;
                    lc.color       = { 1.00f, 0.72f, 0.34f };
                    lc.intensity   = 6.5f;
                    lc.range       = 8.5f;
                    lc.castShadows = false;
                }
            }

            // 6. Lush Flowering Golden-Emerald Shrubs & Mossy Boulders (14 Shrubs -> 1 single GPU Instanced Draw!)
            struct ShrubPos { f32 x, z, s, yaw; };
            const std::array<ShrubPos, 14> shrubs = {{
                { -3.55f,  1.25f, 0.92f,  18.0f },
                { -4.65f,  2.15f, 0.84f,  74.0f },
                { -2.45f,  1.95f, 0.76f, 132.0f },
                { -5.90f,  3.10f, 0.95f, 210.0f },
                { -7.20f,  4.45f, 0.88f,  45.0f },
                {  1.75f,  1.40f, 0.82f, 155.0f },
                {  2.85f,  1.10f, 1.05f,  25.0f },
                {  3.80f,  0.55f, 0.90f,  95.0f },
                {  4.95f,  0.90f, 1.10f, 240.0f },
                {  6.10f,  1.85f, 0.95f,  60.0f },
                {  2.40f,  5.20f, 0.86f, 180.0f },
                {  6.60f,  5.80f, 0.92f, 310.0f },
                { -2.10f, -1.90f, 0.65f,  40.0f },
                {  3.50f, -2.10f, 0.78f, 110.0f }
            }};
            for (usize i = 0; i < shrubs.size(); ++i)
            {
                const auto& sh = shrubs[i];
                const auto se = spawnStyledProp("FloweringShrub_" + std::to_string(i + 1), "FloweringShrub",
                    { sh.x, groundY(sh.x, sh.z) - 0.08f, sh.z }, { 0.0f, sh.yaw, 0.0f }, { sh.s, sh.s * 0.92f, sh.s });
                // Soft walk-through mountain bushes (remove solid box collider so player & camera move freely!)
                if (scene.registry().has<ecs::ColliderComponent>(se)) scene.registry().remove<ecs::ColliderComponent>(se);
            }

            // Sculpted stylized hillside boulders (6 instances -> 1 GPU batch!)
            const std::array<ShrubPos, 6> boulders = {{
                { -1.85f,  3.10f, 0.58f,  22.0f },
                { -4.90f,  0.55f, 0.70f,  85.0f },
                {  1.95f,  4.20f, 0.64f, 140.0f },
                {  5.80f,  4.50f, 0.75f, 205.0f },
                {  7.90f,  1.20f, 0.82f, 290.0f },
                { -2.60f, -2.65f, 0.52f,  65.0f }
            }};
            for (usize i = 0; i < boulders.size(); ++i)
            {
                const auto& b = boulders[i];
                spawnStyledProp("HillBoulder_" + std::to_string(i + 1), "MossyBoulder",
                    { b.x, groundY(b.x, b.z) - 0.14f, b.z }, { 0.0f, b.yaw, 0.0f }, { b.s, b.s * 0.75f, b.s }, "PainterlyOchreCliff");
            }

            // Subtle mysterious glowing ore crystal + lush atmospheric emerald cave fill light inside cavern mouth!
            {
                const Vec3 cPos{ 5.2f, groundY(5.2f, 13.5f) - 0.05f, 13.5f };
                spawnStyledProp("Cavern_LuminousOre", "CrystalCluster", cPos, { 0.0f, 30.0f, 0.0f }, { 0.85f, 0.90f, 0.85f }, "EmissiveCyan");
                const auto cl = scene.createEntity("Cavern_EmeraldGlow");
                scene.registry().get<ecs::TransformComponent>(cl).position = { 4.8f, groundY(4.8f, 10.6f) + 3.2f, 10.6f };
                auto& lc = scene.registry().emplace<ecs::LightComponent>(cl);
                lc.type        = ecs::LightType::Point;
                lc.color       = { 0.34f, 0.80f, 0.62f };
                lc.intensity   = 26.0f;
                lc.range       = 24.0f;
                lc.castShadows = false;
            }

            // 7. Playable Stylized Action-RPG Hero ("Player_Solaria", StylizedRpgAvatar)
            // Uses general ShadingModel::StylizedToon + OutlinePass dark contours + 320-strand flame-gold GPU Hair!
            {
                const Vec3 hPos{ 0.0f, groundY(0.0f, -0.4f), -0.4f };
                const auto hero = scene.spawnCharacter(assets, "Player_Solaria", hPos, "StylizedRpgAvatar", "Idle");
                auto& tr = scene.registry().get<ecs::TransformComponent>(hero);
                tr.rotation = Quat::fromEulerDegrees({ 0.0f, 180.0f, 0.0f }); // Facing viewer toward sunlit foreground!

                if (auto* mr = scene.registry().tryGet<ecs::MeshRendererComponent>(hero))
                {
                    mr->material = assets.findMaterial("StylizedHeroSuit");
                    mr->materialName = "StylizedHeroSuit";
                    mr->useMeshSubmeshMaterials = true;
                    // Override ValkyrieSentinel's 5 submesh material slots to pure StylizedToon + Ink Outlines!
                    mr->materialOverrides = {
                        "StylizedHeroSuit",   // 0: ArmorPlates (obsidian cel + ink outline)
                        "StylizedHeroSuit",   // 1: Undersuit   (sleek obsidian cel + ink outline)
                        "StylizedHeroAccent", // 2: GildedTrim  (flame-gold cel trim)
                        "StylizedHeroAccent", // 3: EnergyCore  (luminous solar ember core)
                        "StylizedHeroCape"    // 4: HeroCape    (cascading flame-orange cel cape)
                    };
                }

                // 320-strand flowing fiery crimson-to-molten-gold GPU Strand Hair!
                auto& hs = scene.registry().emplace<ecs::HairStrandComponent>(hero);
                hs.enabled           = true;
                hs.attachBoneName    = "Head";
                hs.strandCount       = 320;
                hs.segmentsPerStrand = 8;
                hs.strandLength      = 0.62f;
                hs.baseWidth         = 0.015f;
                hs.windScale         = 0.50f;
                hs.damping           = 0.96f;
                hs.rootColor         = { 0.78f, 0.14f, 0.05f };
                hs.tipColor          = { 1.00f, 0.78f, 0.18f };
            }

            scene.navGrid().bake(scene);
            scene.updateAnimations(0.0f, assets, false);
            scene.updateWorldTransforms();
        }

        // Auto-register Stylized Open-World Sample into AcheronCore's RealmTemplateRegistry at startup!
        struct SampleRealmsRegistrar
        {
            SampleRealmsRegistrar()
            {
                RealmTemplateRegistry::instance().registerTemplate(RealmTemplateDesc{
                    .presetId            = static_cast<u32>(ScenePreset::SakuraOverlook),
                    .id                  = "SakuraOverlook",
                    .displayName         = "Sample: Sakura Cavern Overlook (Stylized 10.0)",
                    .category            = "Stylized RPG Sample",
                    .defaultCameraEye    = { -0.25f, 2.15f, -5.85f },
                    .defaultCameraTarget = {  0.15f, 1.85f,  3.20f },
                    .buildFn             = &buildSakuraOverlookRealm
                });
            }
        };
        const SampleRealmsRegistrar gSampleRealmsRegistrar{};
    }
}
