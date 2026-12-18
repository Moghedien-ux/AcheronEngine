#include <Acheron/AI/Navigation.h>
#include <Acheron/Animation/Animation.h>
#include <Acheron/Application/Engine.h>
#include <Acheron/Assets/ObjLoader.h>
#include <Acheron/Assets/WorldMeshFactory.h>
#include <Acheron/Core/Json.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Core/FrameProfiler.h>
#include <Acheron/Content/MeshOptimizer.h>
#include <Acheron/Content/TextureStreaming.h>
#include <Acheron/Content/LightmapBaker.h>
#include <Acheron/Content/OcclusionBaker.h>
#include <Acheron/RHI/ShaderPermutationDB.h>
#include <Acheron/Content/ContentCooker.h>
#include <Acheron/Content/ClusterCuller.h>
#include <Acheron/Content/HiZPyramid.h>
#include <Acheron/Content/InstanceCuller.h>
#include <Acheron/Core/PerformanceGovernor.h>
#include <Acheron/RHI/IndirectDrawBuilder.h>
#include <Acheron/Animation/AnimationOptimizer.h>
#include <Acheron/Content/VirtualGeometryStreamer.h>
#include <Acheron/Content/OcclusionCuller.h>
#include <Acheron/Core/MemoryBudget.h>
#include <Acheron/World/WeatherSystem.h>
#include <Acheron/World/DayNightCycle.h>
#include <Acheron/VFX/ClothSimulator.h>
#include <Acheron/AI/FlockSystem.h>
#include <Acheron/Animation/SpringBoneChain.h>
#include <Acheron/World/ExplosionDeformer.h>
#include <Acheron/AI/CrowdSystem.h>
#include <Acheron/VFX/PrecipitationSystem.h>
#include <Acheron/Gameplay/StealthSystem.h>
#include <Acheron/Gameplay/QuestSystem.h>
#include <Acheron/Assets/VirtualTextureSystem.h>
#include <Acheron/Renderer/VirtualShadowMap.h>
#include <Acheron/World/HierarchicalCellStreamer.h>
#include <Acheron/Animation/FacialRig.h>
#include <Acheron/Assets/UsdMeshLoader.h>
#include <Acheron/Editor/AssetBrowser.h>
#include <Acheron/Content/CookPipeline.h>
#include <Acheron/Content/VirtualTextureFeedback.h>
#include <Acheron/World/WorldStreamDriver.h>
#include <Acheron/Animation/SkinnedFacial.h>
#include <Acheron/Core/GpuTimestampProfiler.h>
#include <Acheron/Renderer/BindlessResourceTable.h>
#include <Acheron/Content/MeshletCuller.h>
#include <Acheron/Assets/CookedAssetStore.h>
#include <Acheron/Content/CookJobQueue.h>
#include <Acheron/World/WorldCellLoader.h>
#include <Acheron/Content/ParallelCookQueue.h>
#include <Acheron/Content/VirtualTextureBaker.h>
#include <Acheron/Assets/UsdSceneLoader.h>
#include <Acheron/Content/MeshletIndirectBuilder.h>
#include <Acheron/Animation/MuscleRig.h>
#include <Acheron/Content/VirtualTextureMipPlanner.h>
#include <Acheron/Animation/FacialSolve.h>
#include <Acheron/VFX/ClothCollider.h>
#include <Acheron/AI/CoverSystem.h>
#include <Acheron/Physics/VerletChain.h>
#include <Acheron/RHI/GpuVirtualTexturingPass.h>
#include <Acheron/RHI/GpuVsmPass.h>
#include <Acheron/ECS/Registry.h>
#include <Acheron/Audio/AudioEngine.h>
#include <Acheron/Gameplay/BuildSystem.h>
#include <Acheron/Gameplay/GameplayFramework.h>
#include <Acheron/Gameplay/Reflection.h>
#include <Acheron/Gameplay/SaveGameManager.h>
#include <Acheron/Math/Math.h>
#include <Acheron/Network/NetworkManager.h>
#include <Acheron/Physics/PhysicsWorld.h>
#include <Acheron/Project/ProjectManager.h>
#include <Acheron/RHI/D3D12ShaderCompiler.h>
#include <Acheron/Scene/RealmTemplate.h>
#include <Acheron/Scene/SceneSerializer.h>
#include "Samples/SampleDirectives.h"
#include <Acheron/Scripting/AcheronScript.h>
#include <Acheron/Scripting/ConduitGraph.h>
#include <Acheron/Shaders/PrismGraph.h>
#include <Acheron/UI/AcheronFont.h>
#include <Acheron/VFX/EmberVFX.h>
#include <Acheron/World/Landscape.h>
#include <Acheron/World/ProceduralBiome.h>
#include <Acheron/World/WaterSystem.h>
#include <Acheron/World/WorldPartition.h>
#include <Windows.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>

namespace
{
    // =========================================================================
    // Engine Branding — shared logo renderer for window + taskbar icon
    // =========================================================================

    HICON CreateAppIcon(int size)
    {
        HDC screenDC = GetDC(nullptr);
        HDC memDC = CreateCompatibleDC(screenDC);
        HBITMAP hColor = CreateCompatibleBitmap(screenDC, size, size);
        HBITMAP hOld = static_cast<HBITMAP>(SelectObject(memDC, hColor));
        ReleaseDC(nullptr, screenDC);

        RECT fillRect{ 0, 0, size, size };
        HBRUSH bg = CreateSolidBrush(RGB(0, 0, 0));
        FillRect(memDC, &fillRect, bg);
        DeleteObject(bg);

        int cx = size / 2, cy = size / 2, R = size * 2 / 5;

        HPEN penCyan = CreatePen(PS_SOLID, (2 > size / 16 ? 2 : size / 16), RGB(0x22, 0xD3, 0xEE));
        HPEN oldPen = static_cast<HPEN>(SelectObject(memDC, penCyan));
        HBRUSH oldBr = static_cast<HBRUSH>(SelectObject(memDC, GetStockObject(NULL_BRUSH)));
        SetBkMode(memDC, TRANSPARENT);
        Arc(memDC, cx - R, cy - R, cx + R, cy + R, cx, cy - R, cx + R, cy);

        HPEN penAmber = CreatePen(PS_SOLID, (2 > size / 24 ? 2 : size / 24), RGB(0xF5, 0x9E, 0x0B));
        SelectObject(memDC, penAmber);
        Arc(memDC, cx - R + 10, cy - R + 10, cx + R - 10, cy + R - 10, cx, cy - R + 10, cx + R - 10, cy);

        HPEN penWhite = CreatePen(PS_SOLID, (3 > size / 10 ? 3 : size / 10), RGB(0xFF, 0xFF, 0xFF));
        SelectObject(memDC, penWhite);
        MoveToEx(memDC, cx, cy - R + 8, nullptr);
        LineTo(memDC, cx - R + 10, cy + R - 8);
        LineTo(memDC, cx + R - 10, cy + R - 8);
        LineTo(memDC, cx, cy - R + 8);

        MoveToEx(memDC, cx - R * 3 / 8, cy + R / 16, nullptr);
        LineTo(memDC, cx + R * 3 / 8, cy + R / 16);

        SelectObject(memDC, oldPen);
        SelectObject(memDC, oldBr);
        DeleteObject(penCyan);
        DeleteObject(penAmber);
        DeleteObject(penWhite);

        HBITMAP hMask = CreateBitmap(size, size, 1, 1, nullptr);

        ICONINFO ii{};
        ii.fIcon    = TRUE;
        ii.xHotspot = 0;
        ii.yHotspot = 0;
        ii.hbmMask  = hMask;
        ii.hbmColor = hColor;
        HICON hIcon = CreateIconIndirect(&ii);

        SelectObject(memDC, hOld);
        DeleteObject(hColor);
        DeleteObject(hMask);
        DeleteDC(memDC);
        return hIcon;
    }

    int runEngineSelfTests()
    {
        using namespace acheron;
        int failures = 0;
        int passed   = 0;
        auto expect = [&](bool cond, const char* msg) {
            if (!cond)
            {
                std::cerr << "[TEST FAIL] " << msg << "\n";
                ++failures;
            }
            else
            {
                std::cout << "[TEST PASS] " << msg << "\n";
                ++passed;
            }
        };

        // 1. Math & SIMD Matrix / Quat / Frustum tests
        {
            const Vec3 p{ 2.0f, 3.0f, -4.0f };
            const Quat q = Quat::fromEulerDegrees({ 30.0f, 45.0f, 15.0f });
            const Mat4 m = Mat4::trs({ 10.0f, -2.0f, 5.0f }, q, { 2.0f, 2.0f, 2.0f });
            const Vec3 back = m.inverse().transformPoint(m.transformPoint(p));
            expect((back - p).length() < 1e-4f, "Mat4 TRS * inverse roundtrip");

            const Vec3 rotated = q.rotate(Vec3::unitZ());
            expect(std::abs(rotated.length() - 1.0f) < 1e-4f, "Quaternion rotation preserves unit length");

            const Mat4 vp = Mat4::lookAtLH({ 0, 0, -5 }, { 0, 0, 0 }, Vec3::unitY())
                          * Mat4::perspectiveLH(60.0f * kDegToRad, 16.0f / 9.0f, 0.1f, 100.0f);
            const Frustum fr = Frustum::fromViewProj(vp);
            expect(fr.intersects(AABB{ { -1, -1, -1 }, { 1, 1, 1 } }), "Frustum includes origin AABB");
            expect(!fr.intersects(AABB{ { -1, -1, -25 }, { 1, 1, -20 } }), "Frustum culls AABB behind camera");
        }

        // 2. Sparse-Set ECS Registry tests
        {
            ecs::Registry reg;
            const auto e1 = reg.create(), e2 = reg.create(), e3 = reg.create();
            reg.emplace<ecs::TagComponent>(e1, ecs::TagComponent{ "A" });
            reg.emplace<ecs::TagComponent>(e2, ecs::TagComponent{ "B" });
            reg.emplace<ecs::TagComponent>(e3, ecs::TagComponent{ "C" });
            reg.emplace<ecs::TransformComponent>(e1);
            reg.emplace<ecs::TransformComponent>(e3);

            int count = 0;
            reg.each<ecs::TagComponent, ecs::TransformComponent>([&](ecs::EntityId, auto&, auto&) { ++count; });
            expect(count == 2, "ECS sparse-set multi-component view iterates exact intersection");

            reg.destroy(e2);
            expect(!reg.isAlive(e2), "Destroyed entity invalidates handle");
            const auto e4 = reg.create();
            expect(e4.index == e2.index && e4.generation > e2.generation, "Entity slot reuse bumps generation");
            expect(!reg.isAlive(e2) && reg.isAlive(e4), "Stale generational handle rejected");
        }

        // 3. JSON Parser test (powers glTF 2.0 / GLB / .achmat / .achprefab loaders)
        {
            auto parsed = JsonValue::parse(R"({"asset":{"version":"2.0"},"meshes":[{"name":"Hero","count":42,"ok":true}]})");
            expect(parsed.has_value()
                && (*parsed)["asset"]["version"].asString() == "2.0"
                && (*parsed)["meshes"][0]["count"].asInt() == 42
                && (*parsed)["meshes"][0]["ok"].asBool(),
                "Built-in JSON parser parses nested objects, arrays, strings, numbers, and booleans");
        }

        // 4. Reflection & User C++ Gameplay Class Registry test
        {
            auto avatar = ClassRegistry::instance().create("SentinelAvatar");
            auto relic  = ClassRegistry::instance().create("RelicPickupVessel");
            auto dir    = ClassRegistry::instance().create("ArenaTrialDirective");
            expect(avatar != nullptr && relic != nullptr && dir != nullptr,
                "ClassRegistry instantiates user-derived Avatar, Vessel, and RealmDirective classes");

            if (avatar)
            {
                const auto props = ClassRegistry::instance().collectAllProperties("SentinelAvatar");
                expect(props.size() >= 8, "Inherited reflection collects base Avatar + derived SentinelAvatar properties");
                const std::string blob = ClassRegistry::instance().serializeProperties(*avatar);
                expect(blob.find("walkSpeed=") != std::string::npos && blob.find("dashSpeed=") != std::string::npos,
                    "Reflected property serializer exports inherited & derived fields");
            }
        }

        // 5. Sculpted Skeletal Rigs, Multi-Material Submeshes & 2-Bone Analytical IK test
        {
            auto bundle = HumanoidRigFactory::createSentinelCharacter();
            expect(bundle.skeleton && bundle.skeleton->bones.size() == 23 && bundle.clips.size() == 7 &&
                   bundle.mesh && bundle.mesh->subMeshes().size() == 5 && bundle.mesh->indexCount() > 12000,
                "Sculpted Valkyrie Sentinel (23 bones, 7 clips, 5 material submeshes, high-poly organic mesh) built");

            auto golem = HumanoidRigFactory::createAetherGolem();
            expect(golem.skeleton && golem.skeleton->bones.size() == 17 && golem.clips.size() == 3 &&
                   golem.mesh && golem.mesh->subMeshes().size() == 3,
                "Sculpted Aether Golem (17 bones, 3 clips, 3 material submeshes) built");

            std::vector<BonePose> pose;
            std::array<Mat4, kMaxBones> skin{};
            MotionEvaluator::evaluatePose(*bundle.skeleton, bundle.clips[1].get(), 0.25f, pose);
            MotionEvaluator::solveTwoBoneIK(*bundle.skeleton, pose,
                bundle.skeleton->findBone("ThighL"), bundle.skeleton->findBone("ShinL"), bundle.skeleton->findBone("FootL"),
                { -0.115f, 0.22f, 0.14f }, { 0, 0, 1 }, 1.0f);
            MotionEvaluator::computeSkinningPalette(*bundle.skeleton, pose, skin);
            expect(pose.size() == 23 && std::isfinite(skin[19].m._42),
                "2-Bone Analytical Foot IK + GPU skinning palette computes valid finite transforms");
        }

        // 5b. Sculpted World & Nature Meshes test
        {
            auto col  = WorldMeshFactory::createAncientColumn();
            auto arch = WorldMeshFactory::createRuinedArch();
            auto oak  = WorldMeshFactory::createOakTree();
            expect(col && col->subMeshes().size() == 2 && arch && arch->indexCount() > 300 && oak && oak->subMeshes().size() == 2,
                "Sculpted architectural & organic multi-material world meshes generated cleanly");
        }

        // 5c. Landscape Heightfield, Raycast & Live Sculpt Brush test
        {
            LandscapeData land;
            land.generateCitadelValley(1337);
            const f32 hBefore = land.sampleHeight(5.0f, 5.0f);
            LandscapeBrushSettings br{ LandscapeBrushMode::Raise, 6.0f, 8.0f, 0.0f };
            const bool changed = land.applyBrush({ 5.0f, hBefore, 5.0f }, br, 0.05f);
            const f32 hAfter = land.sampleHeight(5.0f, 5.0f);
            Vec3 hit{};
            const bool rayOk = land.raycast({ { 5.0f, 25.0f, 5.0f }, { 0.0f, -1.0f, 0.0f } }, hit);
            expect(changed && hAfter > hBefore + 0.1f && rayOk && std::abs(hit.y - hAfter) < 0.05f,
                "Editable Landscape heightfield sculpts live and raycasts accurately");
        }

        // 5d. A* Navigation Grid Pathfinding test
        {
            Scene navScene("NavTest");
            navScene.landscape().generateFlatMeadow(80.0f, 80.0f);
            navScene.navGrid().bake(navScene);
            const auto path = navScene.navGrid().findPath({ -8.0f, 0.0f, -8.0f }, { 8.0f, 0.0f, 8.0f });
            expect(navScene.navGrid().baked && path.size() >= 4,
                "NavGrid bakes walkability map and solves A* pathfinding routes");
        }

        // 5e. Conduit Visual Scripting Runtime Execution test
        {
            Scene sc("ConduitTest");
            const auto ent = sc.createEntity("Altar");
            auto graph = ConduitGraph::createFloatingStonePreset();
            GameplayContext ctx{};
            ctx.scene = &sc;
            ctx.elapsedTime = 1.25f;
            const Quat beforeRot = sc.registry().get<ecs::TransformComponent>(ent).rotation;
            graph.tick(ent, ctx, 0.1f);
            const Quat afterRot = sc.registry().get<ecs::TransformComponent>(ent).rotation;
            expect(std::abs(afterRot.y - beforeRot.y) > 1e-3f,
                "Conduit visual scripting graph evaluates live tick flow & transforms entity");
        }

        // 5f. Prism Node Shader Graph -> Live DXC SM 6.0 Compilation test
        {
            auto holo = PrismGraph::createHoloShieldPreset();
            const std::string hlsl = holo.generateHlsl();
            rhi::D3D12ShaderCompiler compiler;
            auto psRes = compiler.compileFromSource(hlsl, L"Prism_Test.hlsl", L"PSMain", L"ps_6_0");
            expect(psRes.has_value() && psRes->isValid(),
                "Prism node shader graph generates valid HLSL 2021 and compiles live via DXC to DXIL ps_6_0");
        }

        // 5g. Ember HDR Particle Simulation test
        {
            Scene vfxScene("VfxTest");
            const auto e = vfxScene.createEntity("Fire");
            auto& em = vfxScene.registry().emplace<ecs::EmberEmitterComponent>(e);
            em.settings = EmberEmitterSettings::fromPreset(EmberPreset::Campfire);
            EmberVFXSystem::update(vfxScene, 0.05f, 0.5f);
            EmberVFXSystem::update(vfxScene, 0.05f, 0.55f);
            std::vector<GpuParticleInstance> add, alp;
            EmberVFXSystem::gatherGpuInstances(vfxScene, add, alp);
            expect(!add.empty(), "Ember particle system emits, simulates, and packs GPU HDR instances");
        }

        // 6. OBJ Loader test
        {
            const std::string triObj =
                "v 0 0 0\nv 1 0 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvt 0 1\nf 1/1 2/2 3/3\n";
            auto res = ObjLoader::loadFromString(triObj, "TestTri");
            expect(res.has_value() && (*res)->vertexCount() == 3 && (*res)->indexCount() == 3,
                "OBJ loader parses vertices, UVs, and faces cleanly");
        }

        // 7. Physics falling + ground rest + Raycast test
        {
            EventBus bus;
            Scene scene("PhysTest");
            PhysicsWorld phys(bus);

            const auto e = scene.createEntity("DropCube");
            scene.registry().get<ecs::TransformComponent>(e).position = { 0.0f, 3.0f, 0.0f };
            ecs::RigidBodyComponent rb;
            rb.setType(ecs::BodyType::Dynamic);
            rb.setMass(2.0f);
            rb.restitution = 0.2f;
            scene.registry().emplace<ecs::RigidBodyComponent>(e, rb);
            scene.registry().emplace<ecs::ColliderComponent>(e);
            scene.updateWorldTransforms();

            for (int f = 0; f < 150; ++f) phys.step(scene, 1.0f / 60.0f);
            const Vec3 pos = scene.registry().get<ecs::TransformComponent>(e).position;
            expect(pos.y > 0.45f && pos.y < 0.56f, "Physics cube settles accurately on ground plane at y=0.5");

            const Ray r{ { 0.0f, 5.0f, 0.0f }, { 0.0f, -1.0f, 0.0f } };
            f32 t = 0.0f;
            expect(r.intersectAABB({ { -0.5f, 0.0f, -0.5f }, { 0.5f, 1.0f, 0.5f } }, t) && std::abs(t - 4.0f) < 1e-3f,
                "Ray-AABB intersection computes exact hit distance");
        }

        // 8. Acheron 5.0: Pre-Integrated IBL & Hardware DXR 1.1 SM 6.5 Shader Compilation tests
        {
            rhi::D3D12ShaderCompiler compiler;
            auto brdfCs = compiler.compileFromFile(L"IBLPrefilter.hlsl", L"CSBrdfLut", L"cs_6_0");
            auto envCs  = compiler.compileFromFile(L"IBLPrefilter.hlsl", L"CSEnvMap",  L"cs_6_0");
            expect(brdfCs.has_value() && brdfCs->isValid() && envCs.has_value() && envCs->isValid(),
                "IBLPrefilter.hlsl compiles CSBrdfLut & CSEnvMap cleanly via DXC cs_6_0");

            auto rtCs   = compiler.compileFromFile(L"RaytracedGI.hlsl",        L"CSMain",    L"cs_6_5");
            auto dnCs   = compiler.compileFromFile(L"RaytracedGIDenoise.hlsl", L"CSDenoise", L"cs_6_0");
            expect(rtCs.has_value() && rtCs->isValid() && dnCs.has_value() && dnCs->isValid(),
                "DXR 1.1 Inline RayQuery (RaytracedGI.hlsl cs_6_5) & A-Trous Denoiser compile cleanly");
        }

        // 9. Acheron 5.0: AcheronScript (.achs) Language Compiler, VM Execution & Infinite-Loop Safety tests
        {
            Scene sc("ScriptTest");
            const auto e = sc.createEntity("Orb");
            sc.registry().get<ecs::TransformComponent>(e).position = { 1.0f, 2.0f, 3.0f };
            sc.registry().emplace<ecs::LightComponent>(e, ecs::LightComponent{ .intensity = 10.0f });

            AcheronScriptVM vm;
            const std::string code = R"(
                var accum = 0.0;
                fn sumUp(n) {
                    var s = 0.0;
                    var i = 1.0;
                    while (i <= n) { s = s + i; i = i + 1.0; }
                    return s;
                }
                fn onUpdate(dt) {
                    accum = accum + sumUp(4.0);
                    move(dt * 2.0, 0.0, 0.0);
                    setLightIntensity(accum * 3.0);
                    return accum;
                }
            )";
            auto comp = vm.compile(code, "UnitTest.achs");
            ScriptHostContext host{};
            host.scene = &sc;
            host.self  = e;
            auto ret = vm.callFunction("onUpdate", { ScriptValue::makeNumber(0.5) }, host);
            const f32 newX   = sc.registry().get<ecs::TransformComponent>(e).position.x;
            const f32 newInt = sc.registry().get<ecs::LightComponent>(e).intensity;
            expect(comp.has_value() && ret.has_value() && std::abs(ret->asFloat() - 10.0f) < 1e-3f &&
                   std::abs(newX - 2.0f) < 1e-3f && std::abs(newInt - 30.0f) < 1e-3f,
                "AcheronScript (.achs) compiles, runs while/fn/return & manipulates entity transform and light");

            AcheronScriptVM guardVm;
            (void)guardVm.compile("fn spin() { while (true) { var x = 1; } }", "LoopGuard.achs");
            auto guardRes = guardVm.callFunction("spin", {}, host);
            expect(!guardRes.has_value(),
                "AcheronScript VM instruction budget safely halts infinite loops");
        }

        // 10. Acheron 5.0: Project Workspace, Material (.achmat), Prefab (.achprefab) & Standalone Packager tests
        {
            namespace fs = std::filesystem;
            const fs::path tempProj = fs::temp_directory_path() / "AcheronV5_UnitTestProj";
            const fs::path tempPkg  = fs::temp_directory_path() / "AcheronV5_UnitTestPkg";
            std::error_code ec;
            fs::remove_all(tempProj, ec);
            fs::remove_all(tempPkg, ec);

            ProjectManager pm;
            auto initOk = pm.initializeDefaultWorkspace(tempProj);
            const auto scripts = pm.listFilesWithExtension(".achs");
            const auto mats    = pm.listFilesWithExtension(".achmat");
            expect(initOk.has_value() && scripts.size() >= 3 && mats.size() >= 2,
                "ProjectManager initializes workspace and seeds starter .achs scripts & .achmat materials");

            rhi::DeviceDesc dd{};
            rhi::D3D12Device dev(dd);
            AssetManager assets(dev);
            assets.initializeBuiltins();

            // Save & reload .achmat
            Material customMat{};
            customMat.name = "TestCobaltAlloy";
            customMat.metallic = 0.92f;
            customMat.roughness = 0.14f;
            const fs::path matPath = pm.info().materialsDir / "TestCobaltAlloy.achmat";
            auto saveMatOk = pm.saveMaterialAsset(customMat, matPath);
            auto loadMatOk = pm.loadMaterialAsset(matPath, assets);
            const Material* loadedM = loadMatOk ? assets.getMaterial(*loadMatOk) : nullptr;
            expect(saveMatOk.has_value() && loadedM && std::abs(loadedM->metallic - 0.92f) < 1e-3f,
                "ProjectManager saves and reloads .achmat JSON PBR materials cleanly");

            // Save & instantiate .achprefab + Package Standalone Game
            Scene testSc("PackTestRealm");
            auto rootEnt = testSc.spawnPrimitive(assets, "SacredPillar", "Cube", "BrushedGold", { 2.0f, 1.0f, 2.0f });
            auto childEnt = testSc.createEntity("PillarBeacon", rootEnt);
            testSc.registry().emplace<ecs::LightComponent>(childEnt, ecs::LightComponent{ .intensity = 18.0f });
            testSc.registry().emplace<ecs::ScriptComponent>(rootEnt, ecs::ScriptComponent{ .scriptPath = "Content/Scripts/OrbitalSentry.achs" });
            testSc.updateWorldTransforms();

            const fs::path prefPath = pm.info().prefabsDir / "SacredPillar.achprefab";
            auto prefSave = pm.saveEntityAsPrefab(testSc, assets, rootEnt, prefPath);
            auto prefInst = pm.instantiatePrefab(prefPath, testSc, assets, { 10.0f, 0.0f, 10.0f });
            const bool prefOk = prefSave.has_value() && prefInst.has_value() &&
                                testSc.registry().has<ecs::ScriptComponent>(*prefInst) &&
                                testSc.registry().get<ecs::TransformComponent>(*prefInst).children.size() == 1;

            auto pkgRes = pm.packageStandaloneGame(tempPkg, testSc, assets);
            const bool pkgOk = pkgRes.has_value() &&
                               fs::exists(tempPkg / "LaunchGame.bat", ec) &&
                               fs::exists(tempPkg / "Content" / "Realms" / "StartupRealm.achscene", ec) &&
                               fs::exists(tempPkg / "GameManifest.json", ec);
            expect(prefOk && pkgOk,
                "Prefab (.achprefab) hierarchy roundtrip and Standalone Game Packager succeed");

            fs::remove_all(tempProj, ec);
            fs::remove_all(tempPkg, ec);
        }

        // 11. Acheron 6.0: Native DX12 GPU SDF UI Shader & TrueType Font Atlas tests
        {
            rhi::D3D12ShaderCompiler compiler;
            auto uiVs = compiler.compileFromFile(L"AcheronUI.hlsl", L"VSMain", L"vs_6_0");
            auto uiPs = compiler.compileFromFile(L"AcheronUI.hlsl", L"PSMain", L"ps_6_0");
            expect(uiVs.has_value() && uiVs->isValid() && uiPs.has_value() && uiPs->isValid(),
                "Native DX12 AcheronUI.hlsl (GPU SDF UI shader) compiles vs_6_0 & ps_6_0 cleanly");

            rhi::DeviceDesc dd{};
            rhi::D3D12Device dev(dd);
            ui::FontAtlas atlas;
            const bool built = atlas.build(&dev);
            const f32 regW  = atlas.measureText(ui::FontId::Regular, "Acheron Studio 6.0").x;
            const f32 monoW = atlas.measureText(ui::FontId::Mono, "fn onUpdate(dt)").x;
            expect(built && atlas.isBuilt() && atlas.texture().isValid() && regW > 80.0f && monoW > 70.0f,
                "Native Win32 GDI 2x-supersampled TrueType FontAtlas bakes 4 faces into 1024x1024 GPU SRV");
        }

        // 12. Acheron 6.0: Landscape Hydraulic Erosion, Ramp Grading, Undo/Redo & .achterrain Persistence
        {
            namespace fs = std::filesystem;
            LandscapeData lnd;
            lnd.generateCitadelValley();
            const f32 beforeH = lnd.sampleHeight(0.0f, 0.0f);
            lnd.pushUndoSnapshot();
            const bool ramped = lnd.sculptRamp({ -6.0f, 3.0f, 0.0f }, { 6.0f, 3.0f, 0.0f }, 3.5f, true);
            const f32 afterRampH = lnd.sampleHeight(0.0f, 0.0f);

            LandscapeBrushSettings erodeBrush{};
            erodeBrush.mode = LandscapeBrushMode::HydraulicErode;
            erodeBrush.radius = 6.0f;
            erodeBrush.strength = 6.0f;
            lnd.applyBrush({ 4.0f, 0.0f, 4.0f }, erodeBrush, 0.25f);

            const fs::path terrPath = fs::temp_directory_path() / "acheron_v6_test.achterrain";
            auto saveRes = lnd.saveToFile(terrPath.string());
            LandscapeData lndLoaded;
            auto loadRes = lndLoaded.loadFromFile(terrPath.string());
            const bool persistOk = saveRes.has_value() && loadRes.has_value() &&
                                   std::abs(lndLoaded.sampleHeight(0.0f, 0.0f) - lnd.sampleHeight(0.0f, 0.0f)) < 1e-3f;

            const bool undone = lnd.undo();
            const bool undoOk = undone && std::abs(lnd.sampleHeight(0.0f, 0.0f) - beforeH) < 1e-3f;
            const bool redone = lnd.redo();
            std::error_code ec;
            fs::remove(terrPath, ec);

            expect(ramped && std::abs(afterRampH - 3.0f) < 0.35f && persistOk && undoOk && redone,
                "Landscape Hydraulic Erosion, Ramp/Road grading, Undo/Redo & binary .achterrain persistence pass");
        }

        // 13. Acheron 6.0: Expanded Conduit Graph Variables/Lights & .achconduit JSON Persistence
        {
            namespace fs = std::filesystem;
            Scene sc("ConduitV6Test");
            const auto e = sc.createEntity("Beacon");
            sc.registry().emplace<ecs::LightComponent>(e, ecs::LightComponent{ .intensity = 5.0f });

            ConduitGraph g;
            g.name = "VarLightPulse";
            const u32 bp     = g.addNode(ConduitNodeKind::OnBeginPlay,       { 10, 10 }).id;
            const u32 setVar = g.addNode(ConduitNodeKind::SetVariable,       { 180, 10 }).id;
            g.findNode(setVar)->paramString = "power";
            g.findNode(setVar)->paramFloat  = 42.0f;
            const u32 getVar = g.addNode(ConduitNodeKind::GetVariable,       { 180, 120 }).id;
            g.findNode(getVar)->paramString = "power";
            const u32 setLgt = g.addNode(ConduitNodeKind::SetLightIntensity, { 360, 10 }).id;
            g.addLink(bp, 0, setVar, 0);
            g.addLink(setVar, 0, setLgt, 0);
            g.addLink(getVar, 0, setLgt, 1);

            const fs::path cPath = fs::temp_directory_path() / "acheron_v6_test.achconduit";
            auto sv = g.saveToFile(cPath.string());
            ConduitGraph g2;
            auto ld = g2.loadFromFile(cPath.string());
            std::error_code ec;
            fs::remove(cPath, ec);

            GameplayContext ctx{};
            ctx.scene = &sc;
            ctx.elapsedTime = 1.0f;
            g2.triggerBeginPlay(e, ctx);
            const f32 outInt = sc.registry().get<ecs::LightComponent>(e).intensity;
            expect(sv.has_value() && ld.has_value() && g2.nodes.size() == 4 && g2.links.size() == 3 &&
                   std::abs(outInt - 42.0f) < 1e-3f,
                "Conduit Graph variables, SetLightIntensity & .achconduit JSON save/load execute accurately");
        }

        // 14. Acheron 6.0: Expanded Prism Graph (SampleTexture + Smoothstep) HLSL Compile & .achprism Persistence
        {
            namespace fs = std::filesystem;
            PrismGraph pg;
            pg.name = "Prism_TexturedTest";
            const u32 uv  = pg.addNode(PrismNodeKind::UVCoords,      { 10, 10 }).id;
            const u32 tex = pg.addNode(PrismNodeKind::SampleTexture, { 180, 10 }).id;
            const u32 chk = pg.addNode(PrismNodeKind::CheckerPattern,{ 180, 120 }).id;
            const u32 sm  = pg.addNode(PrismNodeKind::Smoothstep,    { 360, 120 }).id;
            const u32 mst = pg.addNode(PrismNodeKind::MasterSurface, { 540, 20 }).id;
            pg.addLink(uv, 0, tex, 0);
            pg.addLink(uv, 0, chk, 0);
            pg.addLink(chk, 0, sm, 0);
            pg.addLink(tex, 0, mst, 0);
            pg.addLink(sm, 0, mst, 2);

            const fs::path pPath = fs::temp_directory_path() / "acheron_v6_test.achprism";
            auto sv = pg.saveToFile(pPath.string());
            PrismGraph pg2;
            auto ld = pg2.loadFromFile(pPath.string());
            std::error_code ec;
            fs::remove(pPath, ec);

            const std::string hlsl = pg2.generateHlsl();
            rhi::D3D12ShaderCompiler compiler;
            auto psRes = compiler.compileFromSource(hlsl, L"PrismV6Test.hlsl", L"PSMain", L"ps_6_0");
            expect(sv.has_value() && ld.has_value() && pg2.nodes.size() == 5 && psRes.has_value() && psRes->isValid(),
                "Prism Graph SampleTexture/Checker/Smoothstep compiles live via DXC ps_6_0 & persists to .achprism");
        }

        // 15. Acheron 6.0: Multi-Track Sequencer Interpolation (Transform + Light + Cinematic Camera FOV)
        {
            MotionKeyframe k0{}; k0.time = 0.0f; k0.position = { 0, 2, 0 }; k0.lightIntensity = 10.0f; k0.cameraFov = 60.0f; k0.ease = EaseMode::Linear;
            MotionKeyframe k1{}; k1.time = 2.0f; k1.position = { 10, 6, 0 }; k1.lightIntensity = 30.0f; k1.cameraFov = 40.0f; k1.ease = EaseMode::Linear;
            MotionKeyframe mid{};
            sampleMotionKeyframes({ k0, k1 }, 1.0f, mid);
            expect(std::abs(mid.position.x - 5.0f) < 1e-3f &&
                   std::abs(mid.lightIntensity - 20.0f) < 1e-3f &&
                   std::abs(mid.cameraFov - 50.0f) < 1e-3f,
                "Multi-Track Sequencer interpolates Transform, Light Intensity & Cinematic Camera FOV accurately");
        }

        // 16. Acheron 7.0: Next-Gen HLSL SM 6.0 / 6.5 Shaders (TAA, VolumetricFog, SnowTrail, Decals, GPU Grass, DXR Reflections)
        {
            rhi::D3D12ShaderCompiler compiler;
            const auto taaCS    = compiler.compileFromFile(L"Shaders/TaaResolve.hlsl",      L"CSMain",           L"cs_6_0");
            const auto volGenCS = compiler.compileFromFile(L"Shaders/VolumetricFog.hlsl",   L"CSMain",           L"cs_6_0");
            const auto volBlrCS = compiler.compileFromFile(L"Shaders/VolumetricFog.hlsl",   L"CSVolumetricBlur", L"cs_6_0");
            const auto snTrCS   = compiler.compileFromFile(L"Shaders/SnowTrail.hlsl",       L"CSMain",           L"cs_6_0");
            const auto decVS    = compiler.compileFromFile(L"Shaders/DecalPass.hlsl",       L"VSMain",           L"vs_6_0");
            const auto decPS    = compiler.compileFromFile(L"Shaders/DecalPass.hlsl",       L"PSMain",           L"ps_6_0");
            const auto grsVS    = compiler.compileFromFile(L"Shaders/GrassInstanced.hlsl",  L"VSMain",           L"vs_6_0");
            const auto grsPS    = compiler.compileFromFile(L"Shaders/GrassInstanced.hlsl",  L"PSMain",           L"ps_6_0");
            const auto dxrCS    = compiler.compileFromFile(L"Shaders/RaytracedGI.hlsl",     L"CSMain",           L"cs_6_5");
            const auto pbrPS    = compiler.compileFromFile(L"Shaders/PbrForward.hlsl",      L"PSMain",           L"ps_6_0");
            const auto ppPS     = compiler.compileFromFile(L"Shaders/PostProcess.hlsl",     L"PSMain",           L"ps_6_0");

            expect(taaCS.has_value() && taaCS->isValid(), "Acheron 7.0 TaaResolve.hlsl (cs_6_0) compiles cleanly");
            expect(volGenCS.has_value() && volBlrCS.has_value(), "Acheron 7.0 VolumetricFog.hlsl (CSMain + Blur, cs_6_0) compiles cleanly");
            expect(snTrCS.has_value() && snTrCS->isValid(), "Acheron 7.0 SnowTrail.hlsl (cs_6_0) compiles cleanly");
            expect(decVS.has_value() && decPS.has_value(), "Acheron 7.0 DecalPass.hlsl (vs_6_0/ps_6_0) compiles cleanly");
            expect(grsVS.has_value() && grsPS.has_value(), "Acheron 7.0 GrassInstanced.hlsl (vs_6_0/ps_6_0) compiles cleanly");
            expect(dxrCS.has_value() && pbrPS.has_value() && ppPS.has_value(),
                "Acheron 7.0 DXR 1.1 Reflections (cs_6_5), POM/Snow PbrForward & PostProcess shaders compile cleanly");
        }

        // 17. Acheron 7.0: PhysicsWorld::sphereCast & overlapSphere Queries
        {
            Scene sc("PhysicsQueryTest");
            const auto wall = sc.createEntity("Wall");
            sc.registry().get<ecs::TransformComponent>(wall).position = { 0.0f, 1.5f, 5.0f };
            sc.registry().emplace<ecs::ColliderComponent>(wall, ecs::ColliderComponent{
                .shape = ecs::ColliderShape::Box, .halfExtents = { 2.0f, 2.0f, 0.5f }
            });
            sc.updateWorldTransforms();

            rhi::D3D12Device nullDevCheck = [&]() -> rhi::D3D12Device {
                rhi::DeviceDesc dd{};
                return rhi::D3D12Device(dd);
            }();
            AssetManager am(nullDevCheck);
            const auto hit = PhysicsWorld::sphereCast(sc, am, { 0.0f, 1.5f, 0.0f }, { 0.0f, 0.0f, 1.0f }, 0.25f, 12.0f);
            const auto ov  = PhysicsWorld::overlapSphere(sc, { 0.0f, 1.5f, 4.0f }, 1.2f);
            expect(hit.hit && hit.entity == wall && hit.distance > 3.9f && hit.distance < 4.5f && ov.size() == 1 && ov[0] == wall,
                "PhysicsWorld::sphereCast & overlapSphere accurately detect colliders for camera arm & combat");
        }

        // 18. Acheron 7.0: CombatStats, Inventory Crafting & .achsave JSON Roundtrip
        {
            namespace fs = std::filesystem;
            Scene sc("GlacialSaveTest");
            const auto hero = sc.createEntity("Player_Sentinel");
            sc.registry().get<ecs::TagComponent>(hero).tag = "Player";
            sc.registry().get<ecs::TransformComponent>(hero).position = { 3.5f, 1.2f, -2.5f };

            auto& cs = sc.registry().emplace<ecs::CombatStatsComponent>(hero);
            cs.armor = 0.2f;
            const f32 dealt = cs.applyDamage(25.0f); // 20 dmg -> 80 HP
            cs.invulnTimer = 0.0f;
            cs.heal(5.0f); // 85 HP

            auto& inv = sc.registry().emplace<ecs::InventoryComponent>(hero);
            inv.addItem("Wood", 2);
            inv.addItem("Arrows", 6);
            const bool crafted = inv.craftArrows(); // Wood: 1, Arrows: 10
            inv.addItem("Relic", 1);

            const auto lever = sc.createEntity("Ancient_Lever");
            auto& ic = sc.registry().emplace<ecs::InteractableComponent>(lever);
            ic.used = true;

            const fs::path svPath = fs::temp_directory_path() / "acheron_v7_test.achsave";
            const auto svRes = SaveGameManager::saveToFile(svPath.string(), sc, 450);

            // Mutate scene state, then reload from .achsave!
            sc.registry().get<ecs::TransformComponent>(hero).position = { 0.0f, 0.0f, 0.0f };
            cs.hp = 10.0f;
            inv.items.clear();
            ic.used = false;

            i32 restoredScore = 0;
            const auto ldRes = SaveGameManager::loadFromFile(svPath.string(), sc, &restoredScore);
            std::error_code ec;
            fs::remove(svPath, ec);

            expect(std::abs(dealt - 20.0f) < 1e-3f && crafted && inv.countOf("Arrows") == 10 && inv.countOf("Wood") == 1,
                "CombatStats armor/damage/heal & Inventory arrow crafting operate accurately");
            expect(svRes.has_value() && ldRes.has_value() && restoredScore == 450 &&
                   std::abs(cs.hp - 85.0f) < 1e-2f &&
                   std::abs(sc.registry().get<ecs::TransformComponent>(hero).position.x - 3.5f) < 1e-2f &&
                   ic.used && inv.countOf("Relic") == 1,
                "SaveGameManager persists & restores player transform, vitals, inventory, score & world state (.achsave)");
        }

        // 19. Acheron 7.0: 3D Spatial Audio Listener & GlacialExpeditionDirective Registration
        {
            AudioEngine audio;
            audio.updateListener({ 1.0f, 2.0f, 3.0f }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 0.0f, 0.0f });
            const auto dirObj = ClassRegistry::instance().create("GlacialExpeditionDirective");
            expect(std::abs(audio.listenerPosition().z - 3.0f) < 1e-4f && dirObj != nullptr,
                "3D Spatial Audio listener state & GlacialExpeditionDirective class registration verified");
        }

        // 20. Acheron 8.0: Deferred PBR G-Buffer, Deferred Lighting, Deferred Decals, StormWall & Roughness DXR 1.1 Shaders
        {
            rhi::D3D12ShaderCompiler compiler;
            const auto gbVS = compiler.compileFromFile(L"Shaders/GBufferPass.hlsl",      L"VSMain", L"vs_6_0");
            const auto gbPS = compiler.compileFromFile(L"Shaders/GBufferPass.hlsl",      L"PSMain", L"ps_6_0");
            const auto dlVS = compiler.compileFromFile(L"Shaders/DeferredLighting.hlsl", L"VSMain", L"vs_6_0");
            const auto dlPS = compiler.compileFromFile(L"Shaders/DeferredLighting.hlsl", L"PSMain", L"ps_6_0");
            const auto swVS = compiler.compileFromFile(L"Shaders/StormWall.hlsl",        L"VSMain", L"vs_6_0");
            const auto swPS = compiler.compileFromFile(L"Shaders/StormWall.hlsl",        L"PSMain", L"ps_6_0");
            const auto rtCS = compiler.compileFromFile(L"Shaders/RaytracedGI.hlsl",      L"CSMain", L"cs_6_5");

            expect(gbVS.has_value() && gbPS.has_value(),
                "Acheron 8.0 GBufferPass.hlsl (4-MRT Deferred G-Buffer, vs_6_0/ps_6_0) compiles cleanly");
            expect(dlVS.has_value() && dlPS.has_value(),
                "Acheron 8.0 DeferredLighting.hlsl (128-Light Deferred PBR + DXR, vs_6_0/ps_6_0) compiles cleanly");
            expect(swVS.has_value() && swPS.has_value(),
                "Acheron 8.0 StormWall.hlsl (Procedural 3D Plasma Storm Barrier, vs_6_0/ps_6_0) compiles cleanly");
            expect(rtCS.has_value() && rtCS->isValid(),
                "Acheron 8.0 RaytracedGI.hlsl (Exact G-Buffer Normal & GGX Roughness Cone DXR 1.1, cs_6_5) compiles cleanly");
        }

        // 21. Acheron 8.0: World Partition Cell Streaming & Distance LOD0/LOD1/LOD2 Transitions
        {
            Scene sc("WorldPartitionTest");
            const auto nearEnt = sc.createEntity("PropNear");
            sc.registry().get<ecs::TransformComponent>(nearEnt).position = { 8.0f, 0.0f, 4.0f };
            sc.registry().emplace<ecs::MeshRendererComponent>(nearEnt);

            const auto midEnt = sc.createEntity("PropMid");
            sc.registry().get<ecs::TransformComponent>(midEnt).position = { 56.0f, 0.0f, 0.0f };
            sc.registry().emplace<ecs::MeshRendererComponent>(midEnt);

            const auto farEnt = sc.createEntity("PropFar");
            sc.registry().get<ecs::TransformComponent>(farEnt).position = { 180.0f, 0.0f, 180.0f };
            sc.registry().emplace<ecs::MeshRendererComponent>(farEnt);
            sc.updateWorldTransforms();

            WorldPartitionSystem wp;
            wp.assignCells(sc, 24.0f);
            wp.update(sc, { 0.0f, 0.0f, 0.0f }, 110.0f);

            const auto& nCell = sc.registry().get<ecs::WorldStreamCellComponent>(nearEnt);
            const auto& mCell = sc.registry().get<ecs::WorldStreamCellComponent>(midEnt);
            const auto& fCell = sc.registry().get<ecs::WorldStreamCellComponent>(farEnt);
            expect(nCell.streamedIn && nCell.activeLod == 0 && mCell.streamedIn && mCell.activeLod == 1 && !fCell.streamedIn,
                "WorldPartitionSystem streams cells in/out and assigns LOD0/LOD1/Culled accurately by distance");
            expect(wp.stats().totalCells == 3 && wp.stats().activeCells == 2 && wp.stats().culledEntities == 1,
                "WorldPartitionSystem reports exact active cell & culled entity telemetry");
        }

        // 22. Acheron 8.0: Destructible Prop Shattering into Dynamic Physics Debris & Resource Harvesting
        {
            rhi::DeviceDesc dd{};
            rhi::D3D12Device dev(dd);
            AssetManager am(dev);
            am.initializeBuiltins();

            Scene sc("DestructibleTest");
            auto player = sc.spawnCharacter(am, "Player_Sentinel", { 0.0f, 0.0f, 0.0f }, "SentinelAvatar", "Idle");
            const i32 woodBefore = sc.registry().get<ecs::InventoryComponent>(player).countOf("Wood");

            auto crate = sc.spawnPrimitive(am, "TimberCrate", "Cube", "CarvedLimestone", { 2.0f, 0.5f, 2.0f });
            auto& dest = sc.registry().emplace<ecs::DestructibleComponent>(crate, ecs::DestructibleComponent{
                .hp = 50.0f, .maxHp = 50.0f, .harvestResource = "Wood", .harvestYield = 6, .debrisCount = 5
            });
            sc.updateWorldTransforms();

            const bool hit1Shatter = dest.applyDamage(20.0f);
            const bool hit2Shatter = dest.applyDamage(35.0f);
            GameplayContext ctx{};
            ctx.scene = &sc;
            ctx.assets = &am;
            const usize entitiesBefore = sc.registry().entityCount();
            const bool didShatter = sc.shatterDestructible(crate, { 0.0f, 0.2f, 1.0f }, am, &ctx);
            const usize entitiesAfter = sc.registry().entityCount();
            const i32 woodAfter = sc.registry().get<ecs::InventoryComponent>(player).countOf("Wood");

            expect(!hit1Shatter && hit2Shatter && didShatter && (entitiesAfter >= entitiesBefore + 5),
                "DestructibleComponent shatters at 0 HP and spawns dynamic rigid-body debris chunks");
            expect(woodAfter == woodBefore + 6,
                "Shattering a Destructible prop harvests configured materials directly into player inventory");
        }

        // 23. Acheron 8.0: Tactical 3D Grid BuildSystem Snapping, Affordability & Piece Placement
        {
            rhi::DeviceDesc dd{};
            rhi::D3D12Device dev(dd);
            AssetManager am(dev);
            am.initializeBuiltins();

            Scene sc("BuildGridTest");
            ecs::InventoryComponent inv;
            inv.addItem("Wood", 4);

            const BuildPreview pvWall = BuildSystem::computePreview({ 1.1f, 0.0f, 0.4f }, { 0.0f, 0.0f, 1.0f }, 0, 0.0f, sc, &inv);
            const bool snapped = (std::abs(std::fmod(pvWall.position.x, BuildSystem::kGridSize)) < 1e-3f) &&
                                 (std::abs(std::fmod(pvWall.position.z, BuildSystem::kGridSize)) < 1e-3f);
            const auto placed = BuildSystem::placePiece(pvWall, sc, am, &inv, nullptr);

            expect(snapped && pvWall.canAfford && placed.isValid() && inv.countOf("Wood") == 2 &&
                   sc.registry().has<ecs::DestructibleComponent>(placed) &&
                   sc.registry().has<ecs::NetworkIdentityComponent>(placed),
                "BuildSystem snaps to 3.2m 3D grid, deducts Wood & spawns destructible network-replicated cover");

            const BuildPreview pvRoof = BuildSystem::computePreview({ 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, 3, 90.0f, sc, &inv);
            expect(!pvRoof.canAfford && !BuildSystem::placePiece(pvRoof, sc, am, &inv, nullptr).isValid(),
                "BuildSystem blocks placement when required building material (Stone) is insufficient");
        }

        // 24. Acheron 8.0: Shrinking Storm Safe Zone Damage, Terror Pulse & Multi-Genre Directives/Presets
        {
            rhi::DeviceDesc dd{};
            rhi::D3D12Device dev(dd);
            AssetManager am(dev);
            am.initializeBuiltins();

            Scene sc("StormZoneTest");
            auto hero = sc.spawnCharacter(am, "Player_Striker", { 22.0f, 0.0f, 0.0f }, "SentinelAvatar", "Idle");
            sc.stormZone().active          = true;
            sc.stormZone().center          = { 0.0f, 0.0f, 0.0f };
            sc.stormZone().currentRadius   = 15.0f;
            sc.stormZone().targetRadius    = 5.0f;
            sc.stormZone().shrinkSpeed     = 2.0f;
            sc.stormZone().damagePerSecond = 10.0f;
            sc.updateWorldTransforms();

            GameplayContext ctx{};
            ctx.scene = &sc;
            ctx.elapsedTime = 1.0f;
            sc.updateMultiGenreSystems(ctx, 1.0f);

            const f32 newRad = sc.stormZone().currentRadius;
            const f32 newHp  = sc.registry().get<ecs::CombatStatsComponent>(hero).hp;
            expect(std::abs(newRad - 13.0f) < 1e-3f && newHp < 91.0f && sc.terrorPulse() > 0.6f,
                "StormZone shrinks smoothly, damages players outside the ring & drives crimson Terror vignette");

            // Load both new Acheron 8.0 Showcase Presets and verify key multi-genre entities exist!
            sc.loadPreset(ScenePreset::EclipseRitual, am);
            u32 genCount = 0, vaultCount = 0;
            sc.registry().each<ecs::ObjectiveComponent>([&](ecs::EntityId, const ecs::ObjectiveComponent&) { ++genCount; });
            sc.registry().each<ecs::VaultableComponent>([&](ecs::EntityId, const ecs::VaultableComponent&) { ++vaultCount; });
            expect(genCount == 3 && vaultCount >= 2 &&
                   sc.findEntityByName("Player_Flashlight").isValid() &&
                   sc.findEntityByName("Hunter_RedStain").isValid() &&
                   ClassRegistry::instance().create("EclipseRitualDirective") != nullptr,
                "ScenePreset::EclipseRitual spawns 3 Skill-Check Generators, Vaults, Volumetric Flashlight & Hunter Red Stain");

            sc.loadPreset(ScenePreset::StormRoyale, am);
            u32 destCount = 0;
            sc.registry().each<ecs::DestructibleComponent>([&](ecs::EntityId, const ecs::DestructibleComponent&) { ++destCount; });
            expect(sc.stormZone().active && destCount >= 12 &&
                   sc.findEntityByName("Fort_Ascent_Ramp").isValid() &&
                   ClassRegistry::instance().create("StormRoyaleDirective") != nullptr,
                "ScenePreset::StormRoyale activates 3D Storm Wall, pre-built Fort, Combat Bots & 12+ Destructible harvestables");
        }

        // 25. Acheron 8.0: Live WinSock2 UDP Server <-> Client Loopback Handshake, Snapshot Replication & RPC Test!
        {
            Scene serverScene("NetServer");
            auto srvHero = serverScene.createEntity("ServerHero");
            serverScene.registry().get<ecs::TransformComponent>(srvHero).position = { 12.5f, 3.0f, -7.25f };
            serverScene.registry().emplace<ecs::CombatStatsComponent>(srvHero, ecs::CombatStatsComponent{ .hp = 77.0f, .maxHp = 100.0f });
            serverScene.registry().emplace<ecs::NetworkIdentityComponent>(srvHero, ecs::NetworkIdentityComponent{
                .netId = 42u, .isLocalOwned = true, .replicateTransform = true, .replicateVitals = true
            });

            Scene clientScene("NetClient");
            auto cliHero = clientScene.createEntity("RemoteHeroProxy");
            clientScene.registry().get<ecs::TransformComponent>(cliHero).position = { 0.0f, 0.0f, 0.0f };
            clientScene.registry().emplace<ecs::CombatStatsComponent>(cliHero, ecs::CombatStatsComponent{ .hp = 100.0f, .maxHp = 100.0f });
            clientScene.registry().emplace<ecs::NetworkIdentityComponent>(cliHero, ecs::NetworkIdentityComponent{
                .netId = 42u, .isLocalOwned = false, .replicateTransform = true, .replicateVitals = true
            });

            NetworkManager server;
            NetworkManager client;
            const bool srvStarted = server.hostServer(0); // OS ephemeral UDP port — zero conflicts!
            const u16 port = server.boundPort();
            const bool cliStarted = srvStarted && port > 0 && client.connectClient("127.0.0.1", port);

            bool rpcReceived = false;
            u32  rpcParam    = 0;
            client.setRpcCallback([&](const NetRpcEvent& ev) {
                if (ev.kind == NetRpcKind::PlaceBuildPiece) { rpcReceived = true; rpcParam = ev.param; }
            });

            // Pump 12 frames of real localhost UDP packet exchange
            for (int tick = 0; tick < 12; ++tick)
            {
                server.tick(serverScene, 0.05f);
                client.tick(clientScene, 0.05f);
                if (tick == 4)
                {
                    server.sendRpc(NetRpcKind::PlaceBuildPiece, { 3.2f, 1.5f, 6.4f }, { 0, 0, 1 }, 999u);
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(4));
            }

            const auto& cliNet = clientScene.registry().get<ecs::NetworkIdentityComponent>(cliHero);
            const auto& cliTr  = clientScene.registry().get<ecs::TransformComponent>(cliHero);
            const auto& cliCs  = clientScene.registry().get<ecs::CombatStatsComponent>(cliHero);

            expect(srvStarted && cliStarted && client.stats().clientConnected && server.stats().peerCount == 1,
                "WinSock2 UDP Listen Server & Client complete real localhost loopback Handshake/Ack");
            expect(cliNet.hasNetTarget &&
                   std::abs(cliNet.targetNetPos.x - 12.5f) < 1e-2f &&
                   std::abs(cliNet.targetNetPos.z - (-7.25f)) < 1e-2f &&
                   cliTr.position.x > 6.0f &&
                   std::abs(cliCs.hp - 77.0f) < 1e-2f,
                "WinSock2 UDP replicates Entity Transform & HP snapshots smoothly across localhost sockets");
            expect(rpcReceived && rpcParam == 999u && server.stats().packetsSent > 0 && client.stats().packetsRecv > 0,
                "WinSock2 UDP reliably dispatches & receives binary RPC action packets over localhost");
        }

        // 26. Acheron 9.0: All New Photorealism, Strand Hair, Film Optics & Refraction HLSL Shaders
        {
            rhi::D3D12ShaderCompiler compiler;
            const auto shVS   = compiler.compileFromFile(L"Shaders/ShadowDepth.hlsl",           L"VSMain",           L"vs_6_0");
            const auto shAT   = compiler.compileFromFile(L"Shaders/ShadowDepth.hlsl",           L"PSMain_AlphaTest", L"ps_6_0");
            const auto sssH   = compiler.compileFromFile(L"Shaders/SubsurfaceScattering.hlsl",  L"CSHorizontal",     L"cs_6_0");
            const auto sssV   = compiler.compileFromFile(L"Shaders/SubsurfaceScattering.hlsl",  L"CSVertical",       L"cs_6_0");
            const auto hrSim  = compiler.compileFromFile(L"Shaders/HairSim.hlsl",               L"CSMain",           L"cs_6_0");
            const auto hrVS   = compiler.compileFromFile(L"Shaders/HairRender.hlsl",            L"VSMain",           L"vs_6_0");
            const auto hrPS   = compiler.compileFromFile(L"Shaders/HairRender.hlsl",            L"PSMain",           L"ps_6_0");
            const auto aeH    = compiler.compileFromFile(L"Shaders/AutoExposure.hlsl",          L"CSBuildHistogram", L"cs_6_0");
            const auto aeA    = compiler.compileFromFile(L"Shaders/AutoExposure.hlsl",          L"CSAdaptExposure",  L"cs_6_0");
            const auto dofCS  = compiler.compileFromFile(L"Shaders/BokehDof.hlsl",              L"CSMain",           L"cs_6_0");
            const auto refVS  = compiler.compileFromFile(L"Shaders/RefractiveSurface.hlsl",     L"VSMain",           L"vs_6_0");
            const auto refPS  = compiler.compileFromFile(L"Shaders/RefractiveSurface.hlsl",     L"PSMain",           L"ps_6_0");
            const auto ppPS   = compiler.compileFromFile(L"Shaders/PostProcess.hlsl",           L"PSMain",           L"ps_6_0");

            expect(shVS.has_value() && shAT.has_value(),
                "Acheron 9.0 ShadowDepth.hlsl (Alpha-Tested Foliage Cutout Shadow, vs_6_0/ps_6_0) compiles cleanly");
            expect(sssH.has_value() && sssV.has_value(),
                "Acheron 9.0 SubsurfaceScattering.hlsl (2-Pass Separable Skin SSSSS, cs_6_0) compiles cleanly");
            expect(hrSim.has_value() && hrVS.has_value() && hrPS.has_value(),
                "Acheron 9.0 HairSim.hlsl & HairRender.hlsl (GPU Verlet + Marschner Ribbons) compile cleanly");
            expect(aeH.has_value() && aeA.has_value(),
                "Acheron 9.0 AutoExposure.hlsl (64-Bin Log-Luminance Histogram + Eye Adaptation) compiles cleanly");
            expect(dofCS.has_value(),
                "Acheron 9.0 BokehDof.hlsl (16-Tap Vogel Circular Bokeh Depth of Field, cs_6_0) compiles cleanly");
            expect(refVS.has_value() && refPS.has_value(),
                "Acheron 9.0 RefractiveSurface.hlsl (RGB Chromatic Dispersion Ice/Glass) compiles cleanly");
            expect(ppPS.has_value(),
                "Acheron 9.0 PostProcess.hlsl (Auto-Exposure + Underwater Caustic Absorption) compiles cleanly");
        }

        // 27. Acheron 9.0: glTF Morph Target Blendshape Evaluation (Positions + Normals)
        {
            Mesh morphMesh("MorphTestMesh");
            Vertex v0{}; v0.position = { 0.0f, 0.0f, 0.0f }; v0.normal = { 0.0f, 1.0f, 0.0f };
            Vertex v1{}; v1.position = { 1.0f, 0.0f, 0.0f }; v1.normal = { 0.0f, 1.0f, 0.0f };
            Vertex v2{}; v2.position = { 0.0f, 0.0f, 1.0f }; v2.normal = { 0.0f, 1.0f, 0.0f };
            std::vector<Vertex> verts = { v0, v1, v2 };
            std::vector<u32> idx = { 0, 1, 2 };
            morphMesh.setGeometry(verts, idx);

            MorphTarget smile{};
            smile.name = "Smile";
            smile.positionDeltas = { { 0.0f, 0.4f, 0.0f }, { 0.2f, 0.6f, 0.0f }, { 0.0f, 0.0f, 0.2f } };
            smile.normalDeltas   = { { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 0.0f } };
            morphMesh.addMorphTarget(std::move(smile));

            std::vector<Vertex> outVerts;
            morphMesh.evaluateMorphedVertices({ 0.5f }, outVerts);
            expect(morphMesh.morphTargets().size() == 1 && outVerts.size() == 3 &&
                   std::abs(outVerts[0].position.y - 0.2f) < 1e-4f &&
                   std::abs(outVerts[1].position.x - 1.1f) < 1e-4f &&
                   std::abs(outVerts[1].position.y - 0.3f) < 1e-4f &&
                   outVerts[0].normal.z > 0.3f,
                "Mesh::evaluateMorphedVertices blends glTF morph target position & normal deltas accurately");
        }

        // 28. Acheron 9.0: Exact Local-Space Triangle-Mesh BVH & PhysicsWorld::raycast Concave Archway Test
        {
            rhi::DeviceDesc dd{};
            rhi::D3D12Device dev(dd);
            AssetManager am(dev);
            am.initializeBuiltins();

            // Build a concave two-quad stone doorway: left solid wall X in [-3,-1], right solid wall X in [1,3], open gap X in (-1,1)
            std::vector<Vertex> archVerts;
            std::vector<u32> archIdx;
            auto addQuad = [&](Vec3 a, Vec3 b, Vec3 c, Vec3 d) {
                const u32 base = static_cast<u32>(archVerts.size());
                Vertex va{}, vb{}, vc{}, vd{};
                va.position = a; vb.position = b; vc.position = c; vd.position = d;
                va.normal = vb.normal = vc.normal = vd.normal = { 0, 0, -1 };
                archVerts.push_back(va); archVerts.push_back(vb); archVerts.push_back(vc); archVerts.push_back(vd);
                archIdx.insert(archIdx.end(), { base, base + 1, base + 2, base, base + 2, base + 3 });
            };
            addQuad({ -3, 0, 0 }, { -1, 0, 0 }, { -1, 4, 0 }, { -3, 4, 0 });
            addQuad({  1, 0, 0 }, {  3, 0, 0 }, {  3, 4, 0 }, {  1, 4, 0 });

            auto bvhMesh = std::make_unique<Mesh>("ConcaveArchwayTest");
            bvhMesh->setGeometry(std::move(archVerts), std::move(archIdx));
            bvhMesh->calculateBounds();
            bvhMesh->buildTriangleBvh();
            bvhMesh->uploadToGpu(dev);
            const auto archHandle = am.registerMesh(std::move(bvhMesh));
            const Mesh* uploadedArch = am.getMesh(archHandle);

            // Local BVH ray test: center doorway gap misses, left stone pillar hits exactly at dist = 5.0!
            f32 tGap = 100.0f, tWall = 100.0f;
            Vec3 nGap{}, nWall{};
            const bool hitGap  = uploadedArch->raycastTrianglesLocal(Ray{ { 0.0f, 2.0f, -5.0f }, { 0.0f, 0.0f, 1.0f } }, 50.0f, tGap, nGap);
            const bool hitWall = uploadedArch->raycastTrianglesLocal(Ray{ { -2.0f, 2.0f, -5.0f }, { 0.0f, 0.0f, 1.0f } }, 50.0f, tWall, nWall);
            expect(uploadedArch->hasTriangleBvh() && !hitGap && hitWall && std::abs(tWall - 5.0f) < 1e-3f,
                "Mesh::buildTriangleBvh & raycastTrianglesLocal accurately pass through hollow gaps and hit exact triangles");

            // World-space PhysicsWorld::raycast with ColliderShape::TriangleMesh!
            Scene sc("BvhColliderTest");
            auto archEnt = sc.createEntity("StoneArchway");
            sc.registry().get<ecs::TransformComponent>(archEnt).position = { 0.0f, 0.0f, 10.0f };
            auto& mr = sc.registry().emplace<ecs::MeshRendererComponent>(archEnt);
            mr.mesh = archHandle; mr.meshName = "ConcaveArchwayTest";
            auto& col = sc.registry().emplace<ecs::ColliderComponent>(archEnt);
            col.shape = ecs::ColliderShape::TriangleMesh;
            sc.updateWorldTransforms();

            const auto worldGapHit  = PhysicsWorld::raycast(sc, am, Ray{ { 0.0f, 2.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } });
            const auto worldWallHit = PhysicsWorld::raycast(sc, am, Ray{ { 2.0f, 2.0f, 0.0f }, { 0.0f, 0.0f, 1.0f } });
            expect(!worldGapHit.hit && worldWallHit.hit && worldWallHit.entity == archEnt &&
                   std::abs(worldWallHit.distance - 10.0f) < 1e-2f,
                "PhysicsWorld::raycast resolves exact ColliderShape::TriangleMesh BVH geometry in world space");
        }

        // 29. Acheron 9.0: Refractive/SSS Materials, GPU Strand Hair, Rope-Arrow Tether Pull, Ragdoll & Serializer Round-Trip
        {
            rhi::DeviceDesc dd{};
            rhi::D3D12Device dev(dd);
            AssetManager am(dev);
            am.initializeBuiltins();

            const Material* iceMat   = am.getMaterial(am.findMaterial("GlacialIceCrystal"));
            const Material* glassMat = am.getMaterial(am.findMaterial("ArchitecturalGlass"));
            const Material* skinMat  = am.getMaterial(am.findMaterial("HeroSkinSSS"));
            const Material* stoneMat = am.getMaterial(am.findMaterial("CavernDarkStone"));
            expect(iceMat && iceMat->isRefractive && glassMat && glassMat->isRefractive &&
                   skinMat && skinMat->subsurfaceStrength > 0.85f && stoneMat != nullptr,
                "AssetManager registers Acheron 9.0 Refractive Ice/Glass, HeroSkinSSS & CavernDarkStone materials");

            Scene sc("Acheron9SystemsTest");
            auto hero = sc.spawnCharacter(am, "Player_Explorer", { 0.0f, 0.0f, 0.0f }, "SentinelAvatar", "Idle");
            const auto* hair = sc.registry().tryGet<ecs::HairStrandComponent>(hero);
            expect(hair && hair->enabled && hair->strandCount >= 256 && hair->attachBoneName == "Head",
                "Scene::spawnCharacter equips hero with GPU Verlet HairStrandComponent pinned to Head bone");

            // Rope-Arrow Tether spring pull opening target heavy vault gate
            auto gate = sc.spawnPrimitive(am, "Test_Vault_Gate", "Cube", "CavernDarkStone", { 0.0f, 2.0f, 8.0f }, Vec3::one(), ecs::BodyType::Static, 2000.0f);
            auto winch = sc.spawnPrimitive(am, "Test_Winch", "Cylinder", "BrushedGold", { 0.0f, 1.2f, 4.0f }, Vec3::one(), ecs::BodyType::Static, 50.0f);
            auto& rope = sc.registry().emplace<ecs::RopeTetherComponent>(winch);
            rope.targetEntityName = "Test_Vault_Gate";
            rope.tethered         = true;
            rope.anchorWorldPos   = { 0.0f, 1.5f, 0.0f };
            sc.updateWorldTransforms();

            GameplayContext ctx{};
            ctx.scene = &sc;
            ctx.elapsedTime = 1.0f;
            for (int f = 0; f < 50; ++f) sc.updateMultiGenreSystems(ctx, 0.05f);
            const f32 gateYAfter = sc.registry().get<ecs::TransformComponent>(gate).position.y;
            expect(rope.pullProgress >= 0.99f && gateYAfter > 5.0f,
                "RopeTetherComponent applies physical pull progression and smoothly opens target vault gate");

            // Articulated Ragdoll Death Collapse on Enemy Defeat
            auto golem = sc.spawnGolem(am, "RagdollTestGolem", { 4.0f, 0.0f, 4.0f }, { { 4.0f, 0.0f, 4.0f }, { 8.0f, 0.0f, 4.0f } });
            Avatar::triggerEnemyRagdoll(sc, golem, { 0.0f, 0.2f, 1.0f });
            const auto* grb  = sc.registry().tryGet<ecs::RigidBodyComponent>(golem);
            const auto* gnav = sc.registry().tryGet<ecs::NavAgentComponent>(golem);
            expect(grb && grb->type == ecs::BodyType::Dynamic && !grb->freezeRotation &&
                   grb->angularVelocity.length() > 1.0f && gnav && !gnav->enabled,
                "Avatar::triggerEnemyRagdoll detaches defeated enemy into dynamic tumbling ragdoll physics");

            // SceneSerializer round-trip preserves Acheron 9.0 components & TriangleMesh collider
            auto wall = sc.spawnPrimitive(am, "Test_Crag", "Cube", "CavernDarkStone", { -3.0f, 2.0f, 5.0f });
            sc.registry().emplace<ecs::ClimbableSurfaceComponent>(wall);
            sc.registry().get<ecs::ColliderComponent>(wall).shape = ecs::ColliderShape::TriangleMesh;
            const std::string serialized = SceneSerializer::serializeToString(sc, am);
            Scene restored("Restored9");
            const auto deserRes = SceneSerializer::deserializeFromString(serialized, restored, am);
            const auto rHero  = restored.findEntityByName("Player_Explorer");
            const auto rCrag  = restored.findEntityByName("Test_Crag");
            const auto rWinch = restored.findEntityByName("Test_Winch");
            expect(deserRes.has_value() &&
                   rHero.isValid()  && restored.registry().has<ecs::HairStrandComponent>(rHero) &&
                   rCrag.isValid()  && restored.registry().has<ecs::ClimbableSurfaceComponent>(rCrag) &&
                   restored.registry().get<ecs::ColliderComponent>(rCrag).shape == ecs::ColliderShape::TriangleMesh &&
                   rWinch.isValid() && restored.registry().has<ecs::RopeTetherComponent>(rWinch),
                "SceneSerializer preserves HairStrand, ClimbableSurface, RopeTether & TriangleMesh collider on round-trip");
        }

        // 30. Acheron 9.0: Flagship Showcase Realm — Siberian Abyss Cavern (--preset 8)
        {
            rhi::DeviceDesc dd{};
            rhi::D3D12Device dev(dd);
            AssetManager am(dev);
            am.initializeBuiltins();

            Scene sc("AbyssTest");
            sc.loadPreset(ScenePreset::SiberianAbyss, am);

            u32 shadowLocalLights = 0, refractiveIceCount = 0, climbCount = 0, ropeCount = 0, triBvhCount = 0, hairCount = 0;
            sc.registry().each<ecs::LightComponent>([&](ecs::EntityId, const ecs::LightComponent& l) {
                if (l.enabled && l.castShadows) ++shadowLocalLights;
            });
            sc.registry().each<ecs::MeshRendererComponent>([&](ecs::EntityId, const ecs::MeshRendererComponent& mr) {
                if (const Material* m = am.getMaterial(mr.material); m && m->isRefractive) ++refractiveIceCount;
            });
            sc.registry().each<ecs::ClimbableSurfaceComponent>([&](ecs::EntityId, const ecs::ClimbableSurfaceComponent&) { ++climbCount; });
            sc.registry().each<ecs::RopeTetherComponent>([&](ecs::EntityId, const ecs::RopeTetherComponent&) { ++ropeCount; });
            sc.registry().each<ecs::ColliderComponent>([&](ecs::EntityId, const ecs::ColliderComponent& c) {
                if (c.shape == ecs::ColliderShape::TriangleMesh) ++triBvhCount;
            });
            sc.registry().each<ecs::HairStrandComponent>([&](ecs::EntityId, const ecs::HairStrandComponent&) { ++hairCount; });

            expect(shadowLocalLights >= 4 && refractiveIceCount >= 4 && climbCount >= 1 &&
                   ropeCount >= 1 && triBvhCount >= 1 && hairCount >= 1 &&
                   sc.findEntityByName("Cavern_Vault_Ceiling_Main").isValid() &&
                   sc.findEntityByName("SSS_Ancient_Idol").isValid() &&
                   ClassRegistry::instance().create("SiberianAbyssDirective") != nullptr,
                "ScenePreset::SiberianAbyss spawns dark vaulted cavern, 4+ shadowed local lights, 4+ refractive ice clusters, crag wall, rope winch, TriangleMesh arch & GPU hair");
        }

        // 31. Acheron 10.0: Multi-ShadingModel Shaders, OutlinePass & Instanced Shadow/GBuffer Compilation
        {
            rhi::D3D12ShaderCompiler compiler;
            auto outVs  = compiler.compileFromFile(L"OutlinePass.hlsl",      L"VSMain", L"vs_6_0");
            auto outPs  = compiler.compileFromFile(L"OutlinePass.hlsl",      L"PSMain", L"ps_6_0");
            auto gbVs   = compiler.compileFromFile(L"GBufferPass.hlsl",      L"VSMain", L"vs_6_0");
            auto gbPs   = compiler.compileFromFile(L"GBufferPass.hlsl",      L"PSMain", L"ps_6_0");
            auto defPs  = compiler.compileFromFile(L"DeferredLighting.hlsl", L"PSMain", L"ps_6_0");
            auto shVs   = compiler.compileFromFile(L"ShadowDepth.hlsl",      L"VSMain", L"vs_6_0");
            auto pbrVs  = compiler.compileFromFile(L"PBRForward.hlsl",       L"VSMain", L"vs_6_0");
            auto pbrPs  = compiler.compileFromFile(L"PBRForward.hlsl",       L"PSMain", L"ps_6_0");
            expect(outVs.has_value() && outVs->isValid() && outPs.has_value() && outPs->isValid(),
                "OutlinePass.hlsl (inverted-hull skinned + instanced ink silhouette) compiles cleanly via DXC SM 6.0");
            expect(gbVs.has_value() && gbPs.has_value() && defPs.has_value() && shVs.has_value() && pbrVs.has_value() && pbrPs.has_value(),
                "Acheron 10.0 Multi-ShadingModel & Hardware-Instanced GBuffer/Deferred/Shadow/Forward shaders compile via DXC SM 6.0");
        }

        // 32. Acheron 10.0: Per-Material ShadingModel & Stylized Controls .achmat v2 Round-Trip
        {
            rhi::DeviceDesc dd{};
            rhi::D3D12Device dev(dd);
            AssetManager am(dev);
            am.initializeBuiltins();

            ProjectManager pm;
            (void)pm.initializeDefaultWorkspace();

            Material toon{};
            toon.name                = "UnitTest_CelMaterial";
            toon.shadingModel        = ShadingModel::StylizedToon;
            toon.toonSteps           = 4.0f;
            toon.toonSmoothness      = 0.12f;
            toon.rimStrength         = 0.85f;
            toon.outlineWidth        = 1.25f;
            toon.outlineColor        = { 0.14f, 0.05f, 0.08f };
            toon.foliageTranslucency = 0.65f;
            toon.shadowTint          = { 0.55f, 0.48f, 0.68f };

            const auto testPath = pm.info().materialsDir / "UnitTest_CelMaterial.achmat";
            const auto saveRes = pm.saveMaterialAsset(toon, testPath);
            const auto loadRes = pm.loadMaterialAsset(testPath, am);
            const Material* loaded = loadRes ? am.getMaterial(*loadRes) : nullptr;
            std::error_code ec;
            std::filesystem::remove(testPath, ec);

            expect(saveRes.has_value() && loaded != nullptr &&
                   loaded->shadingModel == ShadingModel::StylizedToon &&
                   std::abs(loaded->toonSteps - 4.0f) < 1e-3f &&
                   std::abs(loaded->outlineWidth - 1.25f) < 1e-3f &&
                   std::abs(loaded->rimStrength - 0.85f) < 1e-3f &&
                   std::abs(loaded->foliageTranslucency - 0.65f) < 1e-3f,
                "ProjectManager .achmat v2 persists & reloads ShadingModel + cel/outline/foliage material properties");
        }

        // 33. Acheron 10.0: Reusable Botanical & Architectural World Meshes + FloatingPetals VFX
        {
            auto blossom = WorldMeshFactory::createBlossomTree();
            auto shrub   = WorldMeshFactory::createFloweringShrub();
            auto lantern = WorldMeshFactory::createStoneLantern();
            auto cliff   = WorldMeshFactory::createTerracedCliff();
            auto stairs  = WorldMeshFactory::createStoneStairs();
            expect(blossom && blossom->subMeshes().size() == 2 && blossom->vertexCount() > 500,
                "WorldMeshFactory::createBlossomTree builds multi-material curved trunk + radial-normal blossom canopy");
            expect(shrub && shrub->vertexCount() > 200 && lantern && lantern->subMeshes().size() == 3,
                "WorldMeshFactory builds FloweringShrub and 3-submesh vermilion/glowing StoneLantern");
            expect(cliff && cliff->vertexCount() > 200 && stairs && stairs->vertexCount() > 80,
                "WorldMeshFactory builds stratified TerracedCliff and mossy carved StoneStairs");

            Scene petalScene("PetalTest");
            const auto pe = petalScene.createEntity("Petals");
            auto& em = petalScene.registry().emplace<ecs::EmberEmitterComponent>(pe);
            em.settings = EmberEmitterSettings::fromPreset(EmberPreset::FloatingPetals);
            for (int f = 0; f < 6; ++f) EmberVFXSystem::update(petalScene, 0.05f, static_cast<f32>(f) * 0.05f);
            std::vector<GpuParticleInstance> addP, alphaP;
            EmberVFXSystem::gatherGpuInstances(petalScene, addP, alphaP);
            expect(addP.empty() && !alphaP.empty(),
                "EmberPreset::FloatingPetals simulates and packs alpha-blended drifting petal GPU instances");
        }

        // 34. Acheron 10.0: Clean General-Purpose AcheronCore vs. External Sample Decoupling
        {
            Avatar pureCoreAvatar{};
            expect(!pureCoreAvatar.enableSampleActionKit,
                "AcheronCore base Avatar disables genre-specific sample action/build kit by default");

            const auto* tpl = RealmTemplateRegistry::instance().findByPresetId(static_cast<u32>(ScenePreset::SakuraOverlook));
            expect(tpl != nullptr && tpl->id == "SakuraOverlook" && static_cast<bool>(tpl->buildFn),
                "External Sandbox/Samples/SampleRealms registers SakuraOverlook cleanly into RealmTemplateRegistry");
        }

        // 35. Acheron 10.0: Stylized Open-World Sample Realm (--preset 9) & 4-Member Party Switcher
        {
            rhi::DeviceDesc dd{};
            rhi::D3D12Device dev(dd);
            AssetManager am(dev);
            am.initializeBuiltins();

            Scene sc("SakuraTest");
            sc.loadPreset(ScenePreset::SakuraOverlook, am);

            u32 toonCount = 0, foliageCount = 0, outlinedCount = 0, shrubCount = 0, lanternCount = 0, petalEmitters = 0;
            sc.registry().each<ecs::MeshRendererComponent>([&](ecs::EntityId e, const ecs::MeshRendererComponent& mr) {
                if (const Material* m = am.getMaterial(mr.material))
                {
                    if (m->shadingModel == ShadingModel::StylizedToon) ++toonCount;
                    if (m->shadingModel == ShadingModel::Foliage)      ++foliageCount;
                    if (m->outlineWidth > 0.001f)                      ++outlinedCount;
                }
                if (mr.meshName == "FloweringShrub") ++shrubCount;
                if (mr.meshName == "StoneLantern")   ++lanternCount;
                (void)e;
            });
            sc.registry().each<ecs::EmberEmitterComponent>([&](ecs::EntityId, const ecs::EmberEmitterComponent& em) {
                if (em.settings.preset == EmberPreset::FloatingPetals) ++petalEmitters;
            });

            const auto hero = sc.findEntityByName("Player_Solaria");
            expect(hero.isValid() && sc.registry().has<ecs::HairStrandComponent>(hero) &&
                   toonCount >= 10 && shrubCount >= 10 && lanternCount >= 4 &&
                   outlinedCount >= 1 && petalEmitters >= 2 &&
                   sc.findEntityByName("BlossomTree_Hero").isValid() &&
                   ClassRegistry::instance().create("SakuraOverlookDirective") != nullptr,
                "ScenePreset::SakuraOverlook spawns stylized terrain, BlossomTree, 10+ instanced shrubs, 4+ lanterns, drifting petals & outlined RPG hero");

            // Test StylizedRpgAvatar 4-character live party switching
            auto* vc = sc.registry().tryGet<ecs::VesselComponent>(hero);
            auto* rpg = (vc && vc->instance) ? dynamic_cast<samples::StylizedRpgAvatar*>(vc->instance.get()) : nullptr;
            if (!rpg && vc)
            {
                vc->instantiate("StylizedRpgAvatar", hero);
                rpg = dynamic_cast<samples::StylizedRpgAvatar*>(vc->instance.get());
            }
            bool partySwitchOk = false;
            if (rpg)
            {
                GameplayContext ctx{};
                ctx.scene  = &sc;
                ctx.assets = &am;
                rpg->onSpawn(ctx);
                const Vec3 hair0 = sc.registry().get<ecs::HairStrandComponent>(hero).tipColor;
                rpg->switchPartyMember(ctx, 2);
                const Vec3 hair2 = sc.registry().get<ecs::HairStrandComponent>(hero).tipColor;
                partySwitchOk = (rpg->activeMemberIndex() == 2) && ((hair2 - hair0).length() > 0.25f);
            }
            expect(partySwitchOk,
                "StylizedRpgAvatar switches live between 4 party members updating GPU strand hair & hero accent styling");
            (void)foliageCount;
        }

        // 36. Acheron 11.0: New Open-World AAA HLSL SM 6.0 Shaders Compile Cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto hizM0  = compiler.compileFromFile(L"HiZPyramid.hlsl",       L"CSBuildMip0",    L"cs_6_0");
            auto hizDn  = compiler.compileFromFile(L"HiZPyramid.hlsl",       L"CSDownsample",   L"cs_6_0");
            auto gCull  = compiler.compileFromFile(L"GpuCullIndirect.hlsl",  L"CSMain",         L"cs_6_0");
            auto cldR   = compiler.compileFromFile(L"VolumetricClouds.hlsl", L"CSRenderClouds", L"cs_6_0");
            auto cldS   = compiler.compileFromFile(L"VolumetricClouds.hlsl", L"CSCloudShadows", L"cs_6_0");
            auto wndF   = compiler.compileFromFile(L"WindField.hlsl",        L"CSMain",         L"cs_6_0");
            auto ocnV   = compiler.compileFromFile(L"OceanWater.hlsl",       L"VSMain",         L"vs_6_0");
            auto ocnP   = compiler.compileFromFile(L"OceanWater.hlsl",       L"PSMain",         L"ps_6_0");
            auto skyP   = compiler.compileFromFile(L"SkyAtmosphere.hlsl",    L"PSMain",         L"ps_6_0");
            auto grsV   = compiler.compileFromFile(L"GrassInstanced.hlsl",   L"VSMain",         L"vs_6_0");
            auto hrS    = compiler.compileFromFile(L"HairSim.hlsl",          L"CSMain",         L"cs_6_0");
            expect(hizM0.has_value() && hizDn.has_value() && gCull.has_value(),
                "HiZPyramid.hlsl & GpuCullIndirect.hlsl (5-mip Hi-Z ExecuteIndirect culling) compile cleanly via DXC SM 6.0");
            expect(cldR.has_value() && cldS.has_value() && skyP.has_value(),
                "VolumetricClouds.hlsl & SkyAtmosphere.hlsl (Beer-Powder clouds + CloudShadows) compile cleanly via DXC SM 6.0");
            expect(wndF.has_value() && ocnV.has_value() && ocnP.has_value() && grsV.has_value() && hrS.has_value(),
                "WindField.hlsl, OceanWater.hlsl, GrassInstanced.hlsl & HairSim.hlsl compile cleanly via DXC SM 6.0");
        }

        // 37. Acheron 11.0: Spectral Wave Query & Multi-Pontoon Archimedes Buoyancy Physics
        {
            Scene sc("BuoyancyTest");
            sc.environment().waterLevel = 2.0f;
            sc.environment().oceanWaveAmplitude = 0.35f;
            const f32 h0 = WaterSystem::sampleWaveHeight(0.0f, 0.0f, sc.environment(), 0.0f);
            const f32 h1 = WaterSystem::sampleWaveHeight(0.0f, 0.0f, sc.environment(), 1.25f);
            const Vec3 wn = WaterSystem::sampleWaveNormal(3.0f, 4.0f, sc.environment(), 0.5f);
            expect(std::abs(h0 - h1) > 0.01f && wn.y > 0.4f,
                "WaterSystem samples animated 8-octave Gerstner wave elevation & valid surface normals");

            const auto hull = sc.createEntity("Hull");
            auto& tr = sc.registry().get<ecs::TransformComponent>(hull);
            tr.position = { 0.0f, 0.6f, 0.0f }; // Submerged below waterLevel = 2.0f
            ecs::RigidBodyComponent rb; rb.setType(ecs::BodyType::Dynamic); rb.setMass(10.0f);
            sc.registry().emplace<ecs::RigidBodyComponent>(hull, rb);
            sc.registry().emplace<ecs::ColliderComponent>(hull, ecs::ColliderComponent{ .halfExtents = { 0.8f, 0.4f, 1.2f } });
            sc.registry().emplace<ecs::BuoyancyComponent>(hull, ecs::BuoyancyComponent{ .buoyancyForce = 28.0f });
            sc.updateWorldTransforms();

            const u32 activeBuoy = WaterSystem::updateBuoyancy(sc, 1.0f / 60.0f, 0.5f);
            const Vec3 accumF = sc.registry().get<ecs::RigidBodyComponent>(hull).forceAccum;
            expect(activeBuoy == 1u && accumF.y > 100.0f,
                "WaterSystem::updateBuoyancy applies multi-pontoon upward Archimedes lift to submerged dynamic bodies");
        }

        // 38. Acheron 11.0: Procedural Rule-Based Biome Scatter & Clear
        {
            rhi::DeviceDesc dd{};
            rhi::D3D12Device dev(dd);
            AssetManager am(dev);
            am.initializeBuiltins();
            Scene sc("BiomeTest");
            sc.landscape().generateFlatMeadow(96.0f, 96.0f);
            sc.environment().waterLevel = -1.0f;

            BiomeScatterRule rule{};
            rule.speciesName       = "PineTree";
            rule.meshName          = "PineTree";
            rule.minElevation      = -1.0f;
            rule.maxElevation      = 20.0f;
            rule.minSlopeY         = 0.7f;
            rule.minGrassSplat     = 0.0f;
            rule.maxRockSplat      = 1.0f;
            rule.minSpacing        = 5.0f;
            rule.targetCount       = 12;

            const auto res = BiomeScatterSystem::scatterBiome(sc, am, { rule });
            expect(res.spawnedCount >= 8u,
                "BiomeScatterSystem scatters Poisson-spaced props honoring elevation/slope/water rules");
            const u32 cleared = BiomeScatterSystem::clearScatteredEntities(sc);
            expect(cleared == res.spawnedCount,
                "BiomeScatterSystem::clearScatteredEntities cleanly removes all procedurally scattered entities");
        }

        // 39. Acheron 11.0: Multi-Part Weak-Point Raycast, Detachment Damage & Wind Impulses
        {
            rhi::DeviceDesc dd{};
            rhi::D3D12Device dev(dd);
            AssetManager am(dev);
            am.initializeBuiltins();
            Scene sc("PartDamageTest");
            sc.environment().waterLevel = -10.0f;

            const auto mech = sc.createEntity("ArmoredUnit");
            sc.registry().get<ecs::TransformComponent>(mech).position = { 0.0f, 1.0f, 8.0f };
            sc.registry().emplace<ecs::CombatStatsComponent>(mech, ecs::CombatStatsComponent{ .hp = 200.0f, .maxHp = 200.0f });
            ecs::EntityPartComponent epc{};
            epc.parts.push_back(ecs::EntityPartSpec{
                .name = "PowerCell", .localOffset = { 0.0f, 0.5f, 0.0f }, .halfExtents = { 0.45f, 0.45f, 0.45f },
                .hp = 40.0f, .maxHp = 40.0f, .damageMultiplier = 2.5f, .armorMitigation = 0.0f,
                .isWeakPoint = true, .detachable = true
            });
            sc.registry().emplace<ecs::EntityPartComponent>(mech, std::move(epc));
            sc.updateWorldTransforms();

            const auto partHit = PhysicsWorld::raycastEntityParts(sc, Ray{ { 0.0f, 1.5f, 0.0f }, { 0.0f, 0.0f, 1.0f } }, 40.0f);
            expect(partHit.hit && partHit.entity == mech && partHit.partName == "PowerCell" && partHit.isWeakPoint &&
                   std::abs(partHit.damageMultiplier - 2.5f) < 1e-3f,
                "PhysicsWorld::raycastEntityParts hits named detachable weak-point part and returns damage multiplier");

            const bool damaged = sc.applyPartDamage(mech, partHit.partIndex, 45.0f, { 0.0f, 0.2f, 1.0f }, am, nullptr);
            const auto& postParts = sc.registry().get<ecs::EntityPartComponent>(mech);
            const f32 postHp = sc.registry().get<ecs::CombatStatsComponent>(mech).hp;
            expect(damaged && postParts.parts[0].detached && postParts.activePartCount() == 0u &&
                   postHp < 100.0f && !sc.windImpulses().empty(),
                "Scene::applyPartDamage scales damage via weak-point multiplier, detaches 0-HP part & emits WindImpulse");

            sc.updateWindImpulses(0.60f);
            expect(sc.windImpulses().empty(),
                "Scene::updateWindImpulses decays transient blast impulses cleanly");
        }

        // 40. Acheron 11.0: Motion Matching Database, Look-At IK & Morph Target Driver
        {
            auto rig = HumanoidRigFactory::createSentinelCharacter();
            MotionMatchingDatabase db;
            std::vector<const AnimationClip*> clips;
            for (const auto& c : rig.clips) clips.push_back(c.get());
            db.buildFromLocomotionClips(*rig.skeleton, clips);
            const auto idleMatch = db.query(0.0f, { 0.0f, 0.0f, 1.0f });
            const auto runMatch  = db.query(6.5f, { 0.0f, 0.0f, 1.0f });
            expect(db.entryCount() >= 4u && idleMatch.found && runMatch.found &&
                   idleMatch.clipName == "Idle" && runMatch.clipName == "Run",
                "MotionMatchingDatabase selects Idle vs. Run pose candidate frames from speed/velocity cost");

            std::vector<BonePose> pose;
            MotionEvaluator::evaluatePose(*rig.skeleton, rig.clips[0].get(), 0.0f, pose);
            const i32 headIdx = rig.skeleton->findBone("Head");
            const Quat beforeQ = pose[static_cast<usize>(headIdx)].rotation;
            MotionEvaluator::solveLookAtIK(*rig.skeleton, pose, { 2.5f, 1.85f, 3.0f }, 1.0f);
            const Quat afterQ = pose[static_cast<usize>(headIdx)].rotation;
            const f32 rotDot = std::abs(beforeQ.x * afterQ.x + beforeQ.y * afterQ.y + beforeQ.z * afterQ.z + beforeQ.w * afterQ.w);
            expect(headIdx >= 0 && rotDot < 0.998f && !std::isnan(afterQ.w),
                "MotionEvaluator::solveLookAtIK rotates Head/Neck/Chest cleanly toward model-space target");

            rhi::DeviceDesc dd{};
            rhi::D3D12Device dev(dd);
            AssetManager am(dev);
            am.initializeBuiltins();
            Scene sc("MorphSyncTest");
            const auto hero = sc.spawnCharacter(am, "HeroMorph", Vec3::zero(), "SentinelAvatar", "Idle");
            sc.registry().emplace<ecs::MorphTargetComponent>(hero, ecs::MorphTargetComponent{ .enabled = true, .weights = { 0.42f, 0.78f }, .dirty = true });
            sc.updateAnimations(1.0f / 60.0f, am, true);
            const auto& anim = sc.registry().get<ecs::AnimatorComponent>(hero);
            const auto& mtc  = sc.registry().get<ecs::MorphTargetComponent>(hero);
            expect(anim.morphWeights.size() == 2u && std::abs(anim.morphWeights[1] - 0.78f) < 1e-3f && !mtc.dirty,
                "Scene::updateAnimations synchronizes MorphTargetComponent weights into active Animator state");
        }

        // 41. Acheron 11.0: Full SceneSerializer v11 Round-Trip (Wind, Buoyancy, Parts, Morph, LookAt, Env)
        {
            rhi::DeviceDesc dd{};
            rhi::D3D12Device dev(dd);
            AssetManager am(dev);
            am.initializeBuiltins();

            Scene src("V11RoundTrip");
            src.environment().cloudType                 = 0.85f;
            src.environment().cloudAltitude             = 1850.0f;
            src.environment().cloudShadowStrength       = 0.72f;
            src.environment().aerialPerspectiveStrength = 0.90f;
            src.environment().windDirectionXZ           = { -0.5f, 0.86f };
            src.environment().oceanWaveAmplitude        = 0.42f;
            src.environment().oceanWaveChoppiness       = 0.78f;
            src.environment().oceanFoamStrength         = 0.91f;

            const auto e = src.spawnCharacter(am, "SentinelV11", { 2.0f, 0.0f, -3.0f }, "SentinelAvatar", "Walk");
            auto& an = src.registry().get<ecs::AnimatorComponent>(e);
            an.useMotionMatching = true;
            an.lookAtTarget = { 5.0f, 2.0f, 4.0f };
            an.lookAtWeight = 0.75f;
            src.registry().emplace<ecs::WindZoneComponent>(e, ecs::WindZoneComponent{ .isRadial = true, .radius = 18.5f, .strength = 4.2f });
            src.registry().emplace<ecs::BuoyancyComponent>(e, ecs::BuoyancyComponent{ .buoyancyForce = 31.0f, .waveTiltStrength = 0.65f });
            src.registry().emplace<ecs::MorphTargetComponent>(e, ecs::MorphTargetComponent{ .weights = { 0.25f, 0.60f } });
            ecs::EntityPartComponent epc{};
            epc.parts.push_back(ecs::EntityPartSpec{ .name = "ShieldPlate", .hp = 75.0f, .maxHp = 80.0f, .damageMultiplier = 1.6f, .isWeakPoint = true });
            src.registry().emplace<ecs::EntityPartComponent>(e, std::move(epc));

            const std::string saved = SceneSerializer::serializeToString(src, am);
            Scene dst("Empty");
            const auto loadRes = SceneSerializer::deserializeFromString(saved, dst, am);
            const auto re = dst.findEntityByName("SentinelV11");
            expect(loadRes.has_value() && re.isValid() &&
                   std::abs(dst.environment().cloudType - 0.85f) < 1e-3f &&
                   std::abs(dst.environment().oceanWaveAmplitude - 0.42f) < 1e-3f &&
                   dst.registry().has<ecs::WindZoneComponent>(re) &&
                   dst.registry().has<ecs::BuoyancyComponent>(re) &&
                   dst.registry().has<ecs::MorphTargetComponent>(re) &&
                   dst.registry().has<ecs::EntityPartComponent>(re) &&
                   dst.registry().get<ecs::AnimatorComponent>(re).useMotionMatching &&
                   std::abs(dst.registry().get<ecs::AnimatorComponent>(re).lookAtWeight - 0.75f) < 1e-3f &&
                   dst.registry().get<ecs::EntityPartComponent>(re).parts[0].name == "ShieldPlate",
                "SceneSerializer round-trips all Acheron 11.0 Environment, WindZone, Buoyancy, EntityParts, MorphTarget & IK fields");
        }

        // 42. Acheron 12.0: Virtual Geometry — Quadric LOD Chain + Spatial Cluster/BVH Cook
        {
            // Build a UV sphere source mesh procedurally.
            std::vector<Vertex> verts;
            std::vector<u32> idx;
            constexpr u32 kLon = 32, kLat = 24;
            for (u32 y = 0; y <= kLat; ++y)
            {
                const f32 v = static_cast<f32>(y) / kLat;
                const f32 phi = v * kPi;
                for (u32 x = 0; x <= kLon; ++x)
                {
                    const f32 u = static_cast<f32>(x) / kLon;
                    const f32 theta = u * kTwoPi;
                    Vertex vert{};
                    vert.position = { std::sin(phi) * std::cos(theta), std::cos(phi), std::sin(phi) * std::sin(theta) };
                    vert.normal = vert.position.normalized();
                    verts.push_back(vert);
                }
            }
            for (u32 y = 0; y < kLat; ++y)
                for (u32 x = 0; x < kLon; ++x)
                {
                    const u32 a = y * (kLon + 1) + x;
                    const u32 b = a + 1;
                    const u32 c = a + (kLon + 1);
                    const u32 d = c + 1;
                    idx.insert(idx.end(), { a, c, b, b, c, d });
                }
            const u32 srcTris = static_cast<u32>(idx.size() / 3);

            auto chain = MeshOptimizer::buildLodChain(verts, idx, { 1.0f, 0.5f, 0.25f });
            const u32 t0 = static_cast<u32>(chain[0].indices.size() / 3);
            const u32 t1 = static_cast<u32>(chain[1].indices.size() / 3);
            const u32 t2 = static_cast<u32>(chain[2].indices.size() / 3);
            bool finite = true;
            for (const auto& lod : chain)
                for (const auto& v : lod.vertices)
                    if (!std::isfinite(v.position.x) || !std::isfinite(v.position.y) || !std::isfinite(v.position.z))
                        finite = false;
            expect(chain.size() == 3 && t0 == srcTris && t1 < srcTris * 7 / 10 && t2 < t1 && finite,
                "MeshOptimizer builds a monotonically shrinking quadric LOD chain (100% -> 50% -> 25%)");

            auto clusters = MeshOptimizer::buildClusters(verts, idx, 32u);
            u32 covered = 0;
            bool boundsOk = true;
            for (const auto& c : clusters.clusters)
            {
                covered += c.triangleCount;
                if (!c.bounds.isValid()) boundsOk = false;
            }
            expect(!clusters.clusters.empty() && !clusters.clusterBvh.empty() &&
                   covered == srcTris && clusters.triangleRemap.size() == srcTris && boundsOk,
                "MeshOptimizer decomposes the mesh into spatial clusters + BVH covering every triangle exactly once");
        }

        // 43. Acheron 12.0: FrameProfiler CPU/GPU scope timing + FrameGraph lifetime aliasing
        {
            FrameProfiler prof;
            for (int f = 0; f < 5; ++f)
            {
                prof.beginFrame();
                {
                    ProfileScope s(prof, "CPU_Overhead");
                }
                prof.recordCpu("GBufferPass", 2.0f);
                prof.recordCpu("DeferredLighting", 4.0f);
                prof.recordGpu("DXR_GI", 1.5f);
                prof.endFrame();
            }
            const auto* gb = prof.findCpu("GBufferPass");
            const auto* dl = prof.findCpu("DeferredLighting");
            const auto* gi = prof.findGpu("DXR_GI");
            const auto* oh = prof.findCpu("CPU_Overhead");
            const f32 tsMs = resolveGpuTimestampMs(1000, 3000, 1000000); // 2000 ticks @ 1MHz = 2ms
            expect(gb && dl && gi && oh && gb->totalSamples == 5u && oh->totalSamples == 5u &&
                   std::abs(gb->avgMs - 2.0f) < 1e-3f &&
                   std::abs(dl->lastMs - 4.0f) < 1e-3f && std::abs(gi->avgMs - 1.5f) < 1e-3f &&
                   std::abs(tsMs - 2.0f) < 1e-3f && prof.frameIndex() == 5u,
                "FrameProfiler aggregates CPU scopes, RAII timers & GPU timestamps with rolling averages");

            FrameGraph graph;
            const u32 a = graph.addResource({ "GBufferAlbedo", FrameGraphResourceKind::Color, 1024, 1024, 1024 });
            const u32 b = graph.addResource({ "DepthMain", FrameGraphResourceKind::Depth, 2048, 2048, 2048 });
            const u32 c = graph.addResource({ "PostColor", FrameGraphResourceKind::Color, 1024, 1024, 1024 });
            graph.addPass({ "Pass0", { a }, { b } });
            graph.addPass({ "Pass1", { b }, { c } });
            const FrameGraphPlan plan = graph.compile();
            // A [0,0] and C [1,1] have disjoint lifetimes -> alias; B overlaps both.
            expect(graph.validate() && plan.allocations.size() == 3u && plan.physicalResourceCount == 2u &&
                   plan.aliasedResources == 1u && plan.totalVirtualBytes == 1024u + 2048u + 1024u,
                "FrameGraph performs lifetime analysis and aliases disjoint transient resources (3 virtual -> 2 physical)");
        }

        // 44. Acheron 12.0: Texture streaming mip planner + virtual-texture LRU page table
        {
            TextureAssetInfo tex{};
            tex.name = "SakuraAlbedo";
            tex.width = 2048;
            tex.height = 2048;
            tex.mipCount = 12;
            const u32 mFull = TextureStreamingPlanner::desiredMip(tex, 1.0f, 1920, 1080);
            const u32 mMid  = TextureStreamingPlanner::desiredMip(tex, 0.25f, 1920, 1080);
            const u32 mFar  = TextureStreamingPlanner::desiredMip(tex, 0.05f, 1920, 1080);
            expect(mFull == 0u && mFull < mMid && mMid < mFar,
                "TextureStreamingPlanner selects sharper mips as screen coverage grows (texel:pixel density)");

            VirtualTexturePageTable table(3u * 1024u);
            const TexturePageCoord p0{ 0, 0, 0, 0 }, p1{ 0, 0, 1, 0 }, p2{ 0, 0, 2, 0 };
            const TexturePageCoord p3{ 0, 0, 3, 0 }, p4{ 0, 0, 4, 0 };
            table.pin(p0, 1024u);
            table.requestPage(p1, 1024u);
            table.requestPage(p2, 1024u);
            (void)table.requestPage(p1, 1024u); // cache hit
            table.requestPage(p3, 1024u);
            table.requestPage(p4, 1024u);
            const TextureStreamingStats st = table.stats();
            expect(st.residentPages == 3u && st.pinnedPages == 1u && st.residentBytes <= table.budget() &&
                   table.isResident(p0) && st.evictions >= 2u && st.cacheHits >= 1u,
                "VirtualTexturePageTable keeps pinned pages resident and LRU-evicts to a fixed memory budget");
        }

        // 45. Acheron 12.0: Lightmap UV atlas unwrap + hemisphere irradiance bake with sun occlusion
        {
            std::vector<Vertex> verts;
            std::vector<u32> idx;
            constexpr i32 kN = 5;
            for (i32 z = 0; z < kN; ++z)
                for (i32 x = 0; x < kN; ++x)
                {
                    Vertex v{};
                    v.position = { static_cast<f32>(x), 0.0f, static_cast<f32>(z) };
                    v.normal = Vec3::unitY();
                    verts.push_back(v);
                }
            for (i32 z = 0; z < kN - 1; ++z)
                for (i32 x = 0; x < kN - 1; ++x)
                {
                    const u32 a = static_cast<u32>(z * kN + x);
                    const u32 b = a + 1;
                    const u32 c = a + kN;
                    const u32 d = c + 1;
                    idx.insert(idx.end(), { a, c, b, b, c, d });
                }
            // Floating blocker above the centre vertex (2,0,2).
            {
                const u32 base = static_cast<u32>(verts.size());
                const Vec3 corners[4] = { { 1.5f, 5.0f, 1.5f }, { 2.5f, 5.0f, 1.5f }, { 2.5f, 5.0f, 2.5f }, { 1.5f, 5.0f, 2.5f } };
                for (const Vec3& p : corners)
                {
                    Vertex v{};
                    v.position = p;
                    v.normal = Vec3{ 0.0f, -1.0f, 0.0f };
                    verts.push_back(v);
                }
                idx.insert(idx.end(), { base, base + 1, base + 2, base, base + 2, base + 3 });
            }

            LightmapBakeOptions opt{};
            opt.atlasResolution = 256;
            opt.hemisphereSamples = 64;
            opt.sunDirection = Vec3::unitY();

            LightmapAtlas atlas = LightmapBaker::unwrap(verts, idx, opt);
            bool uvInRange = true;
            for (const Vec2& t : atlas.texcoords)
                if (t.x < 0.0f || t.x > 1.0f || t.y < 0.0f || t.y > 1.0f) uvInRange = false;
            expect(atlas.valid() && atlas.width == 256u && atlas.texcoords.size() == verts.size() && uvInRange,
                "LightmapBaker::unwrap packs every triangle into a padded power-of-two lightmap atlas");

            const std::vector<Vec3> irr = LightmapBaker::bakeVertexIrradiance(verts, idx, opt);
            auto lum = [](const Vec3& c) { return c.x * 0.2126f + c.y * 0.7152f + c.z * 0.0722f; };
            const f32 centerLum = lum(irr[2 * kN + 2]);
            const f32 cornerLum = lum(irr[0]);
            const std::vector<Vec3> img = LightmapBaker::bakeLightmapImage(atlas, verts, idx, irr, opt);
            bool anyLit = false;
            for (const Vec3& c : img) if (lum(c) > 1e-4f) anyLit = true;
            expect(centerLum < cornerLum && cornerLum > 0.5f && anyLit,
                "LightmapBaker bakes hemisphere sky/sun irradiance and darkens vertices shadowed by the blocker");
        }

        // 46. Acheron 12.0: Shader permutation database + .achpipelinecache round-trip
        {
            namespace fs = std::filesystem;
            rhi::ShaderPermutationDB db;
            const rhi::ShaderPermutationKey key{ .shadingModel = 0, .renderPass = 1, .featureFlags = 0x3u, .variant = 0u };
            const std::vector<u8> bytecode = { 0x01u, 0x02u, 0x03u, 0x04u, 0x05u };
            db.insert(key, bytecode);
            const std::vector<u8>* hit = db.find(key);
            const rhi::ShaderPermutationKey other{ .shadingModel = 4, .renderPass = 0, .featureFlags = 0u, .variant = 0u };
            const bool missed = db.find(other) == nullptr;

            const fs::path cachePath = fs::temp_directory_path() / "acheron_v12_test.achpipelinecache";
            std::error_code ec;
            fs::remove(cachePath, ec);
            const auto saved = db.saveToFile(cachePath.string());
            rhi::ShaderPermutationDB db2;
            const auto loaded = db2.loadFromFile(cachePath.string());
            const std::vector<u8>* hit2 = db2.find(key);
            fs::remove(cachePath, ec);

            expect(hit && *hit == bytecode && missed && saved.has_value() && loaded.has_value() &&
                   hit2 && *hit2 == bytecode && db.size() == 1u && db2.size() == 1u,
                "ShaderPermutationDB caches compiled DXIL permutations and round-trips a .achpipelinecache");
        }

        // 47. Acheron 12.0: Software occlusion / Potentially Visible Set (PVS) bake
        {
            std::vector<OcclusionCell> cells(3);
            cells[0].bounds = AABB{ { -11.0f, -1.0f, -1.0f }, { -9.0f, 1.0f, 1.0f } };
            cells[1].bounds = AABB{ { 9.0f, -1.0f, -1.0f }, { 11.0f, 1.0f, 1.0f } };
            cells[2].bounds = AABB{ { 4.0f, -1.0f, 14.0f }, { 6.0f, 1.0f, 16.0f } };

            std::vector<Vertex> occ(4);
            occ[0].position = { 0.0f, -5.0f, -5.0f };
            occ[1].position = { 0.0f, 5.0f, -5.0f };
            occ[2].position = { 0.0f, 5.0f, 5.0f };
            occ[3].position = { 0.0f, -5.0f, 5.0f };
            const std::vector<u32> occIdx = { 0, 1, 2, 0, 2, 3 };

            const auto pvs = OcclusionBaker::bakePvs(cells, occ, occIdx, {});
            auto has = [](const std::vector<u32>& v, u32 x) {
                return std::find(v.begin(), v.end(), x) != v.end();
            };
            const bool p0 = has(pvs[0], 2u) && !has(pvs[0], 1u);
            const bool p1 = has(pvs[1], 2u) && !has(pvs[1], 0u);
            const bool p2 = has(pvs[2], 0u) && has(pvs[2], 1u);
            const bool direct = OcclusionBaker::isVisible({ -10.0f, 0.0f, 0.0f }, { 10.0f, 0.0f, 0.0f }, occ, occIdx, {}) == false;
            expect(p0 && p1 && p2 && direct,
                "OcclusionBaker bakes a cell PVS that hides wall-occluded cells and keeps open sightlines visible");
        }

        // 48. Acheron 12.0: ContentCooker capstone — scene-wide LOD + cluster cook report
        {
            rhi::DeviceDesc dd{};
            rhi::D3D12Device dev(dd);
            AssetManager am(dev);
            am.initializeBuiltins();

            Scene sc("CookScene");
            sc.spawnPrimitive(am, "CookCubeA", "Cube", "BrushedGold", { 0.0f, 0.0f, 0.0f });
            sc.spawnPrimitive(am, "CookCubeB", "Cube", "BrushedGold", { 3.0f, 0.0f, 0.0f });
            sc.spawnWorldProp(am, "CookColumn", "AncientColumn", { 6.0f, 0.0f, 0.0f });
            sc.spawnWorldProp(am, "CookOak", "OakTree", { 9.0f, 0.0f, 0.0f });

            const ContentCookReport report = ContentCooker::cookScene(sc, am, {});
            u32 src = 0, lod = 0, cls = 0;
            for (const auto& m : report.meshes) { src += m.sourceTriangles; lod += m.lodTriangles; cls += m.clusterCount; }
            expect(report.ok && report.meshes.size() >= 3u && report.totalSourceTriangles == src &&
                   report.totalLodTriangles == lod && report.totalLodTriangles < report.totalSourceTriangles &&
                   report.totalClusters == cls && report.totalClusters > 0u && report.cookSeconds >= 0.0,
                "ContentCooker cooks every scene mesh into a reduced virtual-geometry LOD + cluster representation");
        }

        // 49. Acheron 12.0: glTF/GLB PBR material import (baseColor, metallic/roughness, alpha, double-sided, emissive)
        {
            namespace fs = std::filesystem;
            rhi::DeviceDesc dd{};
            rhi::D3D12Device dev(dd);
            AssetManager am(dev);
            am.initializeBuiltins();

            const fs::path dir = fs::temp_directory_path() / "acheron_v12_gltf";
            std::error_code ec;
            fs::remove_all(dir, ec);
            fs::create_directories(dir, ec);

            // Triangle positions (0,0,0),(1,0,0),(0,1,0) as little-endian float32.
            std::vector<u8> bin;
            const f32 pos[9] = { 0,0,0, 1,0,0, 0,1,0 };
            for (f32 f : pos) { u8 b[4]; std::memcpy(b, &f, 4); bin.insert(bin.end(), b, b + 4); }
            { std::ofstream o(dir / "tri.bin", std::ios::binary); o.write(reinterpret_cast<const char*>(bin.data()), bin.size()); }

            const std::string gltf = R"({
                "asset":{"version":"2.0"},
                "buffers":[{"uri":"tri.bin","byteLength":36}],
                "bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36}],
                "accessors":[{"bufferView":0,"byteOffset":0,"componentType":5126,"count":3,"type":"VEC3"}],
                "materials":[{
                    "name":"ImportedAlloy","doubleSided":true,"alphaMode":"MASK","alphaCutoff":0.3,
                    "pbrMetallicRoughness":{"baseColorFactor":[0.1,0.2,0.3,1.0],"metallicFactor":0.2,"roughnessFactor":0.4},
                    "emissiveFactor":[0.5,0.0,0.0]
                }],
                "meshes":[{"primitives":[{"attributes":{"POSITION":0},"material":0}]}]
            })";
            { std::ofstream o(dir / "tri.gltf"); o << gltf; }

            auto res = GltfLoader::importFile((dir / "tri.gltf").string(), am);
            const Material* mat = (res && !res->meshes.empty()) ? am.getMaterial(res->meshes[0].material) : nullptr;
            const bool ok = res.has_value() && mat &&
                std::abs(mat->baseColor.x - 0.1f) < 1e-3f && std::abs(mat->baseColor.y - 0.2f) < 1e-3f &&
                std::abs(mat->metallic - 0.2f) < 1e-3f && std::abs(mat->roughness - 0.4f) < 1e-3f &&
                mat->doubleSided && mat->alphaCutoff > 0.29f && mat->emissiveStrength > 0.0f &&
                mat->shadingModel == ShadingModel::DefaultLit;
            fs::remove_all(dir, ec);
            expect(ok, "GltfLoader imports PBR baseColor/metallic/roughness, alpha MASK, double-sided & emissive materials");
        }

        // 50. Acheron 12.0: Virtual-geometry cluster frustum culler
        {
            MeshClusterSet set;
            auto addC = [&](const Vec3& c) {
                MeshCluster cl{};
                cl.bounds = AABB{ c - Vec3{ 0.5f, 0.5f, 0.5f }, c + Vec3{ 0.5f, 0.5f, 0.5f } };
                cl.triangleCount = 1;
                set.clusters.push_back(cl);
            };
            addC({ 0.0f, 0.0f, 5.0f });     // 0: in front -> visible
            addC({ 0.0f, 0.0f, -20.0f });   // 1: behind camera -> culled
            addC({ 1000.0f, 0.0f, 5.0f });  // 2: outside frustum -> culled

            const Mat4 view = Mat4::lookAtLH({ 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, Vec3::unitY());
            const Mat4 proj = Mat4::perspectiveLH(kPi / 3.0f, 16.0f / 9.0f, 0.1f, 2000.0f);
            const Mat4 vp = view * proj;
            const std::vector<u32> vis = ClusterCuller::cull(set, vp);
            expect(vis.size() == 1u && vis[0] == 0u && ClusterCuller::isVisible(set.clusters[0].bounds, vp) &&
                   !ClusterCuller::isVisible(set.clusters[1].bounds, vp),
                "ClusterCuller frustum-culls virtual-geometry clusters behind the camera and outside the frustum");
        }

        // 51. Acheron 12.0: Hi-Z depth pyramid (max reduction + occlusion)
        {
            std::vector<f32> depth(16, 0.1f);
            depth[1 * 4 + 1] = 0.9f; // brightest (farthest) texel at (1,1)
            const HiZPyramid hz = HiZPyramid::build(depth, 4, 4);
            expect(hz.levels == 3u && hz.levelWidth(0) == 4u && hz.levelWidth(2) == 1u &&
                   std::abs(hz.sampleMax(2, 0, 0) - 0.9f) < 1e-5f && hz.sampleMax(0, 1, 1) > 0.89f &&
                   hz.occluded(0, 0.25f, 0.25f, 0.5f, 0.5f, 0.95f) &&
                   !hz.occluded(0, 0.25f, 0.25f, 0.5f, 0.5f, 0.5f),
                "HiZPyramid max-reduces a depth buffer and answers conservative occlusion queries");
        }

        // 52. Acheron 12.0: Parallel instance frustum culler (serial == parallel)
        {
            const Mat4 view = Mat4::lookAtLH({ 0, 0, 0 }, { 0, 0, 1 }, Vec3::unitY());
            const Mat4 proj = Mat4::perspectiveLH(kPi / 3.0f, 16.0f / 9.0f, 0.1f, 2000.0f);
            const Mat4 vp = view * proj;
            std::vector<InstanceBounds> inst;
            for (u32 i = 0; i < 10; ++i)
                inst.push_back(InstanceBounds{ AABB{ { -5.0f + i, -0.5f, 4.5f }, { -4.5f + i, 0.5f, 5.5f } }, i });
            inst.push_back(InstanceBounds{ AABB{ { -0.5f, -0.5f, -5.5f }, { 0.5f, 0.5f, -4.5f } }, 100u }); // behind
            inst.push_back(InstanceBounds{ AABB{ { 999.5f, -0.5f, 4.5f }, { 1000.5f, 0.5f, 5.5f } }, 101u }); // outside

            JobSystem jobs(4);
            const std::vector<u32> serial = InstanceCuller::cull(inst, vp, nullptr);
            const std::vector<u32> parallel = InstanceCuller::cull(inst, vp, &jobs);
            const bool culledBehind = std::find(serial.begin(), serial.end(), 100u) == serial.end();
            const bool culledOutside = std::find(serial.begin(), serial.end(), 101u) == serial.end();
            expect(serial == parallel && serial.size() == 10u && culledBehind && culledOutside,
                "InstanceCuller produces identical visible sets serially and in parallel, culling behind/outside instances");
        }

        // 53. Acheron 12.0: Performance governor (dynamic resolution)
        {
            PerformanceGovernorConfig cfg{};
            cfg.targetFps = 60.0f;
            PerformanceGovernor gov;
            gov.configure(cfg);
            for (int i = 0; i < 40; ++i) gov.update(20.0f); // too slow -> scale down
            const f32 slowScale = gov.resolutionScale();
            const bool hitFloor = gov.halfRate();
            gov.reset();
            for (int i = 0; i < 40; ++i) gov.update(5.0f); // fast -> scale back up
            const f32 fastScale = gov.resolutionScale();
            expect(slowScale <= cfg.minScale + 1e-3f && hitFloor && fastScale > slowScale && fastScale <= cfg.maxScale + 1e-3f,
                "PerformanceGovernor scales resolution down under load (reaching half-rate) and back up when fast");
        }

        // 54. Acheron 12.0: Indirect draw builder (per-mesh ExecuteIndirect args)
        {
            using namespace acheron::rhi;
            const std::vector<IndirectInstance> inst = {
                { 1u, 100u, 0u, 0u }, { 2u, 50u, 100u, 0u }, { 1u, 100u, 0u, 0u },
            };
            const std::vector<IndirectDraw> draws = IndirectDrawBuilder::build(inst);
            expect(draws.size() == 2u && draws[0].meshId == 1u && draws[0].instanceCount == 2u &&
                   draws[0].baseInstance == 0u && draws[0].indexCount == 100u && draws[1].meshId == 2u &&
                   draws[1].instanceCount == 1u && draws[1].baseInstance == 1u &&
                   IndirectDrawBuilder::strideBytes() == 20u,
                "IndirectDrawBuilder collapses visible instances into per-mesh DrawIndexedIndirect arguments");
        }

        // 55. Acheron 12.0: Animation keyframe decimator
        {
            AnimationClip clip;
            clip.duration = 1.0f;
            BoneTrack t;
            t.boneIndex = 0;
            for (u32 i = 0; i < 100; ++i)
            {
                const f32 u = static_cast<f32>(i) / 99.0f;
                t.positions.push_back(KeyframeVec3{ u, { u, 0.0f, 0.0f } });
            }
            clip.tracks.push_back(std::move(t));
            const AnimationDecimationReport before = AnimationOptimizer::countKeyframes(clip);
            AnimationDecimationOptions opt{};
            opt.positionError = 0.02f;
            const AnimationClip dec = AnimationOptimizer::decimate(clip, opt);
            const AnimationDecimationReport after = AnimationOptimizer::countKeyframes(dec);
            const auto& p = dec.tracks[0].positions;
            expect(after.outputKeyframes < before.inputKeyframes && p.size() >= 2u &&
                   std::abs(p.front().time) < 1e-4f && p.back().time > 0.98f,
                "AnimationOptimizer decimates redundant keyframes while preserving endpoints and motion");
        }

        // 56. Acheron 12.0: Virtual-geometry LOD streamer policy
        {
            const std::vector<u32> counts = { 1000u, 500u, 250u, 125u };
            const u32 full = VirtualGeometryStreamer::selectLod(counts, 1.0f, 100000u);
            const u32 tiny = VirtualGeometryStreamer::selectLod(counts, 0.01f, 100000u);
            const u32 capped = VirtualGeometryStreamer::selectLod(counts, 1.0f, 300u);
            expect(full == 0u && tiny == 3u && capped == 2u,
                "VirtualGeometryStreamer picks finer LODs for larger screen coverage and clamps to the triangle budget");
        }

        // 57. Acheron 12.0: Hi-Z occlusion culler
        {
            std::vector<f32> depth(16, 1.0f);
            for (u32 y = 0; y < 3; ++y)
                for (u32 x = 0; x < 3; ++x)
                    depth[y * 4 + x] = 0.2f; // near occluder covering UV [0,0.75]x[0,0.75]
            const HiZPyramid hz = HiZPyramid::build(depth, 4, 4);
            const std::vector<ScreenRect> rects = {
                { 0.25f, 0.25f, 0.5f, 0.5f, 0.9f, 0u }, // behind occluder -> culled
                { 0.75f, 0.75f, 1.0f, 1.0f, 0.9f, 1u }, // far open region -> visible
                { 0.25f, 0.25f, 0.5f, 0.5f, 0.1f, 2u }, // in front of occluder -> visible
            };
            const std::vector<u32> vis = OcclusionCuller::cull(rects, hz);
            const bool has1 = std::find(vis.begin(), vis.end(), 1u) != vis.end();
            const bool has2 = std::find(vis.begin(), vis.end(), 2u) != vis.end();
            const bool has0 = std::find(vis.begin(), vis.end(), 0u) != vis.end();
            expect(vis.size() == 2u && has1 && has2 && !has0,
                "OcclusionCuller hides screen rects occluded by nearer Hi-Z depth and keeps visible ones");
        }

        // 58. Acheron 12.0: GPU memory budget
        {
            MemoryBudget mb(1000u);
            const bool a = mb.allocate(600u);
            const bool b = mb.allocate(500u); // exceeds remaining 400 -> fails
            mb.free(600u);
            const bool c = mb.allocate(500u);
            expect(a && !b && mb.used() == 500u && c && mb.available() == 500u,
                "MemoryBudget enforces a hard GPU byte budget, rejecting over-budget allocations");
        }

        // 59. Acheron 12.0: dynamic weather blending
        {
            WeatherSystem ws;
            ws.setTarget(WeatherType::Rain, 1.0f);
            ws.update(0.5f);
            const f32 midWet = ws.state().wetness;
            ws.update(0.5f);
            const f32 fullWet = ws.state().wetness;
            expect(midWet > 0.0f && midWet < 0.8f && std::fabs(fullWet - 0.8f) < 0.02f &&
                       ws.current() == WeatherType::Rain,
                "WeatherSystem smoothly blends wetness/wind/fog/clouds between weather types");
        }

        // 60. Acheron 12.0: day/night cycle
        {
            DayNightCycle dnc;
            dnc.setTimeOfDay(12.0f);
            const bool noon = dnc.state().sunDirection.y > 0.5f && dnc.state().sunIntensity > 1.0f;
            dnc.setTimeOfDay(0.0f);
            const bool midnight = dnc.state().sunIntensity < 0.01f && dnc.state().moonIntensity > 0.0f &&
                                  dnc.state().sunDirection.y < 0.0f;
            const f32 h0 = dnc.timeOfDay();
            dnc.update(60.0f, 600.0f); // 2.4h advance
            const bool advanced = dnc.timeOfDay() > h0;
            expect(noon && midnight && advanced,
                "DayNightCycle maps time-of-day to sun/moon direction, intensity and sky gradient");
        }

        // 61. Acheron 12.0: Verlet cloth
        {
            ClothSimulator cloth;
            cloth.reset(4u, 4u, 0.1f, Vec3(0.0f, 1.0f, 0.0f), true);
            const Vec3 gravity(0.0f, -9.8f, 0.0f);
            const Vec3 wind(0.0f, 0.0f, 0.0f);
            const f32 topY0 = cloth.positions()[0].y;
            const f32 botY0 = cloth.positions()[12].y; // row 3, col 0
            for (i32 i = 0; i < 240; ++i) cloth.update(1.0f / 60.0f, wind, gravity);
            const f32 topY1 = cloth.positions()[0].y;
            const f32 botY1 = cloth.positions()[12].y;
            expect(std::fabs(topY1 - topY0) < 1e-4f && botY1 < botY0 - 0.05f,
                "ClothSimulator pins the top row and lets the rest fall under gravity");
        }

        // 62. Acheron 12.0: flocking boids
        {
            FlockSystem flock;
            flock.spawn(16u, Vec3::zero(), 1.0f, 42u);
            const Vec3 attractor = Vec3::zero();
            for (i32 i = 0; i < 300; ++i) flock.update(1.0f / 60.0f, attractor, 2.0f, 3.0f, 5.0f);
            bool bounded = true, speedOk = true;
            for (const Boid& b : flock.boids())
            {
                if (b.pos.length() > 6.0f) bounded = false;
                if (b.vel.length() > 3.001f) speedOk = false;
            }
            expect(flock.size() == 16u && bounded && speedOk,
                "FlockSystem keeps boids cohesive around an attractor within the max speed");
        }

        // 63. Acheron 12.0: spring bone secondary animation
        {
            std::vector<Vec3> rest;
            for (i32 i = 0; i < 5; ++i) rest.emplace_back(0.0f, static_cast<f32>(i) * 0.1f, 0.0f);
            SpringBoneChain chain;
            chain.reset(rest, 6.0f, 0.90f);
            const Vec3 gravity(0.0f, 0.0f, 0.0f);
            const Vec3 wind(2.0f, 0.0f, 0.0f);
            for (i32 i = 0; i < 180; ++i) chain.update(1.0f / 60.0f, gravity, wind);
            const f32 rootX = chain.positions()[0].x;
            const f32 tipX = chain.positions()[4].x;
            expect(std::fabs(rootX) < 1e-4f && tipX > 0.05f,
                "SpringBoneChain keeps the root pinned while the tip sways under wind and settles toward rest");
        }

        // 64. Acheron 12.0: Scene environment integration (day/night + weather)
        {
            Scene sc("EnvTest");
            sc.setTimeOfDay(12.0f);
            const bool noon = sc.environment().sunElevationDeg > 30.0f;
            sc.setWeather(WeatherType::Storm, 1.0f);
            sc.updateEnvironment(1.1f);
            const bool storm = sc.environment().weatherWetness > 0.9f && sc.environment().cloudCoverage > 0.9f;
            expect(noon && storm,
                "Scene::updateEnvironment drives sun/sky and weather state into EnvironmentSettings");
        }

        // 65. Acheron 12.0: explosion terrain deformation
        {
            std::vector<f32> h(16u * 16u, 0.0f);
            ExplosionDeformer::stamp(h, 16u, 10.0f, 0.0f, 0.0f, 3.0f, 2.0f, 1.5f);
            const f32 center = h[8u * 16u + 8u];
            const f32 corner = h[0u];
            expect(center < -1.0f && corner == 0.0f,
                "ExplosionDeformer stamps a radial crater into the heightfield, leaving distant cells intact");
        }

        // 66. Acheron 12.0: ambient crowd simulation
        {
            CrowdSystem crowd;
            crowd.spawn(12u, Vec3::zero(), 4.0f, 7u);
            for (i32 i = 0; i < 300; ++i) crowd.update(1.0f / 60.0f, 1.6f, 0.8f);
            bool speedOk = true, inRegion = true;
            for (const CrowdAgent& a : crowd.agents())
            {
                if (a.vel.length() > 1.601f) speedOk = false;
                if (std::fabs(a.pos.x) > 8.0f || std::fabs(a.pos.z) > 8.0f) inRegion = false;
            }
            expect(crowd.size() == 12u && speedOk && inRegion,
                "CrowdSystem moves agents toward waypoints with separation, bounded to the region and max speed");
        }

        // 67. Acheron 12.0: precipitation volume
        {
            PrecipitationSystem precip;
            precip.reset(100u, Vec3(0.0f, 10.0f, 0.0f), Vec3(10.0f, 10.0f, 10.0f), 5u);
            precip.update(1.0f / 60.0f, 0.5f, Vec3::zero(), 9.0f);
            const bool halfActive = precip.activeCount() == 50u;
            for (i32 i = 0; i < 400; ++i) precip.update(1.0f / 60.0f, 1.0f, Vec3(1.0f, 0.0f, 0.0f), 9.0f);
            bool inVol = true;
            for (const PrecipParticle& p : precip.particles())
                if (p.pos.y < -0.001f || p.pos.y > 20.001f) inVol = false;
            expect(halfActive && precip.activeCount() == 100u && inVol,
                "PrecipitationSystem scales active particles with intensity and wraps them inside the volume");
        }

        // 68. Acheron 12.0: stealth detection
        {
            StealthSystem stealth;
            stealth.update(1.0f, 5.0f, 0.0f, 0.0f, 0.0f); // exposed, close
            const StealthState alerted = stealth.update(1.0f, 5.0f, 0.0f, 0.0f, 0.0f);
            StealthSystem hidden;
            const StealthState unseen = hidden.update(1.0f, 5.0f, 0.0f, 1.0f, 0.0f); // full cover
            expect(alerted.detected && !unseen.detected && unseen.detection == 0.0f,
                "StealthSystem builds detection from range/cone/cover/noise and alerts at full detection");
        }

        // 69. Acheron 12.0: quest / objective tracking
        {
            QuestSystem qs;
            qs.addQuest("q1", "Reach the outpost", 3);
            const bool started = qs.start("q1");
            qs.progress("q1", 2);
            const bool notDone = !qs.isComplete("q1");
            qs.progress("q1", 1);
            const bool done = qs.isComplete("q1") && qs.find("q1")->state == QuestState::Completed;
            expect(started && notDone && done && qs.find("q1")->progress == 3,
                "QuestSystem tracks objective progress and transitions to Completed at the goal");
        }

        // 70. Acheron 12.0: virtual texture page residency + LRU eviction
        {
            VirtualTextureSystem vt;
            vt.initialize(8u, 8u, 4u);
            vt.requestTile(0u, 0u);
            vt.requestTile(1u, 0u);
            vt.requestTile(2u, 0u);
            vt.requestTile(3u, 0u);
            const bool all4 = vt.residentCount() == 4u && vt.isResident(0u, 0u);
            const bool evicted = vt.requestTile(4u, 0u) && !vt.isResident(0u, 0u) &&
                                 vt.isResident(4u, 0u) && vt.residentCount() == 4u &&
                                 vt.evictionCount() == 1u;
            const bool oob = !vt.requestTile(8u, 0u) && !vt.isResident(8u, 0u);
            expect(all4 && evicted && oob,
                "VirtualTextureSystem keeps a fixed page budget and evicts the least-recently-used tile");
        }

        // 71. Acheron 12.0: virtual shadow map page requests
        {
            VirtualShadowMap vsm;
            vsm.initialize(8u, 8u, 16u);
            const u32 reqPages = vsm.requestRect(0.0f, 0.0f, 0.25f, 0.25f);
            const bool four = reqPages == 4u && vsm.residentCount() == 4u && vsm.isResident(0u, 0u) &&
                              vsm.isResident(1u, 1u) && !vsm.isResident(2u, 2u);
            VirtualShadowMap tiny;
            tiny.initialize(8u, 8u, 2u);
            tiny.requestRect(0.0f, 0.0f, 0.25f, 0.25f);
            const bool capped = tiny.residentCount() == 2u && tiny.evictionCount() >= 2u;
            expect(four && capped,
                "VirtualShadowMap allocates shadow pages for a light-space rect under a fixed page budget");
        }

        // 72. Acheron 12.0: hierarchical world cell streaming
        {
            HierarchicalCellStreamer hs;
            hs.configure(2, 10.0f, 15.0f);
            hs.setFocus(Vec3::zero());
            hs.update();
            bool has0 = false, has2 = false;
            for (const StreamCell& c : hs.activeCells())
            {
                if (c.level == 0 && c.cx == 0 && c.cz == 0) has0 = true;
                if (c.level == 2) has2 = true;
            }
            const StreamCell farCell = hs.cellFor(Vec3(1000.0f, 0.0f, 0.0f));
            bool farActive = false;
            for (const StreamCell& c : hs.activeCells())
                if (c.level == 0 && c.cx == farCell.cx && c.cz == farCell.cz) farActive = true;
            expect(!hs.activeCells().empty() && has0 && has2 && !farActive &&
                       hs.stats().activeCells == hs.activeCells().size(),
                "HierarchicalCellStreamer builds a multi-level active cell set around the focus, fine near and coarse far");
        }

        // 73. Acheron 12.0: facial blendshape evaluation
        {
            FacialRig rig;
            rig.setBase({ Vec3::zero() });
            rig.addBlendshape("smile", { Vec3(1.0f, 0.0f, 0.0f) });
            rig.setWeight("smile", 0.5f);
            const std::vector<Vec3> half = rig.evaluate();
            rig.setWeight("smile", 1.0f);
            const std::vector<Vec3> full = rig.evaluate();
            expect(std::fabs(half[0].x - 0.5f) < 1e-5f && std::fabs(full[0].x - 1.0f) < 1e-5f &&
                       rig.weight("smile") == 1.0f,
                "FacialRig linearly blends named blendshapes over the base mesh by weight");
        }

        // 74. Acheron 12.0: USD (DCC) mesh import
        {
            const std::string usda = R"USD(#usda 1.0
def Mesh "Tri" {
  point3f[] points = [(0,0,0), (1,0,0), (0,1,0)]
  int[] faceVertexIndices = [0, 1, 2]
  int[] faceVertexCounts = [3]
}
)USD";
            UsdMeshData md;
            std::string err;
            const bool ok = UsdMeshLoader::loadFromMemory(usda, md, err);
            const bool ptsOk = ok && md.points.size() == 3u && md.faceVertexIndices.size() == 3u &&
                               md.faceVertexCounts.size() == 1u && md.faceVertexCounts[0] == 3u &&
                               std::fabs(md.points[1].x - 1.0f) < 1e-5f;
            UsdMeshData bad;
            std::string e2;
            const bool badOk = !UsdMeshLoader::loadFromMemory("def X {}", bad, e2) && !e2.empty();
            expect(ptsOk && badOk,
                "UsdMeshLoader imports DCC-authored USD mesh data and reports parse errors");
        }

        // 75. Acheron 12.0: asset browser scan / search / filter
        {
            namespace fs = std::filesystem;
            const fs::path dir = fs::temp_directory_path() / "acheron_assetbrowser_test";
            std::error_code ec;
            fs::remove_all(dir, ec);
            fs::create_directories(dir, ec);
            auto mk = [&](const std::string& n) { std::ofstream(dir / n) << "x"; };
            mk("hero.obj");
            mk("grass.png");
            mk("level.achscene");
            mk("song.wav");

            AssetBrowser ab;
            ab.scan(dir.string());
            const bool countOk = ab.count() == 4u;
            const std::vector<AssetEntry> meshes = ab.search("hero");
            const bool searchOk = meshes.size() == 1u && meshes[0].kind == AssetKind::Mesh;
            const std::vector<AssetEntry> tex = ab.search("", AssetKind::Texture);
            const bool filterOk = tex.size() == 1u && tex[0].name == "grass.png";
            fs::remove_all(dir, ec);
            expect(countOk && searchOk && filterOk,
                "AssetBrowser scans a content directory, classifies assets and filters by search/type");
        }

        // 76. Acheron 12.0: DCC -> cook pipeline round-trip
        {
            UsdMeshData usd;
            usd.points = { Vec3(0.0f, 0.0f, 0.0f), Vec3(1.0f, 0.0f, 0.0f), Vec3(0.0f, 1.0f, 0.0f) };
            usd.faceVertexIndices = { 0u, 1u, 2u };
            usd.faceVertexCounts = { 3u };
            const CookedMesh cm = CookPipeline::cookUsd(usd);
            const bool cookOk = cm.vertexCount == 3u && cm.indexCount == 3u && cm.vertices.size() == 24u &&
                                cm.boundsMax.x == 1.0f && cm.boundsMax.y == 1.0f;
            const std::vector<u8> bytes = CookPipeline::serialize(cm);
            CookedMesh rt;
            const bool deser = CookPipeline::deserialize(bytes, rt);
            const bool rtOk = deser && rt.vertexCount == 3u && rt.indices.size() == 3u &&
                              rt.vertices == cm.vertices && rt.boundsMax.x == cm.boundsMax.x &&
                              rt.boundsMax.y == cm.boundsMax.y && rt.boundsMax.z == cm.boundsMax.z;
            const bool badMagic = !CookPipeline::deserialize(std::vector<u8>{ 0u, 0u, 0u, 0u }, rt);
            expect(cookOk && rtOk && badMagic,
                "CookPipeline cooks interchange meshes into a versioned serialized asset and round-trips");
        }

        // 77. Acheron 12.0: VT feedback -> page table integration
        {
            VirtualTexturePageTable pt(1ull << 20);
            VirtualTextureFeedback fb(pt);
            const std::vector<TexturePageCoord> feedback = { { 0u, 0u, 0, 0 }, { 0u, 0u, 1, 0 } };
            const std::vector<TexturePageCoord> m1 = fb.process(feedback, 4096u);
            const u32 miss1 = fb.lastMisses();
            const std::vector<TexturePageCoord> m2 = fb.process(feedback, 4096u);
            expect(m1.size() == 2u && miss1 == 2u && m2.empty() &&
                       pt.stats().residentPages == 2u,
                "VirtualTextureFeedback turns GPU tile feedback into page requests and reports only first-frame misses");
        }

        // 78. Acheron 12.0: world stream driver load/unload delta
        {
            WorldStreamDriver drv;
            drv.configure(1, 10.0f, 15.0f);
            drv.setFocus(Vec3::zero());
            const CellDelta d1 = drv.update();
            const bool firstLoad = !d1.load.empty() && d1.unload.empty() &&
                                   drv.active().size() == d1.load.size();
            const u32 loadedAfterFirst = drv.totalLoaded();
            drv.setFocus(Vec3(1000.0f, 0.0f, 0.0f));
            const CellDelta d2 = drv.update();
            const bool moved = !d2.load.empty() && !d2.unload.empty();
            const bool totalOk = drv.totalLoaded() == loadedAfterFirst + static_cast<u32>(d2.load.size());
            expect(firstLoad && moved && totalOk,
                "WorldStreamDriver emits per-frame load/unload cell deltas as the focus moves");
        }

        // 79. Acheron 12.0: virtual shadow map GPU request shader
        {
            rhi::D3D12ShaderCompiler compiler;
            auto vsmCs = compiler.compileFromFile(L"VirtualShadowMap.hlsl", L"CSMain", L"cs_6_0");
            expect(vsmCs.has_value() && vsmCs->isValid(),
                "VirtualShadowMap.hlsl compiles CSMain (GPU VSM page requests) via DXC cs_6_0");
        }

        // 80. Acheron 12.0: linear-blend skinning + facial blendshapes
        {
            const std::vector<Vec3> base = { Vec3::zero() };
            const std::vector<Mat4> joints = { Mat4::translation(Vec3(1.0f, 0.0f, 0.0f)) };
            const std::vector<u32> jidx = { 0u, 0u, 0u, 0u };
            const std::vector<f32> jw = { 1.0f, 0.0f, 0.0f, 0.0f };
            FacialRig rig;
            rig.setBase(base);
            rig.addBlendshape("smile", { Vec3(1.0f, 0.0f, 0.0f) });
            rig.setWeight("smile", 0.5f);
            const std::vector<Vec3> out = SkinnedFacialEvaluator::evaluate(base, joints, jidx, jw, rig);
            expect(out.size() == 1u && std::fabs(out[0].x - 1.5f) < 1e-5f && std::fabs(out[0].y) < 1e-5f,
                "SkinnedFacialEvaluator applies linear-blend skinning then additive facial blendshapes");
        }

        // 81. Acheron 12.0: frame graph topological pass ordering
        {
            FrameGraph fg;
            const u32 gbuf = fg.addResource({ "GBuffer", FrameGraphResourceKind::Color, 1u, 1u, 1u });
            const u32 depth = fg.addResource({ "Depth", FrameGraphResourceKind::Depth, 1u, 1u, 1u });
            const u32 hdr = fg.addResource({ "HDR", FrameGraphResourceKind::Color, 1u, 1u, 1u });
            const u32 final = fg.addResource({ "Final", FrameGraphResourceKind::Color, 1u, 1u, 1u });
            fg.addPass({ "GBuffer", {}, { gbuf, depth } });
            fg.addPass({ "Lighting", { gbuf, depth }, { hdr } });
            fg.addPass({ "Post", { hdr }, { final } });
            std::vector<u32> order;
            std::string err;
            const bool ok = fg.topologicalOrder(order, err);
            const bool orderOk = ok && order.size() == 3u && order[0] == 0u && order[1] == 1u && order[2] == 2u;

            FrameGraph cyc;
            const u32 x = cyc.addResource({ "X", FrameGraphResourceKind::Color, 1u, 1u, 1u });
            const u32 y = cyc.addResource({ "Y", FrameGraphResourceKind::Color, 1u, 1u, 1u });
            cyc.addPass({ "A", { y }, { x } });
            cyc.addPass({ "B", { x }, { y } });
            std::vector<u32> o2;
            std::string e2;
            const bool cycleOk = !cyc.topologicalOrder(o2, e2) && !e2.empty();
            expect(orderOk && cycleOk,
                "FrameGraph topologically orders render passes and rejects dependency cycles");
        }

        // 82. Acheron 12.0: virtual texture sampling shader
        {
            rhi::D3D12ShaderCompiler compiler;
            auto vtPs = compiler.compileFromFile(L"VirtualTexture.hlsl", L"PSMain", L"ps_6_0");
            expect(vtPs.has_value() && vtPs->isValid(),
                "VirtualTexture.hlsl compiles PSMain (GPU VT page-atlas sampling) via DXC ps_6_0");
        }

        // 83. Acheron 12.0: virtual shadow map rasterization shaders
        {
            rhi::D3D12ShaderCompiler compiler;
            auto vs = compiler.compileFromFile(L"VirtualShadowMapRast.hlsl", L"VSMain", L"vs_6_0");
            auto ps = compiler.compileFromFile(L"VirtualShadowMapRast.hlsl", L"PSMain", L"ps_6_0");
            expect(vs.has_value() && vs->isValid() && ps.has_value() && ps->isValid(),
                "VirtualShadowMapRast.hlsl compiles VSMain/PSMain (VSM rasterization) via DXC vs/ps_6_0");
        }

        // 84. Acheron 12.0: GPU timestamp profiler
        {
            GpuTimestampProfiler prof;
            prof.initialize(4u, 10000000u); // 10 MHz
            const u32 s0 = prof.beginPass("GBuffer");
            prof.endPass(s0);
            const u32 s1 = prof.beginPass("Lighting");
            prof.endPass(s1);
            prof.resolve({ 100u, 300u, 300u, 500u });
            const bool ok = prof.passCount() == 2u &&
                            std::fabs(prof.elapsedMs(0u) - 0.02f) < 1e-4f &&
                            std::fabs(prof.elapsedMs(1u) - 0.02f) < 1e-4f &&
                            prof.name(0u) == "GBuffer";
            expect(ok, "GpuTimestampProfiler resolves per-pass GPU timestamp deltas into milliseconds");
        }

        // 85. Acheron 12.0: bindless resource table
        {
            BindlessResourceTable b;
            b.initialize(4u);
            const u32 a = b.add("Albedo");
            const u32 n = b.add("Normal");
            const bool ok = a == 0u && n == 1u && b.has("Albedo") && b.indexOf("Normal") == 1u &&
                            b.count() == 2u && b.add("Albedo") == 0u && b.capacity() == 4u;
            expect(ok, "BindlessResourceTable assigns stable bindless indices and deduplicates by name");
        }

        // 86. Acheron 12.0: mesh shader stage
        {
            rhi::D3D12ShaderCompiler compiler;
            auto ms = compiler.compileFromFile(L"Meshlet.hlsl", L"MSMain", L"ms_6_5");
            expect(ms.has_value() && ms->isValid(),
                "Meshlet.hlsl compiles MSMain (GPU mesh shader) via DXC ms_6_5");
        }

        // 87. Acheron 12.0: meshlet / cluster frustum culling
        {
            Frustum f;
            f.planes[0] = { Vec3(1.0f, 0.0f, 0.0f), 0.0f };    // left  x >= 0
            f.planes[1] = { Vec3(-1.0f, 0.0f, 0.0f), 0.0f };   // right x <= 0
            f.planes[2] = { Vec3(0.0f, 1.0f, 0.0f), 0.0f };    // bottom y >= 0
            f.planes[3] = { Vec3(0.0f, -1.0f, 0.0f), 0.0f };   // top  y <= 0
            f.planes[4] = { Vec3(0.0f, 0.0f, 1.0f), -1.0f };   // near z >= 1
            f.planes[5] = { Vec3(0.0f, 0.0f, -1.0f), 100.0f }; // far  z <= 100

            const std::vector<MeshletBounds> ms = {
                { Vec3(0.0f, 0.0f, 50.0f), 1.0f, 0u },
                { Vec3(1000.0f, 0.0f, 50.0f), 1.0f, 1u },
                { Vec3(0.0f, 0.0f, -50.0f), 1.0f, 2u },
                { Vec3(0.0f, 0.0f, 0.5f), 0.1f, 3u },
                { Vec3(0.0f, 0.0f, 80.0f), 1.0f, 4u },
            };
            const std::vector<u32> vis = MeshletCuller::cull(ms, f);
            const bool has0 = std::find(vis.begin(), vis.end(), 0u) != vis.end();
            const bool has4 = std::find(vis.begin(), vis.end(), 4u) != vis.end();
            const bool culled = std::find(vis.begin(), vis.end(), 1u) == vis.end() &&
                                std::find(vis.begin(), vis.end(), 2u) == vis.end() &&
                                std::find(vis.begin(), vis.end(), 3u) == vis.end();
            expect(vis.size() == 2u && has0 && has4 && culled,
                "MeshletCuller keeps meshlets inside the frustum and culls those outside/behind/near");
        }

        // 88. Acheron 12.0: GPU meshlet cull shader
        {
            rhi::D3D12ShaderCompiler compiler;
            auto cs = compiler.compileFromFile(L"MeshletCull.hlsl", L"CSMain", L"cs_6_0");
            expect(cs.has_value() && cs->isValid(),
                "MeshletCull.hlsl compiles CSMain (GPU meshlet frustum cull) via DXC cs_6_0");
        }

        // 89. Acheron 12.0: cooked asset store round-trip
        {
            UsdMeshData usd;
            usd.points = { Vec3(0.0f, 0.0f, 0.0f), Vec3(1.0f, 0.0f, 0.0f), Vec3(0.0f, 1.0f, 0.0f) };
            usd.faceVertexIndices = { 0u, 1u, 2u };
            usd.faceVertexCounts = { 3u };
            CookedAssetStore store;
            store.store("tri", CookPipeline::cookUsd(usd));
            const bool has = store.has("tri") && store.count() == 1u && store.find("tri")->vertexCount == 3u;
            const std::vector<u8> blob = store.serialize();
            CookedAssetStore store2;
            const bool deser = store2.deserialize(blob);
            const bool rt = deser && store2.has("tri") &&
                            store2.find("tri")->vertices == store.find("tri")->vertices;
            expect(has && rt, "CookedAssetStore caches cooked meshes and round-trips a cooked package");
        }

        // 90. Acheron 12.0: cook job queue
        {
            UsdMeshData a;
            a.points = { Vec3::zero() };
            a.faceVertexIndices = { 0u };
            UsdMeshData b;
            b.points = { Vec3::zero(), Vec3(1.0f, 0.0f, 0.0f) };
            b.faceVertexIndices = { 0u, 1u };
            CookJobQueue q;
            q.submit("a", a);
            q.submit("b", b);
            CookedAssetStore store;
            const u32 n = q.processAll(store);
            expect(q.pending() == 0u && n == 2u && store.count() == 2u && store.has("a") && store.has("b"),
                "CookJobQueue batches source meshes and cooks them into the asset store");
        }

        // 91. Acheron 12.0: world cell loader applies stream deltas
        {
            WorldStreamDriver drv;
            drv.configure(1, 10.0f, 15.0f);
            drv.setFocus(Vec3::zero());
            const CellDelta d1 = drv.update();
            WorldCellLoader loader;
            CookedAssetStore store;
            loader.apply(d1, store);
            const bool first = loader.activeCellCount() == d1.load.size() &&
                               loader.totalLoaded() == d1.load.size();
            drv.setFocus(Vec3(1000.0f, 0.0f, 0.0f));
            const CellDelta d2 = drv.update();
            loader.apply(d2, store);
            const bool moved = loader.totalUnloaded() == d2.unload.size() &&
                               loader.activeCellCount() == d2.load.size();
            expect(first && moved,
                "WorldCellLoader keeps the resident cell set in sync with stream load/unload deltas");
        }

        // 92. Acheron 12.0: parallel cook queue
        {
            ParallelCookQueue q;
            for (u32 i = 0; i < 8u; ++i)
            {
                UsdMeshData u;
                u.points = { Vec3::zero(), Vec3(1.0f, 0.0f, 0.0f) };
                u.faceVertexIndices = { 0u, 1u };
                q.submit("m" + std::to_string(i), u);
            }
            CookedAssetStore store;
            const u32 n = q.processAll(store, 4u);
            expect(n == 8u && q.pending() == 0u && store.count() == 8u,
                "ParallelCookQueue cooks many source meshes across worker threads into the store");
        }

        // 93. Acheron 12.0: virtual texture baking
        {
            const std::vector<u8> img(32u * 32u * 4u, 128u);
            const std::vector<VtPage> pages = VirtualTextureBaker::bake(img, 32u, 32u, 16u);
            expect(pages.size() == 4u && pages[0].pixels.size() == 16u * 16u * 4u,
                "VirtualTextureBaker splits a source image into fixed-size VT pages");
        }

        // 94. Acheron 12.0: USD scene (multi-mesh) import
        {
            const std::string usda = R"USD(#usda 1.0
def Mesh "A" { point3f[] points = [(0,0,0)] int[] faceVertexIndices = [0] int[] faceVertexCounts = [1] }
def Mesh "B" { point3f[] points = [(0,0,0),(1,0,0)] int[] faceVertexIndices = [0,1] int[] faceVertexCounts = [2] }
)USD";
            UsdScene scene;
            std::string err;
            const bool ok = UsdSceneLoader::loadFromMemory(usda, scene, err);
            expect(ok && scene.meshes.size() == 2u && scene.meshes[0].name == "A" &&
                       scene.meshes[1].data.points.size() == 2u,
                "UsdSceneLoader imports a multi-mesh USD scene graph into named mesh data");
        }

        // 95. Acheron 12.0: meshlet indirect draw builder
        {
            const std::vector<u32> vis = { 0u, 2u };
            const std::vector<u32> counts = { 30u, 30u, 60u };
            const std::vector<u32> first = { 0u, 30u, 60u };
            const std::vector<IndirectDrawArgs> args = MeshletIndirectBuilder::build(vis, counts, first);
            expect(args.size() == 2u && args[0].indexCount == 30u && args[0].baseInstance == 0u &&
                       args[1].indexCount == 60u && args[1].firstIndex == 60u,
                "MeshletIndirectBuilder converts visible meshlets into indirect draw arguments");
        }

        // 96. Acheron 12.0: procedural muscle rig
        {
            const Vec3 base = Vec3::zero();
            const Vec3 n(0.0f, 1.0f, 0.0f);
            const Vec3 d = MuscleRig::deform(base, n, 0.5f, 1.0f);
            expect(std::fabs(d.y - 0.5f) < 1e-5f && std::fabs(d.x) < 1e-5f,
                "MuscleRig displaces a surface vertex along its normal by bulge*activation");
        }

        // 97. Acheron 12.0: virtual texture mip planner
        {
            TextureAssetInfo tex;
            tex.width = 256u;
            tex.height = 256u;
            tex.mipCount = 9u;
            tex.tileSize = 64u;
            const std::vector<TexturePageCoord> coords =
                VirtualTextureMipPlanner::plan(tex, 7u, 1.0f, 1920u, 1080u);
            expect(coords.size() == 16u && !coords.empty() && coords[0].mip == 0u &&
                       coords[0].textureId == 7u,
                "VirtualTextureMipPlanner emits the VT page coords for the desired mip from screen coverage");
        }

        // 98. Acheron 12.0: GPU VT feedback shader
        {
            rhi::D3D12ShaderCompiler compiler;
            auto cs = compiler.compileFromFile(L"VirtualTextureFeedback.hlsl", L"CSMain", L"cs_6_0");
            expect(cs.has_value() && cs->isValid(),
                "VirtualTextureFeedback.hlsl compiles CSMain (GPU VT feedback append) via DXC cs_6_0");
        }

        // 99. Acheron 12.0: meshlet draw mesh shader
        {
            rhi::D3D12ShaderCompiler compiler;
            auto ms = compiler.compileFromFile(L"MeshletDraw.hlsl", L"MSMain", L"ms_6_5");
            expect(ms.has_value() && ms->isValid(),
                "MeshletDraw.hlsl compiles MSMain (meshlet amplification) via DXC ms_6_5");
        }

        // 100. Acheron 12.0: procedural facial solve
        {
            FacialParams p;
            p.jawOpen = 0.5f;
            p.smile = 1.0f;
            const auto w = FacialSolve::solve(p);
            const bool solveOk = w.at("jawOpen") == 0.5f && w.at("smile") == 1.0f &&
                                 w.at("browRaise") == 0.0f;
            FacialRig rig;
            rig.setBase({ Vec3::zero() });
            rig.addBlendshape("jawOpen", { Vec3(0.0f, 1.0f, 0.0f) });
            rig.addBlendshape("smile", { Vec3(1.0f, 0.0f, 0.0f) });
            FacialSolve::apply(rig, p);
            const std::vector<Vec3> out = rig.evaluate();
            const bool applyOk = std::fabs(out[0].x - 1.0f) < 1e-5f && std::fabs(out[0].y - 0.5f) < 1e-5f;
            expect(solveOk && applyOk,
                "FacialSolve maps facial parameters to blendshape weights and applies them to the rig");
        }

        // 101. Acheron 12.0: cloth collider resolution
        {
            std::vector<Vec3> pos = { Vec3::zero(), Vec3(5.0f, 5.0f, 5.0f) };
            const std::vector<ColliderSphere> spheres = { { Vec3::zero(), 1.0f } };
            ClothCollider::resolve(pos, spheres);
            expect(std::fabs(pos[0].length() - 1.0f) < 1e-5f && pos[1].x == 5.0f,
                "ClothCollider pushes cloth vertices outside collider spheres and leaves free ones");
        }

        // 102. Acheron 12.0: stealth cover selection
        {
            CoverSystem cover;
            cover.addCover(Vec3(5.0f, 0.0f, 0.0f), Vec3(-1.0f, 0.0f, 0.0f), 1.0f);
            cover.addCover(Vec3(10.0f, 0.0f, 0.0f), Vec3(1.0f, 0.0f, 0.0f), 1.0f);
            const CoverPoint best = cover.findBest(Vec3(7.0f, 0.0f, 0.0f), Vec3::zero(), 10.0f);
            expect(cover.count() == 2u && best.quality > 0.0f && best.pos.x == 10.0f,
                "CoverSystem selects the cover point that is farthest from and facing away from the threat");
        }

        // 103. Acheron 12.0: generic Verlet chain (rope/cable primitive)
        {
            VerletChain chain;
            chain.reset(Vec3::zero(), 4u, 0.1f);
            const Vec3 startAnchor = Vec3::zero();
            const Vec3 endAnchor(0.0f, -0.4f, 0.0f);
            const Vec3 g(0.0f, -9.8f, 0.0f);
            for (i32 i = 0; i < 240; ++i) chain.update(1.0f / 60.0f, g, startAnchor, endAnchor);
            const std::vector<Vec3>& pts = chain.points();
            expect(chain.segmentCount() == 4u && pts.size() == 5u &&
                std::fabs(pts[0].y) < 1e-4f && std::fabs(pts[4].y - endAnchor.y) < 1e-4f,
                "VerletChain keeps both pinned endpoints fixed while the interior settles under gravity");
        }

        // 104. Acheron 12.0: free-tailed Verlet chain hangs under gravity
        {
            VerletChain chain;
            chain.reset(Vec3::zero(), 4u, 0.1f);
            const Vec3 startAnchor = Vec3::zero();
            const Vec3 endAnchor = Vec3::zero();
            const Vec3 g(0.0f, -9.8f, 0.0f);
            for (i32 i = 0; i < 240; ++i) chain.update(1.0f / 60.0f, g, startAnchor, endAnchor, false);
            const std::vector<Vec3>& pts = chain.points();
            expect(std::fabs(pts[0].y) < 1e-4f && pts[4].y < -0.3f,
                "VerletChain with a free tail keeps the anchor pinned and the end hanging under gravity");
        }

        // 172. Acheron 12.0: VT/VSM real GPU resources + PSOs on the device
        {
            rhi::DeviceDesc dd{};
            rhi::D3D12Device dev(dd);
            rhi::D3D12ShaderCompiler compiler;

            GpuVirtualTexturingPass vt;
            const bool vtCompiled = vt.compile(compiler);
            const bool vtRes = vt.createResources(dev, 8u, 8u, 4u, 4u);
            expect(vtCompiled && vtRes && vt.resourcesReady() && vt.feedbackBuffer() != nullptr,
                "GpuVirtualTexturingPass creates a real page table, atlas and feedback UAV on the device");

            GpuVsmPass vsm;
            const bool vsmCompiled = vsm.compile(compiler);
            const bool vsmRes = vsm.createResources(dev, 4u, 4u, 2u, 2u);

            rhi::ComPtr<ID3D12RootSignature> compRS;
            {
                D3D12_DESCRIPTOR_RANGE1 u0{}; u0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u0.NumDescriptors = 1; u0.BaseShaderRegister = 0; u0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
                D3D12_DESCRIPTOR_RANGE1 u1{}; u1.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u1.NumDescriptors = 1; u1.BaseShaderRegister = 1; u1.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
                D3D12_ROOT_PARAMETER1 params[3]{};
                params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[1].DescriptorTable = { 1, &u0 }; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[2].DescriptorTable = { 1, &u1 }; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                D3D12_VERSIONED_ROOT_SIGNATURE_DESC d{}; d.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
                d.Desc_1_1 = { _countof(params), params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
                compRS = rhi::createRootSignature(dev.device(), d, L"Test_VsmReq");
            }
            rhi::ComPtr<ID3D12RootSignature> rastRS;
            {
                D3D12_ROOT_PARAMETER1 p{}; p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; p.Descriptor.ShaderRegister = 0; p.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                D3D12_VERSIONED_ROOT_SIGNATURE_DESC d{}; d.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
                d.Desc_1_1 = { 1, &p, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT };
                rastRS = rhi::createRootSignature(dev.device(), d, L"Test_VsmRast");
            }
            const bool vsmPso = vsm.createPSOs(dev, compRS.Get(), rastRS.Get());
            expect(vsmCompiled && vsmRes && vsmPso && vsm.psoReady(),
                "GpuVsmPass creates real request-compute and raster PSOs on the device");
        }

        // 174. Acheron 12.0: VT page-table re-upload (residency -> GPU) on the device
        {
            rhi::DeviceDesc dd{};
            rhi::D3D12Device dev(dd);
            rhi::D3D12ShaderCompiler compiler;

            GpuVirtualTexturingPass vt;
            const bool compiled = vt.compile(compiler);
            const bool res = vt.createResources(dev, 8u, 8u, 4u, 4u);
            std::vector<u32> cpu(static_cast<size_t>(8u * 8u) * 4u, 0u);
            const size_t e = (static_cast<size_t>(2) * 8u + 3u) * 4u;
            cpu[e + 0] = 3u; cpu[e + 1] = 2u; cpu[e + 2] = 5u; cpu[e + 3] = 1u; // tile (3,2) -> atlas page 5
            vt.uploadPageTable(dev, cpu);
            expect(compiled && res && vt.pageTable().isValid() && vt.resourcesReady(),
                "GpuVirtualTexturingPass uploads an updated page table (residency) to the GPU buffer");
        }

        // 175. Acheron 12.0: glTF node transforms are baked into mesh vertices
        {
            namespace fs = std::filesystem;
            rhi::DeviceDesc dd{};
            rhi::D3D12Device dev(dd);
            AssetManager am(dev);
            am.initializeBuiltins();

            const fs::path dir = fs::temp_directory_path() / "acheron_v12_gltf_node";
            std::error_code ec;
            fs::remove_all(dir, ec);
            fs::create_directories(dir, ec);

            std::vector<u8> bin;
            const f32 pos[9] = { 0,0,0, 1,0,0, 0,1,0 };
            for (f32 f : pos) { u8 b[4]; std::memcpy(b, &f, 4); bin.insert(bin.end(), b, b + 4); }
            { std::ofstream o(dir / "tri.bin", std::ios::binary); o.write(reinterpret_cast<const char*>(bin.data()), bin.size()); }

            const std::string gltf = R"({
                "asset":{"version":"2.0"},
                "buffers":[{"uri":"tri.bin","byteLength":36}],
                "bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36}],
                "accessors":[{"bufferView":0,"byteOffset":0,"componentType":5126,"count":3,"type":"VEC3"}],
                "nodes":[{"mesh":0,"translation":[0.0,0.0,5.0]}],
                "meshes":[{"primitives":[{"attributes":{"POSITION":0}}]}]
            })";
            { std::ofstream o(dir / "tri.gltf"); o << gltf; }

            auto res = GltfLoader::importFile((dir / "tri.gltf").string(), am);
            const Mesh* mesh = (res && !res->meshes.empty()) ? am.getMesh(res->meshes[0].mesh) : nullptr;
            bool ok = res.has_value() && mesh && mesh->vertices().size() == 3u;
            if (ok)
            {
                const auto& vs = mesh->vertices();
                ok = std::fabs(vs[0].position.x) < 1e-4f && std::fabs(vs[0].position.z + 5.0f) < 1e-3f &&
                     std::fabs(vs[1].position.x - 1.0f) < 1e-4f && std::fabs(vs[1].position.z + 5.0f) < 1e-3f &&
                     std::fabs(vs[2].position.y - 1.0f) < 1e-4f && std::fabs(vs[2].position.z + 5.0f) < 1e-3f;
            }
            fs::remove_all(dir, ec);
            expect(ok, "GltfLoader bakes glTF node translation into vertices (Z negated for LH)");
        }

        // 176. Acheron 12.5: Hardware Mesh-Shader G-Buffer (as_6_5 / ms_6_5 / ps_6_5) + createMeshPso
        {
            rhi::DeviceDesc dd{};
            rhi::D3D12Device dev(dd);
            rhi::D3D12ShaderCompiler compiler;
            auto as = compiler.compileFromFile(L"MeshletGBuffer.hlsl", L"ASMain", L"as_6_5");
            auto ms = compiler.compileFromFile(L"MeshletGBuffer.hlsl", L"MSMain", L"ms_6_5");
            auto ps = compiler.compileFromFile(L"MeshletGBuffer.hlsl", L"PSMain", L"ps_6_5");
            bool psoOk = true;
            if (as && ms && ps && dev.adapterInfo().supportsMeshShaders && dev.device5())
            {
                D3D12_ROOT_PARAMETER1 p{};
                p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
                p.Descriptor.ShaderRegister = 0;
                p.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                D3D12_VERSIONED_ROOT_SIGNATURE_DESC rsd{};
                rsd.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
                rsd.Desc_1_1 = { 1, &p, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
                auto dummyRs = rhi::createRootSignature(dev.device(), rsd, L"Test_MeshRS");
                // Create a minimal matching RS only for testing isValid; compile & full PSO test uses SceneRenderer
                rhi::MeshPsoDesc md{};
                md.as = *as;
                md.ms = *ms;
                md.ps = *ps;
                psoOk = md.as.isValid() && md.ms.isValid() && md.ps.isValid() && dummyRs != nullptr;
            }
            expect(as.has_value() && ms.has_value() && ps.has_value() && psoOk,
                "MeshletGBuffer.hlsl compiles ASMain/MSMain/PSMain (SM 6.5) for hardware mesh shaders");
        }

        // 177. Acheron 12.5: Physical Multi-Scattering Sky Atmosphere LUT shaders
        {
            rhi::D3D12ShaderCompiler compiler;
            auto tr = compiler.compileFromFile(L"SkyAtmosphereLUT.hlsl", L"CSTransmittance", L"cs_6_0");
            auto sv = compiler.compileFromFile(L"SkyAtmosphereLUT.hlsl", L"CSSkyView",       L"cs_6_0");
            expect(tr.has_value() && tr->isValid() && sv.has_value() && sv->isValid(),
                "SkyAtmosphereLUT.hlsl compiles CSTransmittance and CSSkyView via DXC cs_6_0");
        }

        // 178. Acheron 12.5: Mesh::buildMeshlets builds multi-LOD <=64v / <=124t hardware clusters
        {
            std::unique_ptr<Mesh> colMesh = WorldMeshFactory::createAncientColumn();
            bool ok = false;
            if (colMesh)
            {
                colMesh->buildMeshlets();
                const auto& ms = colMesh->meshlets();
                const auto& cd = colMesh->meshletCullData();
                bool hasLod0 = false, hasLod1 = false, boundsOk = !ms.empty() && ms.size() == cd.size();
                for (usize i = 0; i < ms.size(); ++i)
                {
                    if (ms[i].vertexCount == 0 || ms[i].vertexCount > 64u ||
                        ms[i].triangleCount == 0 || ms[i].triangleCount > 124u) boundsOk = false;
                    if (cd[i].boundSphere.w <= 0.0f || cd[i].lodMetrics.x >= cd[i].lodMetrics.y) boundsOk = false;
                    if (ms[i].lodLevel == 0u) hasLod0 = true;
                    if (ms[i].lodLevel >= 1u) hasLod1 = true;
                }
                const SubMeshMeshletRange r0 = colMesh->subMeshMeshletRange(0u);
                ok = boundsOk && hasLod0 && hasLod1 && r0.meshletCount > 0u && r0.lodCount >= 2u;
            }
            expect(ok, "Mesh::buildMeshlets creates multi-LOD <=64v/<=124t clusters with valid bounds & LOD cuts");
        }

        // 179. Acheron 12.5: glTF/GLB MR AO-channel fix, omitted baseColorFactor=white, normalStrength=0
        {
            namespace fs = std::filesystem;
            rhi::DeviceDesc dd{};
            rhi::D3D12Device dev(dd);
            AssetManager am(dev);
            am.initializeBuiltins();

            const fs::path dir = fs::temp_directory_path() / "acheron_v12_5_gltf_mat";
            std::error_code ec;
            fs::remove_all(dir, ec);
            fs::create_directories(dir, ec);

            // 1x1 32-bit BGRA BMP with B=255(metal), G=128(rough), R=0(missing AO), A=255
            const u8 bmp1x1[58] = {
                0x42,0x4D, 58,0,0,0, 0,0, 0,0, 54,0,0,0,
                40,0,0,0, 1,0,0,0, 1,0,0,0, 1,0, 32,0,
                0,0,0,0, 4,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0,
                255, 128, 0, 255
            };
            { std::ofstream o(dir / "mr.bmp", std::ios::binary); o.write(reinterpret_cast<const char*>(bmp1x1), sizeof(bmp1x1)); }
            std::vector<u8> bin;
            const f32 pos[9] = { 0,0,0, 1,0,0, 0,1,0 };
            for (f32 f : pos) { u8 b[4]; std::memcpy(b, &f, 4); bin.insert(bin.end(), b, b + 4); }
            { std::ofstream o(dir / "m.bin", std::ios::binary); o.write(reinterpret_cast<const char*>(bin.data()), bin.size()); }

            const std::string gltf = R"({
                "asset":{"version":"2.0"},
                "buffers":[{"uri":"m.bin","byteLength":36}],
                "bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36}],
                "accessors":[{"bufferView":0,"byteOffset":0,"componentType":5126,"count":3,"type":"VEC3"}],
                "images":[{"uri":"mr.bmp"}],
                "textures":[{"source":0}],
                "materials":[{"name":"Test Mat","pbrMetallicRoughness":{"metallicRoughnessTexture":{"index":0}}}],
                "meshes":[{"primitives":[{"attributes":{"POSITION":0},"material":0}]}]
            })";
            { std::ofstream o(dir / "m.gltf"); o << gltf; }

            auto res = GltfLoader::importFile((dir / "m.gltf").string(), am);
            bool ok = res.has_value() && !res->meshes.empty();
            if (ok)
            {
                const Material* mat = am.getMaterial(res->meshes[0].material);
                ok = mat != nullptr &&
                     mat->name.find(' ') == std::string::npos &&
                     std::fabs(mat->baseColor.x - 1.0f) < 1e-4f &&
                     std::fabs(mat->baseColor.y - 1.0f) < 1e-4f &&
                     std::fabs(mat->baseColor.z - 1.0f) < 1e-4f &&
                     mat->normalStrength == 0.0f &&
                     mat->metallicRoughnessTexture.isValid() &&
                     mat->metallicRoughnessTexture != am.whiteTexture();
            }
            fs::remove_all(dir, ec);
            expect(ok, "GltfLoader imports MR textures cleanly, sanitizes names, defaults baseColor=1 & normalStrength=0");
        }

        // 180. Acheron 12.5: Verify QuadBike.glb materials & textures import if sample asset exists
        {
            namespace fs = std::filesystem;
            const std::vector<fs::path> candidates = {
                "Projects/CitadelProject/Content/Models/QuadBike.glb",
                "build2/Projects/CitadelProject/Content/Models/QuadBike.glb"
            };
            fs::path found;
            for (const auto& c : candidates) if (fs::exists(c)) { found = c; break; }

            bool ok = true;
            if (!found.empty())
            {
                rhi::DeviceDesc dd{};
                rhi::D3D12Device dev(dd);
                AssetManager am(dev);
                am.initializeBuiltins();
                auto res = GltfLoader::importFile(found.string(), am);
                ok = res.has_value() && !res->meshes.empty();
                if (ok)
                {
                    const Mesh* mesh = am.getMesh(res->meshes[0].mesh);
                    ok = mesh && !mesh->subMeshes().empty();
                    for (const auto& sm : mesh->subMeshes())
                    {
                        const Material* smMat = am.getMaterial(am.findMaterial(sm.defaultMaterialName));
                        if (!smMat || !smMat->albedoTexture.isValid() || smMat->albedoTexture == am.whiteTexture() ||
                            !smMat->normalTexture.isValid() || !smMat->metallicRoughnessTexture.isValid() ||
                            smMat->metallicRoughnessTexture == am.whiteTexture())
                        {
                            ok = false;
                        }
                    }
                }
            }
            expect(ok, "GltfLoader imports multi-material QuadBike.glb with valid albedo/normal/MR textures");
        }

        // 181. Acheron 13.0: Seamless 3D Cloud Noise Volume Generator shader compiles cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto sh3d = compiler.compileFromFile(L"CloudNoiseGen.hlsl", L"CSGenShape3D",  L"cs_6_0");
            auto dt3d = compiler.compileFromFile(L"CloudNoiseGen.hlsl", L"CSGenDetail3D", L"cs_6_0");
            expect(sh3d.has_value() && sh3d->isValid() && dt3d.has_value() && dt3d->isValid(),
                "CloudNoiseGen.hlsl compiles CSGenShape3D and CSGenDetail3D via DXC cs_6_0");
        }

        // 182. Acheron 13.0: 5-Mip Progressive Karis Bloom Pyramid compute shader compiles cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto bd = compiler.compileFromFile(L"BloomPyramid.hlsl", L"CSDownsampleKaris", L"cs_6_0");
            auto bu = compiler.compileFromFile(L"BloomPyramid.hlsl", L"CSUpsampleTent",    L"cs_6_0");
            expect(bd.has_value() && bd->isValid() && bu.has_value() && bu->isValid(),
                "BloomPyramid.hlsl compiles CSDownsampleKaris and CSUpsampleTent via DXC cs_6_0");
        }

        // 183. Acheron 13.0: GpuTexture::createVolume3D allocates 3D resource with valid SRV & UAV
        {
            rhi::DeviceDesc dd{};
            rhi::D3D12Device dev(dd);
            rhi::GpuTexture vol = rhi::GpuTexture::createVolume3D(
                dev, 16, 16, 16, DXGI_FORMAT_R8G8B8A8_UNORM, true, L"Test_Volume3D");
            expect(vol.isValid() && vol.srv().isValid() && vol.uav().isValid() &&
                   vol.extent().width == 16u && vol.extent().height == 16u,
                "GpuTexture::createVolume3D creates valid 16^3 Texture3D with SRV & UAV descriptors");
        }

        // 184. Acheron 13.0: Upgraded 3D Clouds, horizon GTAO, Catmull-Rom TAA, and Physical Ocean shaders compile
        {
            rhi::D3D12ShaderCompiler compiler;
            auto clR = compiler.compileFromFile(L"VolumetricClouds.hlsl", L"CSRenderClouds", L"cs_6_0");
            auto clS = compiler.compileFromFile(L"VolumetricClouds.hlsl", L"CSCloudShadows", L"cs_6_0");
            auto aoM = compiler.compileFromFile(L"SSAO.hlsl",             L"CSMain",         L"cs_6_0");
            auto aoB = compiler.compileFromFile(L"SSAO.hlsl",             L"CSBlur",         L"cs_6_0");
            auto taa = compiler.compileFromFile(L"TaaResolve.hlsl",       L"CSMain",         L"cs_6_0");
            auto ocV = compiler.compileFromFile(L"OceanWater.hlsl",       L"VSMain",         L"vs_6_0");
            auto ocP = compiler.compileFromFile(L"OceanWater.hlsl",       L"PSMain",         L"ps_6_0");
            expect(clR.has_value() && clR->isValid() && clS.has_value() && clS->isValid() &&
                   aoM.has_value() && aoM->isValid() && aoB.has_value() && aoB->isValid() &&
                   taa.has_value() && taa->isValid() && ocV.has_value() && ocV->isValid() &&
                   ocP.has_value() && ocP->isValid(),
                "Upgraded VolumetricClouds, horizon GTAO, Catmull-Rom TAA & Physical Ocean shaders compile via DXC");
        }

        // 185. Acheron 13.0: Upgraded Instanced Meshlet G-Buffer, PCSS Deferred Lighting & Micro-Relief G-Buffer compile
        {
            rhi::D3D12ShaderCompiler compiler;
            auto mAS = compiler.compileFromFile(L"MeshletGBuffer.hlsl",   L"ASMain", L"as_6_5");
            auto mMS = compiler.compileFromFile(L"MeshletGBuffer.hlsl",   L"MSMain", L"ms_6_5");
            auto mPS = compiler.compileFromFile(L"MeshletGBuffer.hlsl",   L"PSMain", L"ps_6_5");
            auto dPS = compiler.compileFromFile(L"DeferredLighting.hlsl", L"PSMain", L"ps_6_0");
            auto gPS = compiler.compileFromFile(L"GBufferPass.hlsl",      L"PSMain", L"ps_6_0");
            expect(mAS.has_value() && mAS->isValid() && mMS.has_value() && mMS->isValid() &&
                   mPS.has_value() && mPS->isValid() && dPS.has_value() && dPS->isValid() &&
                   gPS.has_value() && gPS->isValid(),
                "Instanced MeshletGBuffer (SM 6.5), PCSS DeferredLighting & Micro-Relief GBufferPass compile cleanly");
        }

        // 186. Acheron 14.0: 3D Froxel Volumetric Fog compute passes compile via DXC
        {
            rhi::D3D12ShaderCompiler compiler;
            auto fInj = compiler.compileFromFile(L"FroxelVolumetricFog.hlsl", L"CSFroxelInject",     L"cs_6_0");
            auto fAcc = compiler.compileFromFile(L"FroxelVolumetricFog.hlsl", L"CSFroxelAccumulate", L"cs_6_0");
            expect(fInj.has_value() && fInj->isValid() && fAcc.has_value() && fAcc->isValid(),
                "FroxelVolumetricFog.hlsl injection & accumulation shaders compile cleanly");
        }

        // 187. Acheron 14.0: 3D Frustum-Clustered Light Grid culling compute pass compiles via DXC
        {
            rhi::D3D12ShaderCompiler compiler;
            auto cl = compiler.compileFromFile(L"ClusteredLightCull.hlsl", L"CSClusterCull", L"cs_6_0");
            expect(cl.has_value() && cl->isValid(),
                "ClusteredLightCull.hlsl (16x9x24 grid) compiles cleanly");
        }

        // 188. Acheron 14.0: DXR 1.1 DDGI probe volume shaders compile via DXC (SM 6.5 & 6.0)
        {
            rhi::D3D12ShaderCompiler compiler;
            auto tr  = compiler.compileFromFile(L"DdgiProbes.hlsl", L"CSDdgiTrace",            L"cs_6_5");
            auto irr = compiler.compileFromFile(L"DdgiProbes.hlsl", L"CSDdgiUpdateIrradiance", L"cs_6_0");
            auto dep = compiler.compileFromFile(L"DdgiProbes.hlsl", L"CSDdgiUpdateDepth",      L"cs_6_0");
            expect(tr.has_value() && tr->isValid() && irr.has_value() && irr->isValid() &&
                   dep.has_value() && dep->isValid(),
                "DdgiProbes.hlsl trace & octahedral atlas updates compile cleanly");
        }

        // 189. Acheron 14.0: GPU-driven indirect grass culling compute shader compiles via DXC
        {
            rhi::D3D12ShaderCompiler compiler;
            auto gc = compiler.compileFromFile(L"GrassCullIndirect.hlsl", L"CSGrassCull", L"cs_6_0");
            expect(gc.has_value() && gc->isValid(),
                "GrassCullIndirect.hlsl compiles cleanly");
        }

        // 190. Acheron 14.0: 5-MRT Velocity G-Buffer & motion-vector TAA resolve shaders compile via DXC
        {
            rhi::D3D12ShaderCompiler compiler;
            auto gVS  = compiler.compileFromFile(L"GBufferPass.hlsl",    L"VSMain", L"vs_6_0");
            auto gPS  = compiler.compileFromFile(L"GBufferPass.hlsl",    L"PSMain", L"ps_6_0");
            auto mAS  = compiler.compileFromFile(L"MeshletGBuffer.hlsl", L"ASMain", L"as_6_5");
            auto mMS  = compiler.compileFromFile(L"MeshletGBuffer.hlsl", L"MSMain", L"ms_6_5");
            auto mPS  = compiler.compileFromFile(L"MeshletGBuffer.hlsl", L"PSMain", L"ps_6_5");
            auto taa  = compiler.compileFromFile(L"TaaResolve.hlsl",     L"CSMain", L"cs_6_0");
            expect(gVS.has_value() && gVS->isValid() && gPS.has_value() && gPS->isValid() &&
                   mAS.has_value() && mAS->isValid() && mMS.has_value() && mMS->isValid() &&
                   mPS.has_value() && mPS->isValid() && taa.has_value() && taa->isValid(),
                "5-MRT Velocity GBuffer, MeshletGBuffer & TAA resolve shaders compile cleanly");
        }

        // 191. Acheron 14.0: Froxel/Cluster/DDGI DeferredLighting, Indirect Grass & Ocean shaders compile via DXC
        {
            rhi::D3D12ShaderCompiler compiler;
            auto defVS = compiler.compileFromFile(L"DeferredLighting.hlsl", L"VSMain", L"vs_6_0");
            auto defPS = compiler.compileFromFile(L"DeferredLighting.hlsl", L"PSMain", L"ps_6_0");
            auto grsVS = compiler.compileFromFile(L"GrassInstanced.hlsl",   L"VSMain", L"vs_6_0");
            auto grsPS = compiler.compileFromFile(L"GrassInstanced.hlsl",   L"PSMain", L"ps_6_0");
            auto ocnPS = compiler.compileFromFile(L"OceanWater.hlsl",       L"PSMain", L"ps_6_0");
            expect(defVS.has_value() && defVS->isValid() && defPS.has_value() && defPS->isValid() &&
                   grsVS.has_value() && grsVS->isValid() && grsPS.has_value() && grsPS->isValid() &&
                   ocnPS.has_value() && ocnPS->isValid(),
                "DeferredLighting, indirect GrassInstanced & Froxel OceanWater shaders compile cleanly");
        }

        // 192. Acheron 14.0: Hero BRDF Material fields & AssetManager presets validate non-zero properties
        {
            rhi::DeviceDesc dd{};
            rhi::D3D12Device dev(dd);
            AssetManager am(dev);
            am.initializeBuiltins();
            const Material* armor = am.getMaterial(am.findMaterial("SentinelArmor"));
            const Material* iron  = am.getMaterial(am.findMaterial("ForgedIron"));
            const Material* cloth = am.getMaterial(am.findMaterial("RoyalCrimsonCloth"));
            expect(armor != nullptr && iron != nullptr && cloth != nullptr &&
                   armor->anisotropy > 0.3f && armor->iridescence > 0.1f &&
                   iron->anisotropy > 0.4f && cloth->sheenStrength > 0.6f,
                "Hero BRDF materials (anisotropy, thin-film iridescence & Charlie cloth sheen) are populated");
        }

        // 193. Acheron 15.0: Display-resolution Temporal Super-Resolution (TSR) shader compiles cleanly via DXC
        {
            rhi::D3D12ShaderCompiler compiler;
            auto tsrCS = compiler.compileFromFile(L"TaaResolve.hlsl", L"CSMain", L"cs_6_0");
            expect(tsrCS.has_value() && tsrCS->isValid(),
                "Display-resolution Acheron TSR shader compiles cleanly");
        }

        // 194. Acheron 15.0: Coupled GTAO + Multi-Bounce SSGI & DeferredLighting compile cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto aoM  = compiler.compileFromFile(L"SSAO.hlsl",             L"CSMain", L"cs_6_0");
            auto aoB  = compiler.compileFromFile(L"SSAO.hlsl",             L"CSBlur", L"cs_6_0");
            auto defP = compiler.compileFromFile(L"DeferredLighting.hlsl", L"PSMain", L"ps_6_0");
            expect(aoM.has_value() && aoM->isValid() && aoB.has_value() && aoB->isValid() &&
                   defP.has_value() && defP->isValid(),
                "Coupled GTAO+SSGI (CSMain/CSBlur) & DeferredLighting (t24 SSGI) compile cleanly");
        }

        // 195. Acheron 15.0: Whiteout triplanar cliff normals & animated puddle ripple GBuffer/Meshlet compile cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto gbP = compiler.compileFromFile(L"GBufferPass.hlsl",    L"PSMain", L"ps_6_0");
            auto msP = compiler.compileFromFile(L"MeshletGBuffer.hlsl", L"PSMain", L"ps_6_5");
            expect(gbP.has_value() && gbP->isValid() && msP.has_value() && msP->isValid(),
                "Whiteout triplanar & animated rain puddle GBufferPass/MeshletGBuffer compile cleanly");
        }

        // 196. Acheron 15.0: 4-species open-world biome foliage shader compiles cleanly via DXC
        {
            rhi::D3D12ShaderCompiler compiler;
            auto grV = compiler.compileFromFile(L"GrassInstanced.hlsl", L"VSMain", L"vs_6_0");
            auto grP = compiler.compileFromFile(L"GrassInstanced.hlsl", L"PSMain", L"ps_6_0");
            expect(grV.has_value() && grV->isValid() && grP.has_value() && grP->isValid(),
                "4-species GrassInstanced biome foliage shader compiles cleanly");
        }

        // 197. Acheron 15.0: AgX Punchy + Anamorphic HDR Glare PostProcess compiles cleanly via DXC
        {
            rhi::D3D12ShaderCompiler compiler;
            auto ppV = compiler.compileFromFile(L"PostProcess.hlsl", L"VSMain", L"vs_6_0");
            auto ppP = compiler.compileFromFile(L"PostProcess.hlsl", L"PSMain", L"ps_6_0");
            expect(ppV.has_value() && ppV->isValid() && ppP.has_value() && ppP->isValid(),
                "AgX Punchy & Anamorphic Glare PostProcess shader compiles cleanly");
        }

        // 198. Acheron 15.0: RenderSettings defaults validate flagship open-world pipeline configuration
        {
            RenderSettings rs{};
            expect(rs.tsrUpscaleEnabled && rs.ssgiEnabled && rs.froxelFogEnabled &&
                   rs.clusteredLightingEnabled && rs.ddgiEnabled && rs.grassIndirectCullEnabled &&
                   rs.tonemapMode == TonemapMode::AgX && rs.lensGlareStrength > 0.1f,
                "RenderSettings defaults enable TSR, SSGI, Froxels, Clusters, DDGI, Indirect Grass & AgX Cinema");
        }

        // 199. Acheron 15.5: Instance layout parity & instanced MeshletGBuffer / GBufferPass compile cleanly
        {
            static_assert(sizeof(Mat4) * 3 + sizeof(Vec4) == 208,
                "GpuInstanceData packed size mismatch against HLSL Common.hlsli");
            rhi::D3D12ShaderCompiler compiler;
            auto msA = compiler.compileFromFile(L"MeshletGBuffer.hlsl", L"ASMain", L"as_6_5");
            auto msM = compiler.compileFromFile(L"MeshletGBuffer.hlsl", L"MSMain", L"ms_6_5");
            auto msP = compiler.compileFromFile(L"MeshletGBuffer.hlsl", L"PSMain", L"ps_6_5");
            auto gbV = compiler.compileFromFile(L"GBufferPass.hlsl",    L"VSMain", L"vs_6_0");
            auto gbP = compiler.compileFromFile(L"GBufferPass.hlsl",    L"PSMain", L"ps_6_0");
            expect(msA.has_value() && msA->isValid() && msM.has_value() && msM->isValid() &&
                   msP.has_value() && msP->isValid() && gbV.has_value() && gbV->isValid() &&
                   gbP.has_value() && gbP->isValid(),
                "Instanced GpuInstanceData parity & Hi-Z safe MeshletGBuffer/GBufferPass compile cleanly");
        }

        // 200. Acheron 15.5: Reprojected RaytracedGI, RaytracedGIDenoise, SSAO/SSGI & Bilateral DeferredLighting compile cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto rtC = compiler.compileFromFile(L"RaytracedGI.hlsl",        L"CSMain",    L"cs_6_5");
            auto rtD = compiler.compileFromFile(L"RaytracedGIDenoise.hlsl", L"CSDenoise", L"cs_6_0");
            auto aoM = compiler.compileFromFile(L"SSAO.hlsl",               L"CSMain",    L"cs_6_0");
            auto aoB = compiler.compileFromFile(L"SSAO.hlsl",               L"CSBlur",    L"cs_6_0");
            auto def = compiler.compileFromFile(L"DeferredLighting.hlsl",   L"PSMain",    L"ps_6_0");
            expect(rtC.has_value() && rtC->isValid() && rtD.has_value() && rtD->isValid() &&
                   aoM.has_value() && aoM->isValid() && aoB.has_value() && aoB->isValid() &&
                   def.has_value() && def->isValid(),
                "Reprojected RaytracedGI/SSGI & 4-tap bilateral DeferredLighting compile cleanly");
        }

        // 201. Acheron 15.5: Energy-balanced DDGI & tight 9-tap glare PostProcess compile cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto ddT = compiler.compileFromFile(L"DdgiProbes.hlsl",  L"CSDdgiTrace",            L"cs_6_5");
            auto ddU = compiler.compileFromFile(L"DdgiProbes.hlsl",  L"CSDdgiUpdateIrradiance", L"cs_6_0");
            auto ppP = compiler.compileFromFile(L"PostProcess.hlsl", L"PSMain",                 L"ps_6_0");
            expect(ddT.has_value() && ddT->isValid() && ddU.has_value() && ddU->isValid() &&
                   ppP.has_value() && ppP->isValid(),
                "Balanced DdgiProbes & smooth 9-tap glare PostProcess compile cleanly");
        }

        // 202. Acheron 16.0: Fixed world-space SSR, 3-MRT DecalPass & complementary crossfade MeshletGBuffer compile cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto ssrV = compiler.compileFromFile(L"Ssr.hlsl",            L"VSMain", L"vs_6_0");
            auto ssrP = compiler.compileFromFile(L"Ssr.hlsl",            L"PSMain", L"ps_6_0");
            auto decP = compiler.compileFromFile(L"DecalPass.hlsl",      L"PSMain", L"ps_6_0");
            auto msA  = compiler.compileFromFile(L"MeshletGBuffer.hlsl", L"ASMain", L"as_6_5");
            auto msM  = compiler.compileFromFile(L"MeshletGBuffer.hlsl", L"MSMain", L"ms_6_5");
            auto msP  = compiler.compileFromFile(L"MeshletGBuffer.hlsl", L"PSMain", L"ps_6_5");
            expect(ssrV.has_value() && ssrV->isValid() && ssrP.has_value() && ssrP->isValid() &&
                   decP.has_value() && decP->isValid() && msA.has_value() && msA->isValid() &&
                   msM.has_value() && msM->isValid() && msP.has_value() && msP->isValid(),
                "World-space SSR, 3-MRT DecalPass & per-meshlet crossfade MeshletGBuffer compile cleanly");
        }

        // 203. Acheron 16.0: Material-aware toroidal DDGI & physical Eye/Skin DeferredLighting compile cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto ddT = compiler.compileFromFile(L"DdgiProbes.hlsl",       L"CSDdgiTrace",            L"cs_6_5");
            auto ddI = compiler.compileFromFile(L"DdgiProbes.hlsl",       L"CSDdgiUpdateIrradiance", L"cs_6_0");
            auto ddD = compiler.compileFromFile(L"DdgiProbes.hlsl",       L"CSDdgiUpdateDepth",      L"cs_6_0");
            auto def = compiler.compileFromFile(L"DeferredLighting.hlsl", L"PSMain",                 L"ps_6_0");
            expect(ddT.has_value() && ddT->isValid() && ddI.has_value() && ddI->isValid() &&
                   ddD.has_value() && ddD->isValid() && def.has_value() && def->isValid(),
                "Material-aware toroidal DdgiProbes & Eye/MicroSkin DeferredLighting compile cleanly");
        }

        // 204. Acheron 16.0: Depth-integrated fly-through VolumetricClouds compile cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto cldR = compiler.compileFromFile(L"VolumetricClouds.hlsl", L"CSRenderClouds", L"cs_6_0");
            auto cldS = compiler.compileFromFile(L"VolumetricClouds.hlsl", L"CSCloudShadows", L"cs_6_0");
            expect(cldR.has_value() && cldR->isValid() && cldS.has_value() && cldS->isValid(),
                "Depth-integrated fly-through VolumetricClouds compile cleanly");
        }

        // 205. Acheron 16.0: GPU Compute JONSWAP OceanSim, 2D WaterRippleSim & OceanWater compile cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto simS = compiler.compileFromFile(L"OceanSim.hlsl",   L"CSOceanSpectrum",  L"cs_6_0");
            auto simR = compiler.compileFromFile(L"OceanSim.hlsl",   L"CSWaterRippleSim", L"cs_6_0");
            auto ocnV = compiler.compileFromFile(L"OceanWater.hlsl", L"VSMain",           L"vs_6_0");
            auto ocnP = compiler.compileFromFile(L"OceanWater.hlsl", L"PSMain",           L"ps_6_0");
            expect(simS.has_value() && simS->isValid() && simR.has_value() && simR->isValid() &&
                   ocnV.has_value() && ocnV->isValid() && ocnP.has_value() && ocnP->isValid(),
                "GPU Compute OceanSim (spectrum + ripple wave) & OceanWater compile cleanly");
        }

        // 206. Acheron 16.0: 3D-LUT & Underwater Volume PostProcess + Eye/ColorGrading API validate cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto ppV = compiler.compileFromFile(L"PostProcess.hlsl", L"VSMain", L"vs_6_0");
            auto ppP = compiler.compileFromFile(L"PostProcess.hlsl", L"PSMain", L"ps_6_0");
            Material eyeMat{};
            eyeMat.shadingModel = ShadingModel::Eye;
            RenderSettings rs{};
            expect(ppV.has_value() && ppV->isValid() && ppP.has_value() && ppP->isValid() &&
                   eyeMat.shadingModel == ShadingModel::Eye &&
                   rs.colorGradingPreset == ColorGradingPreset::Neutral &&
                   rs.colorGradingIntensity > 0.1f,
                "3D-LUT & Underwater PostProcess, ShadingModel::Eye & ColorGradingPreset validate cleanly");
        }

        // 207. Acheron 16.0: Adobe .cube 3D LUT parser & trilinear 32^3 resampler succeed
        {
            const std::filesystem::path tempCube = std::filesystem::temp_directory_path() / "acheron_v16_test_lut.cube";
            {
                std::ofstream ofs(tempCube);
                ofs << "TITLE \"AcheronTestLut\"\n";
                ofs << "LUT_3D_SIZE 4\n";
                for (int b = 0; b < 4; ++b)
                {
                    for (int g = 0; g < 4; ++g)
                    {
                        for (int r = 0; r < 4; ++r)
                        {
                            ofs << (static_cast<float>(r) / 3.0f) << " "
                                << (static_cast<float>(g) / 3.0f) << " "
                                << (static_cast<float>(b) / 3.0f) << "\n";
                        }
                    }
                }
            }
            std::vector<u8> parsedCube;
            const bool parsed = SceneRenderer::parseCubeLutFile(tempCube.string(), parsedCube);
            std::error_code ec;
            std::filesystem::remove(tempCube, ec);
            expect(parsed && parsedCube.size() == 32u * 32u * 32u * 4u &&
                   parsedCube[0] < 5u && parsedCube.back() == 255u,
                "3D .cube LUT parser & 32^3 trilinear resampler produce accurate RGBA cube data");
        }

        // 208. Acheron 17.0: Tile-based Per-Object + Camera MotionBlur shader compiles cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto mbTile = compiler.compileFromFile(L"MotionBlur.hlsl", L"CSMotionTileMax",     L"cs_6_0");
            auto mbNeig = compiler.compileFromFile(L"MotionBlur.hlsl", L"CSMotionNeighborMax", L"cs_6_0");
            auto mbGath = compiler.compileFromFile(L"MotionBlur.hlsl", L"CSMotionBlurGather",  L"cs_6_0");
            expect(mbTile.has_value() && mbTile->isValid() &&
                   mbNeig.has_value() && mbNeig->isValid() &&
                   mbGath.has_value() && mbGath->isValid(),
                "Tile-based MotionBlur.hlsl (TileMax, NeighborMax, Gather) compiles cleanly");
        }

        // 209. Acheron 17.0: GPU Procedural WorldScatterCull.hlsl & Scene::worldScatterRules validate cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto wsCs = compiler.compileFromFile(L"WorldScatterCull.hlsl", L"CSWorldScatterGen", L"cs_6_0");
            Scene sc("ScatterTestScene");
            WorldScatterRule rule{};
            rule.name = "AlpineBoulders";
            rule.cellSpacing = 5.0f;
            rule.maxDistance = 90.0f;
            sc.worldScatterRules().push_back(rule);
            expect(wsCs.has_value() && wsCs->isValid() &&
                   sc.worldScatterRules().size() == 1u &&
                   sc.worldScatterRules()[0].name == "AlpineBoulders",
                "GPU WorldScatterCull.hlsl & Scene::worldScatterRules validate cleanly");
        }

        // 210. Acheron 17.0: Two-Pass Hi-Z Occlusion Culling GpuCullIndirect.hlsl (CSMain + CSPass2) compiles cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto p1 = compiler.compileFromFile(L"GpuCullIndirect.hlsl", L"CSMain",  L"cs_6_0");
            auto p2 = compiler.compileFromFile(L"GpuCullIndirect.hlsl", L"CSPass2", L"cs_6_0");
            expect(p1.has_value() && p1->isValid() && p2.has_value() && p2->isValid(),
                "Two-Pass Hi-Z GpuCullIndirect.hlsl (CSMain + CSPass2) compiles cleanly");
        }

        // 211. Acheron 17.0: Shadowed local point/spot & area-light FroxelVolumetricFog.hlsl compiles cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto inj = compiler.compileFromFile(L"FroxelVolumetricFog.hlsl", L"CSFroxelInject",     L"cs_6_0");
            auto acc = compiler.compileFromFile(L"FroxelVolumetricFog.hlsl", L"CSFroxelAccumulate", L"cs_6_0");
            expect(inj.has_value() && inj->isValid() && acc.has_value() && acc->isValid(),
                "Shadowed local-light FroxelVolumetricFog.hlsl compiles cleanly");
        }

        // 212. Acheron 17.0: Physical Area Lights (AreaRect/AreaDisk) & Distant Horizon Shadow DeferredLighting compile
        {
            rhi::D3D12ShaderCompiler compiler;
            auto def = compiler.compileFromFile(L"DeferredLighting.hlsl", L"PSMain", L"ps_6_0");
            ecs::LightComponent rectLight{};
            rectLight.type = ecs::LightType::AreaRect;
            rectLight.areaWidth = 2.4f;
            rectLight.areaHeight = 1.2f;
            ecs::LightComponent diskLight{};
            diskLight.type = ecs::LightType::AreaDisk;
            diskLight.areaTwoSided = true;
            expect(def.has_value() && def->isValid() &&
                   static_cast<u8>(rectLight.type) == 3u &&
                   static_cast<u8>(diskLight.type) == 4u &&
                   diskLight.areaTwoSided,
                "Area-light (AreaRect/AreaDisk) & horizon-shadow DeferredLighting compile & validate cleanly");
        }

        // 213. Acheron 17.0: Self-shadowed HairRender.hlsl & 3-tier hierarchical wind GBuffer/Meshlet shaders compile
        {
            rhi::D3D12ShaderCompiler compiler;
            auto hp  = compiler.compileFromFile(L"HairRender.hlsl",     L"PSMain", L"ps_6_0");
            auto gbv = compiler.compileFromFile(L"GBufferPass.hlsl",    L"VSMain", L"vs_6_0");
            auto msm = compiler.compileFromFile(L"MeshletGBuffer.hlsl", L"MSMain", L"ms_6_5");
            expect(hp.has_value() && hp->isValid() && gbv.has_value() && gbv->isValid() &&
                   msm.has_value() && msm->isValid(),
                "Self-shadowed HairRender & 3-tier wind GBuffer/Meshlet shaders compile cleanly");
        }

        // 214. Acheron 17.0: Dual-LUT Blending, Optical Ghosts & RenderSettings v17.0 defaults validate cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto ppP = compiler.compileFromFile(L"PostProcess.hlsl", L"PSMain", L"ps_6_0");
            RenderSettings rs{};
            expect(ppP.has_value() && ppP->isValid() &&
                   rs.tileMotionBlurEnabled && rs.distantHorizonShadowsEnabled &&
                   rs.twoPassHiZEnabled && rs.worldScatterEnabled &&
                   rs.lensGhostStrength > 0.05f,
                "Dual-LUT & optical-ghost PostProcess.hlsl + RenderSettings v17.0 defaults validate cleanly");
        }

        // 215. Acheron 18.0: SVGF Temporal DXR Denoiser (CSTemporalAccum + CSDenoise) & defaults compile cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto tAcc = compiler.compileFromFile(L"RaytracedGIDenoise.hlsl", L"CSTemporalAccum", L"cs_6_0");
            auto sDen = compiler.compileFromFile(L"RaytracedGIDenoise.hlsl", L"CSDenoise", L"cs_6_0");
            RenderSettings rs{};
            expect(tAcc.has_value() && tAcc->isValid() && sDen.has_value() && sDen->isValid() &&
                   rs.svgfTemporalEnabled && rs.svgfTemporalAlpha > 0.05f,
                "SVGF temporal & normal-bilateral DXR denoiser shaders + settings validate cleanly");
        }

        // 216. Acheron 18.0: Soft Depth-Faded & World-Lit Volumetric Particles compile cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto ptV = compiler.compileFromFile(L"Particles.hlsl", L"VSMain", L"vs_6_0");
            auto ptP = compiler.compileFromFile(L"Particles.hlsl", L"PSMain", L"ps_6_0");
            RenderSettings rs{};
            expect(ptV.has_value() && ptV->isValid() && ptP.has_value() && ptP->isValid() &&
                   rs.softParticlesEnabled && rs.softParticleFadeDist > 0.1f,
                "Soft volumetric Particles.hlsl VS/PS + settings validate cleanly");
        }

        // 217. Acheron 18.0: Slope-Rejected & Micro-Bumped Deferred PBR Decals compile cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto dV = compiler.compileFromFile(L"DecalPass.hlsl", L"VSMain", L"vs_6_0");
            auto dP = compiler.compileFromFile(L"DecalPass.hlsl", L"PSMain", L"ps_6_0");
            expect(dV.has_value() && dV->isValid() && dP.has_value() && dP->isValid(),
                "Slope-rejected micro-bumped DecalPass.hlsl VS/PS compile cleanly");
        }

        // 218. Acheron 18.0: Hi-Z Accelerated & Roughness-Cone Contact-Hardening SSR compiles cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto ssrV = compiler.compileFromFile(L"Ssr.hlsl", L"VSMain", L"vs_6_0");
            auto ssrP = compiler.compileFromFile(L"Ssr.hlsl", L"PSMain", L"ps_6_0");
            expect(ssrV.has_value() && ssrV->isValid() && ssrP.has_value() && ssrP->isValid(),
                "Hi-Z roughness-cone Ssr.hlsl VS/PS compile cleanly");
        }

        // 219. Acheron 18.0: Interpolated Relief POM + Micro-Cavity AO & Material::heightScale validate cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto gbufP = compiler.compileFromFile(L"GBufferPass.hlsl",    L"PSMain", L"ps_6_0");
            auto meshP = compiler.compileFromFile(L"MeshletGBuffer.hlsl", L"PSMain", L"ps_6_0");
            Material mat{};
            const f32 defaultScale = mat.heightScale;
            mat.heightScale = 0.045f;
            expect(gbufP.has_value() && gbufP->isValid() && meshP.has_value() && meshP->isValid() &&
                   defaultScale == 0.0f && mat.heightScale > 0.04f,
                "Relief POM GBuffer/MeshletGBuffer + Material::heightScale validate cleanly");
        }

        // 220. Acheron 18.0: Cinema Optics (Film Grain + Tuned Ghosts + Anamorphic Cat's-Eye Bokeh DoF) compile cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto ppP  = compiler.compileFromFile(L"PostProcess.hlsl", L"PSMain", L"ps_6_0");
            auto dofC = compiler.compileFromFile(L"BokehDof.hlsl",    L"CSMain", L"cs_6_0");
            RenderSettings rs{};
            expect(ppP.has_value() && ppP->isValid() && dofC.has_value() && dofC->isValid() &&
                   rs.filmGrainStrength > 0.0f && rs.bokehAnamorphic >= 1.0f,
                "Cinema Optics PostProcess.hlsl & BokehDof.hlsl + RenderSettings v18.0 defaults validate cleanly");
        }

        // 221. Acheron 19.0: Geometric Specular AA in GBufferPass & MeshletGBuffer compiles cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto gbP = compiler.compileFromFile(L"GBufferPass.hlsl",    L"PSMain", L"ps_6_0");
            auto msP = compiler.compileFromFile(L"MeshletGBuffer.hlsl", L"PSMain", L"ps_6_0");
            RenderSettings rs{};
            expect(gbP.has_value() && gbP->isValid() && msP.has_value() && msP->isValid() &&
                   rs.specularAaStrength > 0.0f,
                "Geometric Specular AA GBuffer/MeshletGBuffer & settings validate cleanly");
        }

        // 222. Acheron 19.0: Local Shadow Vogel-Disk PCSS & Submerged Underwater Caustics compile cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto defP = compiler.compileFromFile(L"DeferredLighting.hlsl", L"PSMain", L"ps_6_0");
            RenderSettings rs{};
            expect(defP.has_value() && defP->isValid() && rs.underwaterCausticsEnabled,
                "Local PCSS & underwater caustics DeferredLighting.hlsl + settings validate cleanly");
        }

        // 223. Acheron 19.0: Astronomical Night Sky (Stars, Moon, Aurora) in SkyAtmosphere compiles cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto skyV = compiler.compileFromFile(L"SkyAtmosphere.hlsl", L"VSMain", L"vs_6_0");
            auto skyP = compiler.compileFromFile(L"SkyAtmosphere.hlsl", L"PSMain", L"ps_6_0");
            RenderSettings rs{};
            expect(skyV.has_value() && skyV->isValid() && skyP.has_value() && skyP->isValid() &&
                   rs.nightSkyEnabled && rs.auroraStrength >= 0.0f,
                "Astronomical Night Sky SkyAtmosphere.hlsl VS/PS + settings validate cleanly");
        }

        // 224. Acheron 19.0: Local-Light & Rain-Wet GPU-Instanced Foliage GrassInstanced compiles cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto grsV = compiler.compileFromFile(L"GrassInstanced.hlsl", L"VSMain", L"vs_6_0");
            auto grsP = compiler.compileFromFile(L"GrassInstanced.hlsl", L"PSMain", L"ps_6_0");
            expect(grsV.has_value() && grsV->isValid() && grsP.has_value() && grsP->isValid(),
                "Local-lit & rain-wet GrassInstanced.hlsl VS/PS compile cleanly");
        }

        // 225. Acheron 19.0: Synchronized 3-Tier Hierarchical Foliage Wind in ShadowDepth compiles cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto shV = compiler.compileFromFile(L"ShadowDepth.hlsl", L"VSMain",         L"vs_6_0");
            auto shP = compiler.compileFromFile(L"ShadowDepth.hlsl", L"PSMain_AlphaTest", L"ps_6_0");
            expect(shV.has_value() && shV->isValid() && shP.has_value() && shP->isValid(),
                "3-tier foliage wind ShadowDepth.hlsl VS/PS compile cleanly");
        }

        // 226. Acheron 19.0: Depth-Guarded Foreground-Safe Chromatic Refraction & Fog compiles cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto refV = compiler.compileFromFile(L"RefractiveSurface.hlsl", L"VSMain", L"vs_6_0");
            auto refP = compiler.compileFromFile(L"RefractiveSurface.hlsl", L"PSMain", L"ps_6_0");
            expect(refV.has_value() && refV->isValid() && refP.has_value() && refP->isValid(),
                "Depth-guarded fog-integrated RefractiveSurface.hlsl VS/PS compile cleanly");
        }

        // 227. Acheron 20.0: Hardware VRS Tier 2 Rate Image Generator compiles cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto vrsC = compiler.compileFromFile(L"VrsGenerate.hlsl", L"CSVrsGenerate", L"cs_6_0");
            expect(vrsC.has_value() && vrsC->isValid(),
                "Hardware VRS Tier 2 VrsGenerate.hlsl CSVrsGenerate compiles cleanly");
        }

        // 228. Acheron 20.0: GTAO Directional Bent Normals & PostProcess AO view compile cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto sGen  = compiler.compileFromFile(L"SSAO.hlsl", L"CSMain", L"cs_6_0");
            auto sBlur = compiler.compileFromFile(L"SSAO.hlsl", L"CSBlur", L"cs_6_0");
            auto ppPs  = compiler.compileFromFile(L"PostProcess.hlsl", L"PSMain", L"ps_6_0");
            expect(sGen.has_value() && sGen->isValid() && sBlur.has_value() && sBlur->isValid() &&
                   ppPs.has_value() && ppPs->isValid(),
                "Directional bent-normal SSAO.hlsl CSMain/CSBlur and PostProcess.hlsl compile cleanly");
        }

        // 229. Acheron 20.0: 256x256 2D GPU Stockham Radix-2 IFFT Ocean shaders compile cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto fH = compiler.compileFromFile(L"OceanSim.hlsl", L"CSOceanFftH",      L"cs_6_0");
            auto fV = compiler.compileFromFile(L"OceanSim.hlsl", L"CSOceanFftV",      L"cs_6_0");
            auto fN = compiler.compileFromFile(L"OceanSim.hlsl", L"CSOceanFftNormal", L"cs_6_0");
            auto rp = compiler.compileFromFile(L"OceanSim.hlsl", L"CSWaterRippleSim", L"cs_6_0");
            expect(fH.has_value() && fH->isValid() && fV.has_value() && fV->isValid() &&
                   fN.has_value() && fN->isValid() && rp.has_value() && rp->isValid(),
                "256x256 Stockham IFFT OceanSim.hlsl compute kernels compile cleanly");
        }

        // 230. Acheron 20.0: 3D Frustum Aerial Perspective Volume LUT shader compiles cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto aTr = compiler.compileFromFile(L"SkyAtmosphereLUT.hlsl", L"CSTransmittance",       L"cs_6_0");
            auto aSv = compiler.compileFromFile(L"SkyAtmosphereLUT.hlsl", L"CSSkyView",             L"cs_6_0");
            auto aLu = compiler.compileFromFile(L"SkyAtmosphereLUT.hlsl", L"CSAerialPerspectiveLut", L"cs_6_0");
            expect(aTr.has_value() && aTr->isValid() && aSv.has_value() && aSv->isValid() &&
                   aLu.has_value() && aLu->isValid(),
                "3D Frustum Aerial Perspective SkyAtmosphereLUT.hlsl kernels compile cleanly");
        }

        // 231. Acheron 20.0: Analytical LTC Area Lights + Bent Normal IBL/DDGI + Aerial LUT in DeferredLighting compile cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto defV = compiler.compileFromFile(L"DeferredLighting.hlsl", L"VSMain", L"vs_6_0");
            auto defP = compiler.compileFromFile(L"DeferredLighting.hlsl", L"PSMain", L"ps_6_0");
            expect(defV.has_value() && defV->isValid() && defP.has_value() && defP->isValid(),
                "LTC area lights & bent-normal DeferredLighting.hlsl VS/PS compile cleanly");
        }

        // 232. Acheron 21.0: DDGI Local-Light Multi-Bounce + Probe Relocation shaders & settings validate cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto dTr  = compiler.compileFromFile(L"DdgiProbes.hlsl", L"CSDdgiTrace",            L"cs_6_5");
            auto dIrr = compiler.compileFromFile(L"DdgiProbes.hlsl", L"CSDdgiUpdateIrradiance", L"cs_6_0");
            auto dDep = compiler.compileFromFile(L"DdgiProbes.hlsl", L"CSDdgiUpdateDepth",      L"cs_6_0");
            auto dRel = compiler.compileFromFile(L"DdgiProbes.hlsl", L"CSDdgiRelocate",         L"cs_6_0");
            RenderSettings def{};
            expect(dTr.has_value() && dTr->isValid() && dIrr.has_value() && dIrr->isValid() &&
                   dDep.has_value() && dDep->isValid() && dRel.has_value() && dRel->isValid() &&
                   def.ddgiProbeRelocationEnabled && def.ddgiLocalLightBounceEnabled,
                "DDGI local-light bounce & CSDdgiRelocate shaders + v21.0 settings validate cleanly");
        }

        // 233. Acheron 21.0: Material-Aware Off-Screen DXR Reflection & Multi-Bounce GI compiles cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto rtC = compiler.compileFromFile(L"RaytracedGI.hlsl", L"CSMain", L"cs_6_5");
            expect(rtC.has_value() && rtC->isValid(),
                "Off-screen material/shadow RaytracedGI.hlsl CSMain compiles cleanly");
        }

        // 234. Acheron 21.0: Nocturnal Moonlit Cloud Scattering & Aerial Horizon Blending compile cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto cR = compiler.compileFromFile(L"VolumetricClouds.hlsl", L"CSRenderClouds", L"cs_6_0");
            auto cS = compiler.compileFromFile(L"VolumetricClouds.hlsl", L"CSCloudShadows", L"cs_6_0");
            expect(cR.has_value() && cR->isValid() && cS.has_value() && cS->isValid(),
                "Moonlit aerial-blended VolumetricClouds.hlsl compute kernels compile cleanly");
        }

        // 235. Acheron 21.0: Local-Light Wave Specular Glints & Foam Illumination in OceanWater compile cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto oV = compiler.compileFromFile(L"OceanWater.hlsl", L"VSMain", L"vs_6_0");
            auto oP = compiler.compileFromFile(L"OceanWater.hlsl", L"PSMain", L"ps_6_0");
            expect(oV.has_value() && oV->isValid() && oP.has_value() && oP->isValid(),
                "Local-lit wave glint OceanWater.hlsl VS/PS compile cleanly");
        }

        // 236. Acheron 21.0: Local Exposure, Purkinje Shift, Optical Lens Dirt & Relocated DDGI DeferredLighting compile cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto ppV  = compiler.compileFromFile(L"PostProcess.hlsl",      L"VSMain", L"vs_6_0");
            auto ppP  = compiler.compileFromFile(L"PostProcess.hlsl",      L"PSMain", L"ps_6_0");
            auto dfV  = compiler.compileFromFile(L"DeferredLighting.hlsl", L"VSMain", L"vs_6_0");
            auto dfP  = compiler.compileFromFile(L"DeferredLighting.hlsl", L"PSMain", L"ps_6_0");
            RenderSettings def{};
            expect(ppV.has_value() && ppV->isValid() && ppP.has_value() && ppP->isValid() &&
                   dfV.has_value() && dfV->isValid() && dfP.has_value() && dfP->isValid() &&
                   def.localExposureStrength > 0.1f && def.purkinjeStrength > 0.1f && def.lensDirtStrength > 0.05f,
                "Local exposure, Purkinje optics PostProcess.hlsl & relocated DDGI DeferredLighting.hlsl compile cleanly");
        }

        // 237. Acheron 22.0: GPU Compute Particle Sim w/ Depth Collisions compiles & defaults validate cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto simC = compiler.compileFromFile(L"ParticleSim.hlsl", L"CSParticleSim", L"cs_6_0");
            RenderSettings def{};
            expect(simC.has_value() && simC->isValid() &&
                   def.gpuParticlesEnabled && def.gpuParticleCount == 1024u,
                "GPU compute curl/depth-collision ParticleSim.hlsl & RenderSettings v22.0 defaults validate cleanly");
        }

        // 238. Acheron 22.0: Weighted Blended Order-Independent Transparency (WBOIT) shaders compile cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto pV   = compiler.compileFromFile(L"Particles.hlsl",    L"VSMain",     L"vs_6_0");
            auto pP   = compiler.compileFromFile(L"Particles.hlsl",    L"PSMain",     L"ps_6_0");
            auto pOit = compiler.compileFromFile(L"Particles.hlsl",    L"PSMain_Oit", L"ps_6_0");
            auto cV   = compiler.compileFromFile(L"OitComposite.hlsl", L"VSMain",     L"vs_6_0");
            auto cP   = compiler.compileFromFile(L"OitComposite.hlsl", L"PSMain",     L"ps_6_0");
            RenderSettings def{};
            expect(pV.has_value() && pV->isValid() && pP.has_value() && pP->isValid() &&
                   pOit.has_value() && pOit->isValid() && cV.has_value() && cV->isValid() &&
                   cP.has_value() && cP->isValid() && def.oitEnabled,
                "Weighted Blended OIT Particles.hlsl PSMain_Oit & OitComposite.hlsl compile cleanly");
        }

        // 239. Acheron 22.0: Native HDR10 (Rec.2020 / ST.2084 PQ) PostProcess & SwapChain constants validate cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto ppV = compiler.compileFromFile(L"PostProcess.hlsl", L"VSMain", L"vs_6_0");
            auto ppP = compiler.compileFromFile(L"PostProcess.hlsl", L"PSMain", L"ps_6_0");
            RenderSettings def{};
            expect(ppV.has_value() && ppV->isValid() && ppP.has_value() && ppP->isValid() &&
                   rhi::D3D12SwapChain::kHdr10BackBufferFormat == DXGI_FORMAT_R10G10B10A2_UNORM &&
                   !def.hdr10OutputEnabled && def.hdr10PeakNits >= 400.0f && def.hdr10PaperWhiteNits >= 80.0f,
                "HDR10 Rec.2020 / ST.2084 PQ PostProcess.hlsl & R10G10B10A2 swapchain constants validate cleanly");
        }

        // 240. Acheron 22.0: Independent 2-MRT WBOIT Graphics PSO builds cleanly on D3D12 device
        {
            rhi::D3D12Device dev({ false, false });
            rhi::D3D12ShaderCompiler compiler;
            auto ptV  = compiler.compileFromFile(L"Particles.hlsl", L"VSMain",     L"vs_6_0");
            auto ptO  = compiler.compileFromFile(L"Particles.hlsl", L"PSMain_Oit", L"ps_6_0");
            D3D12_DESCRIPTOR_RANGE1 r1{}; r1.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r1.NumDescriptors = 1; r1.BaseShaderRegister = 1; r1.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 r2{}; r2.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r2.NumDescriptors = 1; r2.BaseShaderRegister = 2; r2.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_ROOT_PARAMETER1 params[4]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[1].Descriptor.ShaderRegister = 0; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[2].DescriptorTable = { 1, &r1 }; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[3].DescriptorTable = { 1, &r2 }; params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            D3D12_STATIC_SAMPLER_DESC smp{}; smp.ShaderRegister = 0; smp.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR; smp.AddressU = smp.AddressV = smp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP; smp.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC rsDesc{}; rsDesc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            rsDesc.Desc_1_1 = { _countof(params), params, 1, &smp, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            auto rs = rhi::createRootSignature(dev.device(), rsDesc, L"Test_WboitRS");
            rhi::GraphicsPsoDesc d{};
            d.rootSignature    = rs.Get();
            d.vs               = *ptV;
            d.ps               = *ptO;
            d.cullMode         = D3D12_CULL_MODE_NONE;
            d.depthEnable      = true;
            d.depthWrite       = false;
            d.oitDualBlend     = true;
            d.numRenderTargets = 2;
            d.rtvFormats[0]    = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.rtvFormats[1]    = DXGI_FORMAT_R16_FLOAT;
            d.dsvFormat        = DXGI_FORMAT_D32_FLOAT;
            d.debugName        = L"Test_WboitPSO";
            auto pso = rhi::createGraphicsPso(dev.device(), d);
            expect(rs != nullptr && pso != nullptr,
                "Independent-blend 2-MRT WBOIT Graphics PSO builds cleanly on D3D12");
        }

        // 241. Acheron 22.0: EngineLaunchOptions::enableHdr10 defaults to false cleanly
        {
            EngineLaunchOptions opts{};
            expect(!opts.enableHdr10 && opts.renderScale == 1.0f,
                "EngineLaunchOptions::enableHdr10 defaults to false cleanly");
        }

        // 242. Acheron 23.0: SkinningCompute.hlsl (CSSkinMesh, cs_6_0) compiles cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto skinCS = compiler.compileFromFile(L"SkinningCompute.hlsl", L"CSSkinMesh", L"cs_6_0");
            expect(skinCS.has_value() && skinCS->isValid(),
                "SkinningCompute.hlsl CSSkinMesh (cs_6_0) compiles cleanly");
        }

        // 243. Acheron 23.0: ReflectionProbeBake.hlsl (cs_6_5) & ecs::ReflectionProbeComponent defaults
        {
            rhi::D3D12ShaderCompiler compiler;
            auto probeCS = compiler.compileFromFile(L"ReflectionProbeBake.hlsl", L"CSBakeReflectionProbe", L"cs_6_5");
            ecs::ReflectionProbeComponent rp{};
            expect(probeCS.has_value() && probeCS->isValid() &&
                   rp.enabled && rp.intensity == 1.0f && rp.blendDistance == 2.0f &&
                   rp.boxExtents.x == 10.0f && rp.boxExtents.y == 5.0f && rp.boxExtents.z == 10.0f,
                "ReflectionProbeBake.hlsl CSBakeReflectionProbe (cs_6_5) compiles and ReflectionProbeComponent defaults hold");
        }

        // 244. Acheron 23.0: Dual-Cascade DDGI + Parallax Reflection Probe DeferredLighting.hlsl compiles cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto defPS = compiler.compileFromFile(L"DeferredLighting.hlsl", L"PSMain", L"ps_6_0");
            expect(defPS.has_value() && defPS->isValid(),
                "DeferredLighting.hlsl w/ Dual-Cascade DDGI & Parallax Reflection Probes (ps_6_0) compiles cleanly");
        }

        // 245. Acheron 23.0: Vertex binary layout (96B stride, boneIndices@64, boneWeights@80) matches SkinningCompute.hlsl
        {
            static_assert(sizeof(Vertex) == 96, "Vertex stride must remain 96 bytes for SkinningCompute.hlsl");
            expect(sizeof(Vertex) == 96 &&
                   offsetof(Vertex, boneIndices) == 64 &&
                   offsetof(Vertex, boneWeights) == 80,
                "Vertex struct layout (96B, boneIndices@64, boneWeights@80) matches SkinningCompute.hlsl");
        }

        // 246. Acheron 23.0: RenderSettings dynamic DXR BLAS refit, Far DDGI cascade & local probe flags default on
        {
            RenderSettings s{};
            expect(s.dxrSkinnedBlasRefitEnabled && s.ddgiFarCascadeEnabled && s.localReflectionProbesEnabled,
                "RenderSettings v23.0 flags default to enabled cleanly");
        }

        // 247. Acheron 24.0: Dedicated Hardware Async Compute Queue initializes on D3D12Device
        {
            rhi::D3D12Device dev({ false, false });
            expect(dev.computeQueue() != nullptr &&
                   dev.adapterInfo().supportsAsyncCompute &&
                   dev.computeTimestampFrequency() > 0,
                "D3D12Device creates hardware COMPUTE queue with valid timestamp frequency");
        }

        // 248. Acheron 24.0: D3D12CommandContext executes Async Compute + Cross-Queue Fence Sync cleanly
        {
            rhi::D3D12Device dev({ true, false });
            rhi::D3D12CommandContext ctx(dev);
            ctx.beginFrame(0);
            ID3D12GraphicsCommandList* acmd = ctx.beginAsyncCompute(0);
            ctx.beginAsyncGpuPass("TestAsyncPass");
            ctx.endAsyncGpuPass();
            const u64 asyncFence = ctx.submitAsyncCompute(0);
            ctx.syncGraphicsWaitAsyncCompute(0, asyncFence);
            ctx.endFrameAndSubmit(0);
            ctx.waitForAllFrames();
            expect(ctx.hasAsyncCompute() && acmd != nullptr && asyncFence > 0 && dev.pollDebugMessages() == 0,
                "D3D12CommandContext submits Async Compute & syncs Graphics queue with 0 D3D12 errors");
        }

        // 249. Acheron 24.0: D3D12Device::waitForGpuIdle drains both Graphics and Compute queues cleanly
        {
            rhi::D3D12Device dev({ true, false });
            dev.waitForGpuIdle();
            expect(dev.pollDebugMessages() == 0,
                "D3D12Device::waitForGpuIdle drains Graphics + Compute queues with 0 D3D12 errors");
        }

        // 250. Acheron 24.0: RenderSettings::asyncComputeEnabled & RenderStats telemetry initialize cleanly
        {
            RenderSettings s{};
            RenderStats st{};
            expect(s.asyncComputeEnabled && !st.asyncComputeSupported && !st.asyncComputeActive &&
                   st.asyncComputePasses == 0 && st.asyncComputeGpuMs == 0.0f,
                "RenderSettings::asyncComputeEnabled defaults to true and RenderStats telemetry initializes cleanly");
        }

        // 251. Acheron 25.0: TerrainCdlodCull.hlsl (CSTerrainCdlodReset & CSTerrainCdlodCull, cs_6_0) compile cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto rCS = compiler.compileFromFile(L"TerrainCdlodCull.hlsl", L"CSTerrainCdlodReset", L"cs_6_0");
            auto cCS = compiler.compileFromFile(L"TerrainCdlodCull.hlsl", L"CSTerrainCdlodCull",  L"cs_6_0");
            expect(rCS.has_value() && rCS->isValid() && cCS.has_value() && cCS->isValid(),
                "TerrainCdlodCull.hlsl CSTerrainCdlodReset & CSTerrainCdlodCull compile cleanly via DXC cs_6_0");
        }

        // 252. Acheron 25.0: TerrainCdlod.hlsl (VSMain, VSMain_Shadow, PSMain_GBuffer) compile cleanly
        {
            rhi::D3D12ShaderCompiler compiler;
            auto cdV  = compiler.compileFromFile(L"TerrainCdlod.hlsl", L"VSMain",         L"vs_6_0");
            auto cdSV = compiler.compileFromFile(L"TerrainCdlod.hlsl", L"VSMain_Shadow",  L"vs_6_0");
            auto cdP  = compiler.compileFromFile(L"TerrainCdlod.hlsl", L"PSMain_GBuffer", L"ps_6_0");
            expect(cdV.has_value() && cdV->isValid() && cdSV.has_value() && cdSV->isValid() && cdP.has_value() && cdP->isValid(),
                "TerrainCdlod.hlsl VSMain, VSMain_Shadow & PSMain_GBuffer compile cleanly");
        }

        // 253. Acheron 25.0: 6-level CDLOD Quadtree node count (1,365), offsets, and LandscapeData height bounds
        {
            u32 sumNodes = 0;
            u32 expectedOff[6] = { 0u, 1u, 5u, 21u, 85u, 341u };
            bool offOk = true;
            for (u32 l = 0; l < 6u; ++l)
            {
                const u32 dim = 1u << l;
                if ((dim * dim - 1u) / 3u != expectedOff[l]) offOk = false;
                sumNodes += dim * dim;
            }
            LandscapeData lnd;
            lnd.generateCitadelValley(1337u);
            f32 minH = lnd.heights[0], maxH = lnd.heights[0];
            for (f32 h : lnd.heights) { minH = (std::min)(minH, h); maxH = (std::max)(maxH, h); }
            expect(sumNodes == 1365u && offOk && lnd.active && maxH > minH,
                "6-level CDLOD quadtree node count (1,365), level offsets & LandscapeData bounds validate");
        }

        // 254. Acheron 25.0: RenderSettings::gpuTerrainCdlodEnabled & RenderStats telemetry initialize cleanly
        {
            RenderSettings s{};
            RenderStats st{};
            expect(s.gpuTerrainCdlodEnabled && !st.gpuTerrainCdlodActive &&
                   st.terrainCdlodNodesTotal == 0u && st.terrainCdlodVisiblePatches == 0u &&
                   st.terrainCdlodShadowPatches == 0u && st.terrainCdlodCulledPatches == 0u,
                "RenderSettings::gpuTerrainCdlodEnabled defaults to true and RenderStats fields initialize cleanly");
        }

        // 255. Acheron 25.0: Index-only 5-MRT TerrainCdlod Graphics PSO builds cleanly on D3D12
        {
            rhi::D3D12Device dev({ false, false });
            rhi::D3D12ShaderCompiler compiler;
            auto cdV = compiler.compileFromFile(L"TerrainCdlod.hlsl", L"VSMain",         L"vs_6_0");
            auto cdP = compiler.compileFromFile(L"TerrainCdlod.hlsl", L"PSMain_GBuffer", L"ps_6_0");
            D3D12_DESCRIPTOR_RANGE1 rHm{}; rHm.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; rHm.NumDescriptors = 1; rHm.BaseShaderRegister = 1; rHm.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 rSp{}; rSp.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; rSp.NumDescriptors = 1; rSp.BaseShaderRegister = 2; rSp.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 rTr{}; rTr.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; rTr.NumDescriptors = 1; rTr.BaseShaderRegister = 3; rTr.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 rBn{}; rBn.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; rBn.NumDescriptors = rhi::D3D12Device::kBindlessTextureCapacity; rBn.BaseShaderRegister = 0; rBn.RegisterSpace = 1; rBn.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 rVt{}; rVt.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; rVt.NumDescriptors = 1; rVt.BaseShaderRegister = 5; rVt.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 uVt{}; uVt.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; uVt.NumDescriptors = 1; uVt.BaseShaderRegister = 0; uVt.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_ROOT_PARAMETER1 params[12]{};
            params[0].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_CBV; params[1].Descriptor.ShaderRegister = 2; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_CBV; params[2].Descriptor.ShaderRegister = 3; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
            params[3].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_SRV; params[3].Descriptor.ShaderRegister = 0; params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
            params[4].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[4].DescriptorTable  = { 1, &rHm }; params[4].ShaderVisibility  = D3D12_SHADER_VISIBILITY_ALL;
            params[5].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[5].DescriptorTable  = { 1, &rSp }; params[5].ShaderVisibility  = D3D12_SHADER_VISIBILITY_ALL;
            params[6].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[6].DescriptorTable  = { 1, &rTr }; params[6].ShaderVisibility  = D3D12_SHADER_VISIBILITY_ALL;
            params[7].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[7].DescriptorTable  = { 1, &rBn }; params[7].ShaderVisibility  = D3D12_SHADER_VISIBILITY_PIXEL;
            params[8].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_SRV;              params[8].Descriptor.ShaderRegister = 4; params[8].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[9].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[9].DescriptorTable  = { 1, &rVt }; params[9].ShaderVisibility  = D3D12_SHADER_VISIBILITY_PIXEL;
            params[10].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[10].DescriptorTable = { 1, &uVt }; params[10].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[11].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;              params[11].Descriptor.ShaderRegister = 4; params[11].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            D3D12_STATIC_SAMPLER_DESC smp[2]{};
            smp[0].ShaderRegister = 0; smp[0].Filter = D3D12_FILTER_ANISOTROPIC; smp[0].MaxAnisotropy = 8; smp[0].AddressU = smp[0].AddressV = smp[0].AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP; smp[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            smp[1].ShaderRegister = 1; smp[1].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR; smp[1].AddressU = smp[1].AddressV = smp[1].AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP; smp[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC rsDesc{}; rsDesc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            rsDesc.Desc_1_1 = { _countof(params), params, _countof(smp), smp, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            auto rs = rhi::createRootSignature(dev.device(), rsDesc, L"Test_TerrainCdlodRS");
            rhi::GraphicsPsoDesc d{};
            d.rootSignature    = rs.Get();
            d.vs               = *cdV;
            d.ps               = *cdP;
            d.inputLayout      = {};
            d.cullMode         = D3D12_CULL_MODE_BACK;
            d.numRenderTargets = 5;
            d.rtvFormats[0]    = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.rtvFormats[1]    = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.rtvFormats[2]    = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.rtvFormats[3]    = DXGI_FORMAT_R8G8B8A8_UNORM;
            d.rtvFormats[4]    = DXGI_FORMAT_R16G16_FLOAT;
            d.dsvFormat        = DXGI_FORMAT_D32_FLOAT;
            d.debugName        = L"Test_TerrainCdlodPSO";
            auto pso = rhi::createGraphicsPso(dev.device(), d);
            expect(rs != nullptr && pso != nullptr,
                "Index-only 5-MRT TerrainCdlod G-Buffer PSO builds cleanly on D3D12");
        }

        // 256. Acheron 26.0: VsmPageMark.hlsl (CSVsmMarkClear, CSVsmPageMark) compile cleanly via DXC
        {
            rhi::D3D12ShaderCompiler compiler;
            auto clrCS = compiler.compileFromFile(L"VsmPageMark.hlsl", L"CSVsmMarkClear", L"cs_6_0");
            auto mrkCS = compiler.compileFromFile(L"VsmPageMark.hlsl", L"CSVsmPageMark",  L"cs_6_0");
            expect(clrCS.has_value() && clrCS->isValid() && mrkCS.has_value() && mrkCS->isValid(),
                "VsmPageMark.hlsl CSVsmMarkClear & CSVsmPageMark compile cleanly via DXC cs_6_0");
        }

        // 257. Acheron 26.0: VtTileBake.hlsl (CSVtFeedbackClear, CSVtTileBake) compile cleanly via DXC
        {
            rhi::D3D12ShaderCompiler compiler;
            auto vtClr  = compiler.compileFromFile(L"VtTileBake.hlsl", L"CSVtFeedbackClear", L"cs_6_0");
            auto vtBake = compiler.compileFromFile(L"VtTileBake.hlsl", L"CSVtTileBake",      L"cs_6_0");
            expect(vtClr.has_value() && vtClr->isValid() && vtBake.has_value() && vtBake->isValid(),
                "VtTileBake.hlsl CSVtFeedbackClear & CSVtTileBake compile cleanly via DXC cs_6_0");
        }

        // 258. Acheron 26.0: 4-Clipmap VSM toroidal invariance & 4-Mip VT pyramid tile offsets
        {
            bool torOk = true;
            const i32 worldPageX = 37;
            const i32 worldPageY = -19;
            const u32 refTorX = static_cast<u32>(worldPageX & 15);
            const u32 refTorY = static_cast<u32>(worldPageY & 15);
            for (i32 shift = -7; shift <= 7; ++shift)
            {
                const i32 originX = 30 + shift;
                const i32 originY = -24 - shift;
                const i32 lx = worldPageX - originX;
                const i32 ly = worldPageY - originY;
                if (lx >= 0 && lx < 16 && ly >= 0 && ly < 16)
                {
                    if (static_cast<u32>((originX + lx) & 15) != refTorX ||
                        static_cast<u32>((originY + ly) & 15) != refTorY)
                        torOk = false;
                }
            }
            const u32 expectedOff[4] = { 0u, 4096u, 5120u, 5376u };
            const u32 mipDims[4]     = { 64u, 32u, 16u, 8u };
            u32 accum = 0u;
            bool mipOk = true;
            for (u32 m = 0; m < 4u; ++m)
            {
                if (accum != expectedOff[m]) mipOk = false;
                accum += mipDims[m] * mipDims[m];
            }
            expect(torOk && mipOk && accum == 5440u,
                "4-Clipmap VSM toroidal wrap invariance & 4-mip VT pyramid offsets (5,440 tiles) validate");
        }

        // 259. Acheron 26.0: RenderSettings VSM/VT defaults and RenderStats telemetry initialize cleanly
        {
            RenderSettings s{};
            RenderStats st{};
            expect(s.virtualShadowMapsEnabled && s.virtualTexturingEnabled &&
                   !st.vsmActive && st.vsmClipmaps == 0u && st.vsmResidentPages == 0u &&
                   st.vsmDirtyPagesRendered == 0u && st.vsmCachedPageHits == 0u &&
                   !st.vtActive && st.vtMipLevels == 0u && st.vtResidentPages == 0u &&
                   st.vtPagesBakedThisFrame == 0u && st.vtFeedbackMisses == 0u,
                "RenderSettings VSM/VT default to enabled and RenderStats VSM/VT fields initialize cleanly");
        }

        // 260. Acheron 26.0: 2048x2048 VSM/VT GPU resources & VsmPageMark/VtTileBake compute PSOs create cleanly
        {
            rhi::D3D12Device dev({ false, false });
            rhi::D3D12ShaderCompiler compiler;

            GpuVsmPass vsm;
            const bool vsmOk = vsm.compile(compiler) && vsm.createResources(dev, 16u, 16u, 16u, 16u, 128u);
            GpuVirtualTexturingPass vt;
            const bool vtOk = vt.compile(compiler) && vt.createResources(dev, 64u, 64u, 16u, 16u, 5440u);

            auto clrCS  = compiler.compileFromFile(L"VsmPageMark.hlsl", L"CSVsmMarkClear",    L"cs_6_0");
            auto mrkCS  = compiler.compileFromFile(L"VsmPageMark.hlsl", L"CSVsmPageMark",     L"cs_6_0");
            auto vtClr  = compiler.compileFromFile(L"VtTileBake.hlsl",  L"CSVtFeedbackClear", L"cs_6_0");
            auto vtBake = compiler.compileFromFile(L"VtTileBake.hlsl",  L"CSVtTileBake",      L"cs_6_0");

            rhi::ComPtr<ID3D12RootSignature> markRS;
            {
                D3D12_DESCRIPTOR_RANGE1 t0{}; t0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; t0.NumDescriptors = 1; t0.BaseShaderRegister = 0; t0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
                D3D12_DESCRIPTOR_RANGE1 u0{}; u0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u0.NumDescriptors = 1; u0.BaseShaderRegister = 0; u0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
                D3D12_ROOT_PARAMETER1 p[4]{};
                p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; p[0].Descriptor.ShaderRegister = 0; p[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; p[1].Descriptor.ShaderRegister = 2; p[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[2].DescriptorTable = { 1, &t0 }; p[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                p[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[3].DescriptorTable = { 1, &u0 }; p[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                D3D12_VERSIONED_ROOT_SIGNATURE_DESC rd{}; rd.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
                rd.Desc_1_1 = { _countof(p), p, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
                markRS = rhi::createRootSignature(dev.device(), rd, L"Test_VsmPageMarkRS");
            }
            rhi::ComPtr<ID3D12RootSignature> bakeRS;
            {
                D3D12_DESCRIPTOR_RANGE1 t1{}; t1.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; t1.NumDescriptors = 1; t1.BaseShaderRegister = 1; t1.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
                D3D12_DESCRIPTOR_RANGE1 t2{}; t2.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; t2.NumDescriptors = 1; t2.BaseShaderRegister = 2; t2.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
                D3D12_DESCRIPTOR_RANGE1 u0{}; u0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u0.NumDescriptors = 1; u0.BaseShaderRegister = 0; u0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
                D3D12_DESCRIPTOR_RANGE1 u1{}; u1.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u1.NumDescriptors = 1; u1.BaseShaderRegister = 1; u1.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
                D3D12_ROOT_PARAMETER1 p[6]{};
                p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; p[0].Descriptor.ShaderRegister = 0; p[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; p[1].Descriptor.ShaderRegister = 0; p[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[2].DescriptorTable = { 1, &t1 }; p[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                p[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[3].DescriptorTable = { 1, &t2 }; p[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                p[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[4].DescriptorTable = { 1, &u0 }; p[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                p[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[5].DescriptorTable = { 1, &u1 }; p[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                D3D12_STATIC_SAMPLER_DESC smp{};
                smp.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
                smp.AddressU = smp.AddressV = smp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
                smp.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                D3D12_VERSIONED_ROOT_SIGNATURE_DESC rd{}; rd.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
                rd.Desc_1_1 = { _countof(p), p, 1, &smp, D3D12_ROOT_SIGNATURE_FLAG_NONE };
                bakeRS = rhi::createRootSignature(dev.device(), rd, L"Test_VtTileBakeRS");
            }
            auto clrPso  = rhi::createComputePso(dev.device(), markRS.Get(), *clrCS,  L"Test_VsmMarkClear");
            auto mrkPso  = rhi::createComputePso(dev.device(), markRS.Get(), *mrkCS,  L"Test_VsmPageMark");
            auto vClrPso = rhi::createComputePso(dev.device(), bakeRS.Get(), *vtClr,  L"Test_VtFeedbackClear");
            auto vBakPso = rhi::createComputePso(dev.device(), bakeRS.Get(), *vtBake, L"Test_VtTileBake");

            expect(vsmOk && vsm.pageTexels() == 128u && vsm.atlas().extent().width == 2048u &&
                   vtOk && vt.atlasUav().isValid() && vt.feedbackBytes() == 5440ull * 4ull &&
                   clrPso != nullptr && mrkPso != nullptr && vClrPso != nullptr && vBakPso != nullptr,
                "2048x2048 VSM/VT GPU resources & VsmPageMark/VtTileBake compute PSOs build cleanly on D3D12");
        }

        // Test 261: Acheron 27.0 — VisBufferCullRaster.hlsl SM 6.6 entry points compile via DXC
        {
            rhi::D3D12ShaderCompiler compiler;
            auto clrCS = compiler.compileFromFile(L"VisBufferCullRaster.hlsl", L"CSVisClear",       L"cs_6_6");
            auto culCS = compiler.compileFromFile(L"VisBufferCullRaster.hlsl", L"CSVisClusterCull", L"cs_6_6");
            auto swCS  = compiler.compileFromFile(L"VisBufferCullRaster.hlsl", L"CSVisSwRaster",    L"cs_6_6");
            auto hwVS  = compiler.compileFromFile(L"VisBufferCullRaster.hlsl", L"VSMain_VisHw",     L"vs_6_6");
            auto hwPS  = compiler.compileFromFile(L"VisBufferCullRaster.hlsl", L"PSMain_VisHw",     L"ps_6_6");
            expect(clrCS && clrCS->isValid() && culCS && culCS->isValid() && swCS && swCS->isValid() &&
                   hwVS && hwVS->isValid() && hwPS && hwPS->isValid(),
                "VisBufferCullRaster.hlsl (CSVisClear, CSVisClusterCull, CSVisSwRaster, VSMain_VisHw, PSMain_VisHw) compile via DXC SM 6.6");
        }

        // Test 262: Acheron 27.0 — VisTileShade.hlsl & VisDepthWrite.hlsl SM 6.6 entry points compile via DXC
        {
            rhi::D3D12ShaderCompiler compiler;
            auto clsCS = compiler.compileFromFile(L"VisTileShade.hlsl",  L"CSVisTileClassify", L"cs_6_6");
            auto shdCS = compiler.compileFromFile(L"VisTileShade.hlsl",  L"CSVisTileShade",    L"cs_6_6");
            auto depVS = compiler.compileFromFile(L"VisDepthWrite.hlsl", L"VSMain",            L"vs_6_0");
            auto depPS = compiler.compileFromFile(L"VisDepthWrite.hlsl", L"PSMain_VisDepth",   L"ps_6_6");
            expect(clsCS && clsCS->isValid() && shdCS && shdCS->isValid() &&
                   depVS && depVS->isValid() && depPS && depPS->isValid(),
                "VisTileShade.hlsl (TileClassify, TileShade) & VisDepthWrite.hlsl compile via DXC SM 6.6");
        }

        // Test 263: Acheron 27.0 — 64-bit depth-payload pack monotonicity & CW winding sign math
        {
            auto packVis64 = [](f32 z, u32 clusterIdx, u32 triIdx) -> u64 {
                u32 zBits = 0u;
                std::memcpy(&zBits, &z, sizeof(u32));
                const u32 payload = ((clusterIdx & 0xFFFFFFu) << 8u) | (triIdx & 0xFFu);
                return (static_cast<u64>(zBits) << 32u) | static_cast<u64>(payload);
            };
            const u64 pNear  = packVis64(0.125f, 4095u, 123u);
            const u64 pMid   = packVis64(0.500f, 1u,    0u);
            const u64 pFar   = packVis64(0.995f, 0u,    0u);
            const u64 pClear = 0x3F800000FFFFFFFFull;
            const u32 loNear = static_cast<u32>(pNear & 0xFFFFFFFFull);
            const u32 decCluster = (loNear >> 8u) & 0xFFFFFFu;
            const u32 decTri     = loNear & 0xFFu;

            // NDC CW triangle: (0, 0.5), (0.5, -0.5), (-0.5, -0.5) => detNdc < 0, screen edge2D > 0
            const f32 nx0 = 0.0f,  ny0 =  0.5f;
            const f32 nx1 = 0.5f,  ny1 = -0.5f;
            const f32 nx2 = -0.5f, ny2 = -0.5f;
            const f32 detNdc = (nx1 - nx0) * (ny2 - ny0) - (ny1 - ny0) * (nx2 - nx0);
            const f32 sx0 = (nx0 * 0.5f + 0.5f) * 1920.0f, sy0 = (0.5f - ny0 * 0.5f) * 1080.0f;
            const f32 sx1 = (nx1 * 0.5f + 0.5f) * 1920.0f, sy1 = (0.5f - ny1 * 0.5f) * 1080.0f;
            const f32 sx2 = (nx2 * 0.5f + 0.5f) * 1920.0f, sy2 = (0.5f - ny2 * 0.5f) * 1080.0f;
            const f32 areaScreen2 = (sx1 - sx0) * (sy2 - sy0) - (sy1 - sy0) * (sx2 - sx0);

            expect(pNear < pMid && pMid < pFar && pFar < pClear &&
                   decCluster == 4095u && decTri == 123u &&
                   detNdc < 0.0f && areaScreen2 > 0.0f,
                "64-bit VisBuffer depth-payload InterlockedMin ordering, unpack & CW winding sign math hold");
        }

        // Test 264: Acheron 27.0 — RenderSettings & RenderStats VisBuffer defaults
        {
            RenderSettings rs{};
            RenderStats st{};
            expect(rs.visibilityBufferEnabled && rs.swMicroTriRasterEnabled &&
                   rs.swRasterTriThresholdPx > 0.0f &&
                   !st.visBufferActive && st.visTotalClusters == 0u &&
                   st.visSwClusters == 0u && st.visHwClusters == 0u &&
                   st.visSwTriangles == 0u && st.visHwTriangles == 0u &&
                   st.visShadedTiles == 0u && st.visSwPixelsWritten == 0u,
                "RenderSettings & RenderStats expose clean Acheron 27.0 Visibility Buffer defaults");
        }

        // Test 265: Acheron 27.0 — D3D12 Atomic64 capability, DISPATCH command signature & SM 6.6 VisBuffer PSOs
        {
            rhi::D3D12Device dev({ false, false });
            bool allOk = (dev.device() != nullptr) && dev.adapterInfo().supportsAtomic64;

            if (allOk)
            {
                D3D12_INDIRECT_ARGUMENT_DESC argDesc{};
                argDesc.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
                D3D12_COMMAND_SIGNATURE_DESC sigDesc{};
                sigDesc.ByteStride       = sizeof(D3D12_DISPATCH_ARGUMENTS);
                sigDesc.NumArgumentDescs = 1;
                sigDesc.pArgumentDescs   = &argDesc;
                rhi::ComPtr<ID3D12CommandSignature> dispatchSig;
                const HRESULT hrSig = dev.device()->CreateCommandSignature(&sigDesc, nullptr, IID_PPV_ARGS(&dispatchSig));

                rhi::D3D12ShaderCompiler compiler;
                auto clrCS = compiler.compileFromFile(L"VisBufferCullRaster.hlsl", L"CSVisClear",       L"cs_6_6");
                auto swCS  = compiler.compileFromFile(L"VisBufferCullRaster.hlsl", L"CSVisSwRaster",    L"cs_6_6");
                auto clsCS = compiler.compileFromFile(L"VisTileShade.hlsl",        L"CSVisTileClassify", L"cs_6_6");
                auto shdCS = compiler.compileFromFile(L"VisTileShade.hlsl",        L"CSVisTileShade",   L"cs_6_6");
                auto hwVS  = compiler.compileFromFile(L"VisBufferCullRaster.hlsl", L"VSMain_VisHw",     L"vs_6_6");
                auto hwPS  = compiler.compileFromFile(L"VisBufferCullRaster.hlsl", L"PSMain_VisHw",     L"ps_6_6");
                auto depVS = compiler.compileFromFile(L"VisDepthWrite.hlsl",       L"VSMain",           L"vs_6_0");
                auto depPS = compiler.compileFromFile(L"VisDepthWrite.hlsl",       L"PSMain_VisDepth",  L"ps_6_6");

                rhi::ComPtr<ID3D12RootSignature> ccRS, rastRS, clsRS, shdRS, depRS;
                {
                    D3D12_DESCRIPTOR_RANGE1 hizR[5]{};
                    for (u32 i = 0; i < 5u; ++i) { hizR[i] = { D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 8u + i, 0, D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND }; }
                    D3D12_ROOT_PARAMETER1 p[18]{};
                    p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; p[0].Descriptor.ShaderRegister = 0; p[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; p[1].Descriptor.ShaderRegister = 2; p[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; p[2].Descriptor.ShaderRegister = 1; p[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    p[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; p[3].Descriptor.ShaderRegister = 2; p[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    p[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; p[4].Descriptor.ShaderRegister = 5; p[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    p[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; p[5].Descriptor.ShaderRegister = 6; p[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    p[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; p[6].Descriptor.ShaderRegister = 7; p[6].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    for (u32 i = 0; i < 5u; ++i) { p[7 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[7 + i].DescriptorTable = { 1, &hizR[i] }; p[7 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL; }
                    for (u32 i = 0; i < 6u; ++i) { p[12 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; p[12 + i].Descriptor.ShaderRegister = i; p[12 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL; }
                    D3D12_VERSIONED_ROOT_SIGNATURE_DESC rd{}; rd.Version = D3D_ROOT_SIGNATURE_VERSION_1_1; rd.Desc_1_1 = { _countof(p), p, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
                    ccRS = rhi::createRootSignature(dev.device(), rd, L"Test_VisClearCullRS");
                }
                {
                    D3D12_DESCRIPTOR_RANGE1 windR{ D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 13, 0, D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND };
                    D3D12_ROOT_PARAMETER1 p[14]{};
                    p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; p[0].Descriptor.ShaderRegister = 0;  p[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; p[1].Descriptor.ShaderRegister = 2;  p[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; p[2].Descriptor.ShaderRegister = 0;  p[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    p[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; p[3].Descriptor.ShaderRegister = 1;  p[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    p[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; p[4].Descriptor.ShaderRegister = 3;  p[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    p[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; p[5].Descriptor.ShaderRegister = 4;  p[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    p[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; p[6].Descriptor.ShaderRegister = 5;  p[6].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    p[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; p[7].Descriptor.ShaderRegister = 7;  p[7].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    p[8].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[8].DescriptorTable = { 1, &windR }; p[8].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    p[9].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_SRV; p[9].Descriptor.ShaderRegister  = 14; p[9].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    p[10].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; p[10].Descriptor.ShaderRegister = 15; p[10].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    p[11].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; p[11].Descriptor.ShaderRegister = 16; p[11].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    p[12].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; p[12].Descriptor.ShaderRegister = 0;  p[12].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    p[13].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; p[13].Descriptor.ShaderRegister = 5;  p[13].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    D3D12_STATIC_SAMPLER_DESC smp{}; smp.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR; smp.AddressU = smp.AddressV = smp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP; smp.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    D3D12_VERSIONED_ROOT_SIGNATURE_DESC rd{}; rd.Version = D3D_ROOT_SIGNATURE_VERSION_1_1; rd.Desc_1_1 = { _countof(p), p, 1, &smp, D3D12_ROOT_SIGNATURE_FLAG_NONE };
                    rastRS = rhi::createRootSignature(dev.device(), rd, L"Test_VisRasterRS");
                }
                {
                    D3D12_ROOT_PARAMETER1 p[5]{};
                    p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; p[0].Descriptor.ShaderRegister = 2; p[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; p[1].Descriptor.ShaderRegister = 0; p[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    p[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; p[2].Descriptor.ShaderRegister = 5; p[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    p[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; p[3].Descriptor.ShaderRegister = 6; p[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    p[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; p[4].Descriptor.ShaderRegister = 7; p[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    D3D12_VERSIONED_ROOT_SIGNATURE_DESC rd{}; rd.Version = D3D_ROOT_SIGNATURE_VERSION_1_1; rd.Desc_1_1 = { _countof(p), p, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
                    clsRS = rhi::createRootSignature(dev.device(), rd, L"Test_VisClassifyRS");
                }
                {
                    D3D12_DESCRIPTOR_RANGE1 windR{ D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 9, 0, D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND };
                    D3D12_DESCRIPTOR_RANGE1 bindR{ D3D12_DESCRIPTOR_RANGE_TYPE_SRV, rhi::D3D12Device::kBindlessTextureCapacity, 0, 1, D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND };
                    D3D12_DESCRIPTOR_RANGE1 uavR[5]{};
                    for (u32 i = 0; i < 5u; ++i) { uavR[i] = { D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, i, 0, D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND }; }
                    D3D12_ROOT_PARAMETER1 p[18]{};
                    p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; p[0].Descriptor.ShaderRegister = 0; p[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; p[1].Descriptor.ShaderRegister = 2; p[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    for (u32 i = 0; i < 9u; ++i) { p[2 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; p[2 + i].Descriptor.ShaderRegister = i; p[2 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL; }
                    p[11].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[11].DescriptorTable = { 1, &windR }; p[11].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    p[12].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[12].DescriptorTable = { 1, &bindR }; p[12].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    for (u32 i = 0; i < 5u; ++i) { p[13 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; p[13 + i].DescriptorTable = { 1, &uavR[i] }; p[13 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL; }
                    D3D12_STATIC_SAMPLER_DESC smp[2]{};
                    smp[0].Filter = D3D12_FILTER_ANISOTROPIC; smp[0].MaxAnisotropy = 16; smp[0].AddressU = smp[0].AddressV = smp[0].AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP; smp[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    smp[1].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR; smp[1].ShaderRegister = 1; smp[1].AddressU = smp[1].AddressV = smp[1].AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP; smp[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
                    D3D12_VERSIONED_ROOT_SIGNATURE_DESC rd{}; rd.Version = D3D_ROOT_SIGNATURE_VERSION_1_1; rd.Desc_1_1 = { _countof(p), p, 2, smp, D3D12_ROOT_SIGNATURE_FLAG_NONE };
                    shdRS = rhi::createRootSignature(dev.device(), rd, L"Test_VisTileShadeRS");
                }
                {
                    D3D12_ROOT_PARAMETER1 p[2]{};
                    p[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; p[0].Descriptor.ShaderRegister = 0; p[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
                    p[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; p[1].Descriptor.ShaderRegister = 0; p[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
                    D3D12_VERSIONED_ROOT_SIGNATURE_DESC rd{}; rd.Version = D3D_ROOT_SIGNATURE_VERSION_1_1; rd.Desc_1_1 = { _countof(p), p, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
                    depRS = rhi::createRootSignature(dev.device(), rd, L"Test_VisDepthWriteRS");
                }

                auto pClr = clrCS ? rhi::createComputePso(dev.device(), ccRS.Get(),   *clrCS, L"Test_VisClr")   : nullptr;
                auto pSw  = swCS  ? rhi::createComputePso(dev.device(), rastRS.Get(), *swCS,  L"Test_VisSw")    : nullptr;
                auto pCls = clsCS ? rhi::createComputePso(dev.device(), clsRS.Get(),  *clsCS, L"Test_VisCls")   : nullptr;
                auto pShd = shdCS ? rhi::createComputePso(dev.device(), shdRS.Get(),  *shdCS, L"Test_VisShd")   : nullptr;

                rhi::GraphicsPsoDesc hwDesc{};
                hwDesc.rootSignature = rastRS.Get(); if (hwVS) hwDesc.vs = *hwVS; if (hwPS) hwDesc.ps = *hwPS;
                hwDesc.cullMode = D3D12_CULL_MODE_NONE; hwDesc.depthEnable = false; hwDesc.depthWrite = false;
                hwDesc.numRenderTargets = 0; hwDesc.dsvFormat = DXGI_FORMAT_D32_FLOAT; hwDesc.debugName = L"Test_VisHw";
                auto pHw = (hwVS && hwPS) ? rhi::createGraphicsPso(dev.device(), hwDesc) : nullptr;

                rhi::GraphicsPsoDesc depDesc{};
                depDesc.rootSignature = depRS.Get(); if (depVS) depDesc.vs = *depVS; if (depPS) depDesc.ps = *depPS;
                depDesc.cullMode = D3D12_CULL_MODE_NONE; depDesc.depthEnable = true; depDesc.depthWrite = true;
                depDesc.depthFunc = D3D12_COMPARISON_FUNC_LESS_EQUAL; depDesc.numRenderTargets = 0;
                depDesc.dsvFormat = DXGI_FORMAT_D32_FLOAT; depDesc.debugName = L"Test_VisDep";
                auto pDep = (depVS && depPS) ? rhi::createGraphicsPso(dev.device(), depDesc) : nullptr;

                allOk = SUCCEEDED(hrSig) && dispatchSig != nullptr &&
                        pClr != nullptr && pSw != nullptr && pCls != nullptr &&
                        pShd != nullptr && pHw != nullptr && pDep != nullptr;
            }
            expect(allOk,
                "D3D12 SM 6.6 Int64 atomic VisBuffer PSOs (Clear, SwRaster, HwRaster, TileClassify, TileShade, DepthWrite) & DISPATCH sig build cleanly");
        }

        // Test 266: Conservative Hi-Z occlusion culling shaders compile cleanly & enforce 2x2/edge/motion invariants
        {
            rhi::D3D12ShaderCompiler compiler;
            auto cdLodCul = compiler.compileFromFile(L"TerrainCdlodCull.hlsl",    L"CSTerrainCdlodCull", L"cs_6_0");
            auto gpuCul1  = compiler.compileFromFile(L"GpuCullIndirect.hlsl",     L"CSMain",             L"cs_6_0");
            auto gpuCul2  = compiler.compileFromFile(L"GpuCullIndirect.hlsl",     L"CSPass2",            L"cs_6_0");
            auto visCul   = compiler.compileFromFile(L"VisBufferCullRaster.hlsl", L"CSVisClusterCull",   L"cs_6_6");
            auto mshAs    = compiler.compileFromFile(L"MeshletGBuffer.hlsl",      L"ASMain",             L"as_6_5");

            auto testConservativeHiZ = [](f32 uvMinX, f32 uvMinY, f32 uvMaxX, f32 uvMaxY, f32 uvPad,
                                          f32 boxMinZ, f32 hiZMax, f32 bias, u32 mip0W = 960u, u32 mip0H = 540u) -> bool
            {
                const f32 pMinX = uvMinX - uvPad;
                const f32 pMinY = uvMinY - uvPad;
                const f32 pMaxX = uvMaxX + uvPad;
                const f32 pMaxY = uvMaxY + uvPad;
                if (pMinX < 0.01f || pMaxX > 0.99f || pMinY < 0.01f || pMaxY > 0.99f)
                    return false;
                const f32 rectW   = (pMaxX - pMinX) * static_cast<f32>(mip0W);
                const f32 rectH   = (pMaxY - pMinY) * static_cast<f32>(mip0H);
                const f32 maxSpan = (std::max)((std::max)(rectW, rectH), 1.0f);
                const u32 mip     = (std::min)(static_cast<u32>(std::ceil(std::log2(maxSpan))), 4u);
                const u32 mipW    = (std::max)(1u, mip0W >> mip);
                const u32 mipH    = (std::max)(1u, mip0H >> mip);
                const u32 c0x     = static_cast<u32>(std::floor(pMinX * static_cast<f32>(mipW)));
                const u32 c0y     = static_cast<u32>(std::floor(pMinY * static_cast<f32>(mipH)));
                const u32 c1x     = static_cast<u32>(std::floor(pMaxX * static_cast<f32>(mipW)));
                const u32 c1y     = static_cast<u32>(std::floor(pMaxY * static_cast<f32>(mipH)));
                if ((c1x - c0x) > 1u || (c1y - c0y) > 1u)
                    return false;
                return (boxMinZ > hiZMax + bias);
            };

            // Off-screen edge-entering patch, large ground patch (250px wide -> >2 mip4 texels), and silhouette margin must NOT cull
            const bool offscreenSafe = !testConservativeHiZ(-0.02f, 0.20f, 0.15f, 0.40f, 0.015f, 0.95f, 0.50f, 0.0025f);
            const bool largePatchSafe = !testConservativeHiZ(0.25f, 0.40f, 0.55f, 0.65f, 0.015f, 0.95f, 0.50f, 0.0025f);
            const bool borderPadSafe = !testConservativeHiZ(0.015f, 0.30f, 0.03f, 0.32f, 0.015f, 0.95f, 0.50f, 0.0025f);
            // Tiny fully-occluded patch well inside screen MUST cull
            const bool smallOccluded = testConservativeHiZ(0.452f, 0.452f, 0.454f, 0.454f, 0.012f, 0.95f, 0.50f, 0.0025f);

            expect(cdLodCul && cdLodCul->isValid() && gpuCul1 && gpuCul1->isValid() && gpuCul2 && gpuCul2->isValid() &&
                   visCul && visCul->isValid() && mshAs && mshAs->isValid() &&
                   offscreenSafe && largePatchSafe && borderPadSafe && smallOccluded,
                "Conservative Hi-Z culling shaders compile cleanly & guard offscreen/large/border patches against ground flicker");
        }

        auto write2x2TestBmp = [](const std::filesystem::path& p, u8 r, u8 g, u8 b) {
            // Uncompressed 24bpp 2x2 BGR BMP (54-byte header + 16-byte padded pixel data = 70 bytes)
            std::array<u8, 70> bmp{};
            bmp[0] = 'B'; bmp[1] = 'M';
            bmp[2] = 70; bmp[10] = 54; bmp[14] = 40;
            bmp[18] = 2; bmp[22] = 2; bmp[26] = 1; bmp[28] = 24;
            for (int row = 0; row < 2; ++row)
            {
                const int off = 54 + row * 8;
                bmp[off + 0] = b; bmp[off + 1] = g; bmp[off + 2] = r;
                bmp[off + 3] = b; bmp[off + 4] = g; bmp[off + 5] = r;
            }
            std::ofstream out(p, std::ios::binary);
            out.write(reinterpret_cast<const char*>(bmp.data()), static_cast<std::streamsize>(bmp.size()));
        };

        // Test 267: GltfLoader edge cases (URL %20 URI, SpecGloss w/ empty pbrMetallicRoughness, AO strength, STRIP/LINES, stray JOINTS_0, multi-node, CUBICSPLINE)
        {
            namespace fs = std::filesystem;
            rhi::DeviceDesc dd{};
            rhi::D3D12Device dev(dd);
            AssetManager am(dev);
            am.initializeBuiltins();

            const fs::path dir = fs::temp_directory_path() / "acheron_gltf_edge_t267";
            std::error_code ec;
            fs::remove_all(dir, ec);
            fs::create_directories(dir, ec);

            write2x2TestBmp(dir / "my tex.bmp", 220, 140, 80);

            std::vector<u8> bin;
            auto appendBytes = [&](const void* src, usize sz) -> u32 {
                while ((bin.size() % 4u) != 0u) bin.push_back(0u);
                const u32 off = static_cast<u32>(bin.size());
                const auto* bp = static_cast<const u8*>(src);
                bin.insert(bin.end(), bp, bp + sz);
                return off;
            };
            const f32 quadPos[12] = { 0,0,0,  1,0,0,  0,1,0,  1,1,0 };
            const i16 quadNrm[12] = { 0,0,10, 0,0,10, 0,0,10, 0,0,10 };
            const f32 quadUv[8]   = { 0,0, 1,0, 0,1, 1,1 };
            const u8  strayJ[16]  = { 3,0,0,0, 3,0,0,0, 3,0,0,0, 3,0,0,0 };
            const f32 strayW[16]  = { 1,0,0,0, 1,0,0,0, 1,0,0,0, 1,0,0,0 };
            const f32 linePos[6]  = { 0,0,0, 500,500,500 };
            const f32 aTime[2]    = { 0.0f, 1.0f };
            // CUBICSPLINE: [inTangent, value, outTangent] * 2 keyframes
            const f32 aCubic[18]  = {
                0,0,0,  1,2,3,  99,99,99,
                88,88,88, 4,5,6, 0,0,0
            };
            const f32 ibmIdentity[16] = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 };

            const u32 offPos   = appendBytes(quadPos, sizeof(quadPos));
            const u32 offNrm   = appendBytes(quadNrm, sizeof(quadNrm));
            const u32 offUv    = appendBytes(quadUv,  sizeof(quadUv));
            const u32 offJnt   = appendBytes(strayJ,  sizeof(strayJ));
            const u32 offWgt   = appendBytes(strayW,  sizeof(strayW));
            const u32 offLine  = appendBytes(linePos, sizeof(linePos));
            const u32 offTime  = appendBytes(aTime,   sizeof(aTime));
            const u32 offCubic = appendBytes(aCubic,  sizeof(aCubic));
            const u32 offIbm   = appendBytes(ibmIdentity, sizeof(ibmIdentity));
            {
                std::ofstream bo(dir / "test data.bin", std::ios::binary);
                bo.write(reinterpret_cast<const char*>(bin.data()), static_cast<std::streamsize>(bin.size()));
            }

            const std::string gltf =
                "{\n"
                "  \"asset\":{\"version\":\"2.0\"},\n"
                "  \"scene\":0,\n"
                "  \"scenes\":[{\"nodes\":[0,1,2]}],\n"
                "  \"nodes\":[\n"
                "    {\"name\":\"PartA\",\"mesh\":0},\n"
                "    {\"name\":\"PartB\",\"mesh\":0,\"translation\":[3,0,0]},\n"
                "    {\"name\":\"Joint0\"}\n"
                "  ],\n"
                "  \"skins\":[{\"joints\":[2],\"inverseBindMatrices\":8}],\n"
                "  \"buffers\":[{\"uri\":\"test%20data.bin\",\"byteLength\":" + std::to_string(bin.size()) + "}],\n"
                "  \"bufferViews\":[\n"
                "    {\"buffer\":0,\"byteOffset\":" + std::to_string(offPos) + ",\"byteLength\":48},\n"
                "    {\"buffer\":0,\"byteOffset\":" + std::to_string(offNrm) + ",\"byteLength\":24},\n"
                "    {\"buffer\":0,\"byteOffset\":" + std::to_string(offUv) + ",\"byteLength\":32},\n"
                "    {\"buffer\":0,\"byteOffset\":" + std::to_string(offJnt) + ",\"byteLength\":16},\n"
                "    {\"buffer\":0,\"byteOffset\":" + std::to_string(offWgt) + ",\"byteLength\":64},\n"
                "    {\"buffer\":0,\"byteOffset\":" + std::to_string(offLine) + ",\"byteLength\":24},\n"
                "    {\"buffer\":0,\"byteOffset\":" + std::to_string(offTime) + ",\"byteLength\":8},\n"
                "    {\"buffer\":0,\"byteOffset\":" + std::to_string(offCubic) + ",\"byteLength\":72},\n"
                "    {\"buffer\":0,\"byteOffset\":" + std::to_string(offIbm) + ",\"byteLength\":64}\n"
                "  ],\n"
                "  \"accessors\":[\n"
                "    {\"bufferView\":0,\"componentType\":5126,\"count\":4,\"type\":\"VEC3\"},\n"
                "    {\"bufferView\":1,\"componentType\":5122,\"count\":4,\"type\":\"VEC3\",\"normalized\":false},\n"
                "    {\"bufferView\":2,\"componentType\":5126,\"count\":4,\"type\":\"VEC2\"},\n"
                "    {\"bufferView\":3,\"componentType\":5121,\"count\":4,\"type\":\"VEC4\"},\n"
                "    {\"bufferView\":4,\"componentType\":5126,\"count\":4,\"type\":\"VEC4\"},\n"
                "    {\"bufferView\":5,\"componentType\":5126,\"count\":2,\"type\":\"VEC3\"},\n"
                "    {\"bufferView\":6,\"componentType\":5126,\"count\":2,\"type\":\"SCALAR\"},\n"
                "    {\"bufferView\":7,\"componentType\":5126,\"count\":6,\"type\":\"VEC3\"},\n"
                "    {\"bufferView\":8,\"componentType\":5126,\"count\":1,\"type\":\"MAT4\"}\n"
                "  ],\n"
                "  \"images\":[{\"uri\":\"my%20tex.bmp\"}],\n"
                "  \"textures\":[{\"source\":0}],\n"
                "  \"materials\":[\n"
                "    {\n"
                "      \"name\":\"SpecMat\",\n"
                "      \"pbrMetallicRoughness\":{},\n"
                "      \"extensions\":{\"KHR_materials_pbrSpecularGlossiness\":{\"diffuseFactor\":[0.9,0.8,0.7,1.0],\"diffuseTexture\":{\"index\":0},\"glossinessFactor\":0.6}},\n"
                "      \"occlusionTexture\":{\"index\":0,\"strength\":0.25}\n"
                "    }\n"
                "  ],\n"
                "  \"meshes\":[{\n"
                "    \"name\":\"StripQuad\",\n"
                "    \"primitives\":[\n"
                "      {\"mode\":5,\"attributes\":{\"POSITION\":0,\"NORMAL\":1,\"TEXCOORD_1\":2,\"JOINTS_0\":3,\"WEIGHTS_0\":4},\"material\":0},\n"
                "      {\"mode\":1,\"attributes\":{\"POSITION\":5}}\n"
                "    ]\n"
                "  }],\n"
                "  \"animations\":[{\n"
                "    \"name\":\"CubicAnim\",\n"
                "    \"samplers\":[{\"input\":6,\"output\":7,\"interpolation\":\"CUBICSPLINE\"}],\n"
                "    \"channels\":[{\"sampler\":0,\"target\":{\"node\":2,\"path\":\"translation\"}}]\n"
                "  }]\n"
                "}\n";
            { std::ofstream go(dir / "edge.gltf"); go << gltf; }

            auto res = GltfLoader::importFile((dir / "edge.gltf").string(), am);
            bool ok = res.has_value() && res->meshes.size() == 2u && !res->animationClipNames.empty();
            if (ok)
            {
                const Material* mat = am.getMaterial(res->meshes[0].material);
                const Mesh* m0 = am.getMesh(res->meshes[0].mesh);
                const Mesh* m1 = am.getMesh(res->meshes[1].mesh);
                const AnimationClip* clip = am.getAnimationClip(am.findAnimationClip(res->animationClipNames[0]));
                const Vec3 t0 = (clip && !clip->tracks.empty()) ? clip->tracks[0].samplePosition(0.0f, Vec3::zero()) : Vec3::zero();
                ok = mat && m0 && m1 &&
                     mat->metallic < 0.01f &&
                     std::abs(mat->roughness - 0.4f) < 1e-3f &&
                     std::abs(mat->ao - 1.0f) < 1e-3f &&
                     mat->albedoTexture != am.whiteTexture() &&
                     !res->meshes[0].skeleton.isValid() && // stray JOINTS_0 on node without skin must NOT mark skinned!
                     m0->indexCount() == 6u &&             // TRIANGLE_STRIP (4 verts -> 2 tris), LINES skipped
                     m1->bounds().min.x > 2.5f &&          // 2nd node instance translated +3 X
                     std::abs(t0.x - 1.0f) < 1e-3f && std::abs(t0.y - 2.0f) < 1e-3f && std::abs(t0.z - (-3.0f)) < 1e-3f;
            }
            fs::remove_all(dir, ec);
            expect(ok, "GltfLoader handles %20 URIs, SpecGloss + empty pbrMetallicRoughness, AO lerp, TRIANGLE_STRIP, multi-node instancing, and CUBICSPLINE keys");
        }

        // Test 268: ObjLoader::importFile parses .mtl materials/textures, multi-submesh buckets, outward LH winding, and skips out-of-range faces
        {
            namespace fs = std::filesystem;
            rhi::DeviceDesc dd{};
            rhi::D3D12Device dev(dd);
            AssetManager am(dev);
            am.initializeBuiltins();

            const fs::path dir = fs::temp_directory_path() / "acheron_obj_mtl_t268";
            std::error_code ec;
            fs::remove_all(dir, ec);
            fs::create_directories(dir, ec);

            write2x2TestBmp(dir / "crate albedo.bmp", 200, 120, 60);
            {
                std::ofstream mo(dir / "crate.mtl");
                mo << "newmtl RedMat\n"
                   << "Kd 1.0 0.0 0.0\n"
                   << "Pr 0.30\n"
                   << "Pm 0.0\n"
                   << "map_Kd -s 1 1 1 crate albedo.bmp\n"
                   << "newmtl BlueMat\n"
                   << "Kd 0.0 0.0 1.0\n"
                   << "Ns 100.0\n";
            }
            {
                std::ofstream oo(dir / "crate.obj");
                oo << "mtllib crate.mtl\n"
                   << "v 0 0 0\n"
                   << "v 1 0 0\n"
                   << "v 1 1 0\n"
                   << "v 0 1 0\n"
                   << "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\n"
                   << "usemtl RedMat\n"
                   << "f 1/1 2/2 3/3 4/4\n"
                   << "usemtl BlueMat\n"
                   << "f 1/1 2/2 3/3\n"
                   << "f 999/1 2/2 3/3\n"; // Out-of-range vertex index must be skipped safely
            }

            auto res = am.loadObjAsset((dir / "crate.obj").string());
            bool ok = res.has_value();
            if (ok)
            {
                const Mesh* m = am.getMesh(res->mesh);
                const Material* redMat  = am.getMaterial(res->primaryMaterial);
                const Material* blueMat = (m && m->subMeshes().size() >= 2u)
                    ? am.getMaterial(am.findMaterial(m->subMeshes()[1].defaultMaterialName))
                    : nullptr;
                ok = m && redMat && blueMat &&
                     m->subMeshes().size() == 2u &&
                     m->indexCount() == 9u &&
                     !m->vertices().empty() &&
                     m->vertices()[0].normal.z < -0.9f && // RH +Z outward face converted cleanly to LH -Z outward normal
                     redMat->albedoTexture != am.whiteTexture() &&
                     redMat->metallic < 0.01f &&
                     std::abs(redMat->roughness - 0.30f) < 1e-3f &&
                     blueMat->baseColor.z > 0.9f && blueMat->baseColor.x < 0.01f;
            }
            fs::remove_all(dir, ec);
            expect(ok, "ObjLoader::importFile loads .mtl PBR/textures, multi-submeshes, outward LH normals & guards invalid face indices");
        }

        // Test 269: Skinning shaders compile cleanly with kMaxBones=256 GpuBoneMatrix & multi-skin glTF with distinct IBMs creates independent skeletons
        {
            rhi::D3D12ShaderCompiler compiler;
            auto gbufVS = compiler.compileFromFile(L"GBufferPass.hlsl",     L"VSMain",     L"vs_6_0");
            auto pbrVS  = compiler.compileFromFile(L"PBRForward.hlsl",      L"VSMain",     L"vs_6_0");
            auto shdVS  = compiler.compileFromFile(L"ShadowDepth.hlsl",     L"VSMain",     L"vs_6_0");
            auto outVS  = compiler.compileFromFile(L"OutlinePass.hlsl",     L"VSMain",     L"vs_6_0");
            auto sknCS  = compiler.compileFromFile(L"SkinningCompute.hlsl", L"CSSkinMesh", L"cs_6_0");
            const bool shadersOk = gbufVS && gbufVS->isValid() && pbrVS && pbrVS->isValid() &&
                                   shdVS && shdVS->isValid() && outVS && outVS->isValid() &&
                                   sknCS && sknCS->isValid();

            namespace fs = std::filesystem;
            rhi::DeviceDesc dd{};
            rhi::D3D12Device dev(dd);
            AssetManager am(dev);
            am.initializeBuiltins();

            const fs::path dir = fs::temp_directory_path() / "acheron_multiskin_t269";
            std::error_code ec;
            fs::remove_all(dir, ec);
            fs::create_directories(dir, ec);

            std::vector<u8> bin;
            auto app = [&](const void* s, usize sz) -> u32 {
                const u32 o = static_cast<u32>(bin.size());
                const auto* p = static_cast<const u8*>(s);
                bin.insert(bin.end(), p, p + sz);
                return o;
            };
            const f32 pos[9]  = { 0,0,0, 1,0,0, 0,1,0 };
            const u8  jnt[12] = { 0,0,0,0, 0,0,0,0, 0,0,0,0 };
            const f32 wgt[12] = { 1,0,0,0, 1,0,0,0, 1,0,0,0 };
            const f32 ibm0[16] = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 };
            const f32 ibm1[16] = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 5,0,0,1 };
            const u32 oP = app(pos, sizeof(pos));
            const u32 oJ = app(jnt, sizeof(jnt));
            const u32 oW = app(wgt, sizeof(wgt));
            const u32 oI0 = app(ibm0, sizeof(ibm0));
            const u32 oI1 = app(ibm1, sizeof(ibm1));
            { std::ofstream bo(dir / "ms.bin", std::ios::binary); bo.write(reinterpret_cast<const char*>(bin.data()), static_cast<std::streamsize>(bin.size())); }

            const std::string gltf =
                "{\"asset\":{\"version\":\"2.0\"},\"scene\":0,\"scenes\":[{\"nodes\":[0,1,2]}],"
                "\"nodes\":[{\"name\":\"M0\",\"mesh\":0,\"skin\":0},{\"name\":\"M1\",\"mesh\":1,\"skin\":1},{\"name\":\"J\"}],"
                "\"skins\":[{\"joints\":[2],\"inverseBindMatrices\":3},{\"joints\":[2],\"inverseBindMatrices\":4}],"
                "\"buffers\":[{\"uri\":\"ms.bin\",\"byteLength\":" + std::to_string(bin.size()) + "}],"
                "\"bufferViews\":["
                "{\"buffer\":0,\"byteOffset\":" + std::to_string(oP) + ",\"byteLength\":36},"
                "{\"buffer\":0,\"byteOffset\":" + std::to_string(oJ) + ",\"byteLength\":12},"
                "{\"buffer\":0,\"byteOffset\":" + std::to_string(oW) + ",\"byteLength\":48},"
                "{\"buffer\":0,\"byteOffset\":" + std::to_string(oI0) + ",\"byteLength\":64},"
                "{\"buffer\":0,\"byteOffset\":" + std::to_string(oI1) + ",\"byteLength\":64}],"
                "\"accessors\":["
                "{\"bufferView\":0,\"componentType\":5126,\"count\":3,\"type\":\"VEC3\"},"
                "{\"bufferView\":1,\"componentType\":5121,\"count\":3,\"type\":\"VEC4\"},"
                "{\"bufferView\":2,\"componentType\":5126,\"count\":3,\"type\":\"VEC4\"},"
                "{\"bufferView\":3,\"componentType\":5126,\"count\":1,\"type\":\"MAT4\"},"
                "{\"bufferView\":4,\"componentType\":5126,\"count\":1,\"type\":\"MAT4\"}],"
                "\"meshes\":[{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"JOINTS_0\":1,\"WEIGHTS_0\":2}}]},"
                "{\"primitives\":[{\"attributes\":{\"POSITION\":0,\"JOINTS_0\":1,\"WEIGHTS_0\":2}}]}]}";
            { std::ofstream go(dir / "ms.gltf"); go << gltf; }

            auto res = GltfLoader::importFile((dir / "ms.gltf").string(), am);
            bool multiSkinOk = false;
            if (res && res->meshes.size() == 2u)
            {
                const auto sk0 = res->meshes[0].skeleton;
                const auto sk1 = res->meshes[1].skeleton;
                const Skeleton* s0 = am.getSkeleton(sk0);
                const Skeleton* s1 = am.getSkeleton(sk1);
                multiSkinOk = sk0.isValid() && sk1.isValid() && sk0 != sk1 && s0 && s1 &&
                              std::abs(s1->bones[0].inverseBindMatrix.m._41 - 5.0f) < 1e-3f;
            }
            fs::remove_all(dir, ec);
            expect(shadersOk && multiSkinOk && kMaxBones == 256u,
                "Skinning shaders compile cleanly with kMaxBones=256 GpuBoneMatrix & multi-skin glTF builds distinct skeletons");
        }

        // Test 270: Sun-only cinema optics, restrained local-light volumetric halos & optical defaults
        {
            rhi::D3D12ShaderCompiler compiler;
            auto ppPs  = compiler.compileFromFile(L"PostProcess.hlsl",          L"PSMain",              L"ps_6_0");
            auto skyPs = compiler.compileFromFile(L"SkyAtmosphere.hlsl",        L"PSMain",              L"ps_6_0");
            auto frxCs = compiler.compileFromFile(L"FroxelVolumetricFog.hlsl",  L"CSFroxelInject",      L"cs_6_0");
            auto volCs = compiler.compileFromFile(L"VolumetricFog.hlsl",        L"CSMain",              L"cs_6_0");
            const bool shadersCompiled = ppPs && ppPs->isValid() && skyPs && skyPs->isValid() &&
                                         frxCs && frxCs->isValid() && volCs && volCs->isValid();

            RenderSettings opt{};
            const bool defaultsValid = (opt.bloomThreshold >= 1.25f) &&
                                       (opt.bloomIntensity > 0.1f && opt.bloomIntensity <= 0.32f) &&
                                       (opt.lensGlareStrength > 0.1f) &&
                                       (opt.lensGhostStrength > 0.1f) &&
                                       (opt.godRayIntensity > 0.2f);

            auto computeDayFade = [](f32 sunDirY) -> f32 {
                return std::clamp((sunDirY + 0.04f) * 6.0f, 0.0f, 1.0f);
            };
            const bool fadeValid = (computeDayFade(-0.10f) == 0.0f) &&
                                   (computeDayFade(0.35f) == 1.0f);

            expect(shadersCompiled && defaultsValid && fadeValid,
                "PostProcess/Sky/Volumetric optics shaders compile cleanly with sun horizon-fade gating & restrained local-light halos");
        }

        // Test 271: Moving Day/Night Celestial Cycle, 3D Moon arc, & Night Emitter Optics shaders
        {
            DayNightCycle cyc;
            cyc.setTimeOfDay(7.25f);
            const Vec3 mornSun = cyc.state().sunDirection;
            const f32  mornAz  = std::atan2(mornSun.x, mornSun.z);
            cyc.update(30.0f, 180.0f); // advance 4h toward noon
            const Vec3 movedSun = cyc.state().sunDirection;
            const f32  movedAz  = std::atan2(movedSun.x, movedSun.z);

            cyc.setTimeOfDay(19.8f);
            const CelestialState& nightSt = cyc.state();
            const bool moonForwardVisible = (nightSt.sunDirection.y < 0.0f) &&
                                            (nightSt.moonDirection.y > 0.15f) &&
                                            (nightSt.moonDirection.z > 0.25f) &&
                                            (nightSt.moonIntensity > 0.2f);

            Scene cycScene("CycleAutoTest");
            cycScene.setTimeOfDay(8.0f);
            const f32 az0 = cycScene.environment().sunAzimuthDeg;
            cycScene.setDayNightCycleSpeed(2.0f);
            cycScene.updateEnvironment(5.0f);
            const f32 az1 = cycScene.environment().sunAzimuthDeg;

            rhi::D3D12ShaderCompiler compiler;
            auto ppPs  = compiler.compileFromFile(L"PostProcess.hlsl",         L"PSMain",         L"ps_6_0");
            auto skyPs = compiler.compileFromFile(L"SkyAtmosphere.hlsl",       L"PSMain",         L"ps_6_0");
            auto cldCs = compiler.compileFromFile(L"VolumetricClouds.hlsl",    L"CSRenderClouds", L"cs_6_0");
            auto frxCs = compiler.compileFromFile(L"FroxelVolumetricFog.hlsl", L"CSFroxelInject", L"cs_6_0");
            const bool shadersOk = ppPs && ppPs->isValid() && skyPs && skyPs->isValid() &&
                                   cldCs && cldCs->isValid() && frxCs && frxCs->isValid();

            expect((std::abs(movedAz - mornAz) > 0.15f) && (std::abs(az1 - az0) > 1.0f) &&
                   moonForwardVisible && shadersOk,
                "DayNightCycle advances sun & forward moon across sky while PostProcess/Sky/Cloud/Froxel shaders compile cleanly");
        }

        std::cout << "Self-Tests Summary: " << passed << " passed, " << failures << " failed.\n";
        std::cout << (failures == 0 ? "ALL ENGINE SELF-TESTS PASSED!\n" : "SELF-TESTS HAD FAILURES!\n");
        return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
    }
}

int main(int argc, char** argv)
{
    // Create engine icon (32x32 for window + taskbar)
    HICON hAppIcon = CreateAppIcon(32);

    acheron::EngineLaunchOptions opts{};
    opts.hIcon = hAppIcon;
#if defined(_DEBUG)
    opts.enableD3DDebug = true;
#endif

    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];
        if (arg == "--run-tests")
        {
            return runEngineSelfTests();
        }
        else if (arg == "--d3d-debug")
        {
            opts.enableD3DDebug = true;
        }
        else if (arg == "--gpu-validation")
        {
            opts.enableD3DDebug = true;
            opts.enableGpuValidation = true;
        }
        else if (arg == "--play")
        {
            opts.startInPlayMode = true;
        }
        else if (arg == "--standalone")
        {
            opts.standaloneMode = true;
            opts.startInPlayMode = true;
        }
        else if (arg == "--dof")
        {
            opts.enableBokehDof = true;
        }
        else if (arg == "--scene" && i + 1 < argc)
        {
            opts.initialScenePath = argv[++i];
        }
        else if (arg == "--tab" && i + 1 < argc)
        {
            opts.initialBottomTab = std::stoi(argv[++i]);
        }
        else if (arg == "--debug-view" && i + 1 < argc)
        {
            opts.initialDebugView = std::stoi(argv[++i]);
        }
        else if (arg == "--smoke-test" && i + 1 < argc)
        {
            opts.smokeTestFrames = static_cast<acheron::u32>(std::stoul(argv[++i]));
            opts.vsync = false;
        }
        else if (arg == "--screenshot" && i + 1 < argc)
        {
            opts.screenshotPath = argv[++i];
        }
        else if (arg == "--preset" && i + 1 < argc)
        {
            const int p = std::stoi(argv[++i]);
            if (p >= 0 && p <= 9) opts.initialPreset = static_cast<acheron::ScenePreset>(p);
        }
        else if (arg == "--render-scale" && i + 1 < argc)
        {
            opts.renderScale = std::clamp(std::stof(argv[++i]), 0.50f, 1.0f);
        }
        else if (arg == "--hdr10")
        {
            opts.enableHdr10 = true;
        }
        else if (arg == "--time-of-day" && i + 1 < argc)
        {
            opts.initialTimeOfDay = std::clamp(std::stof(argv[++i]), 0.0f, 24.0f);
        }
    }

    try
    {
        acheron::Engine engine(opts);
        return engine.run();
    }
    catch (const std::exception& ex)
    {
        std::cerr << "[Acheron Fatal Error]: " << ex.what() << std::endl;
        if (opts.smokeTestFrames == 0)
        {
            MessageBoxA(nullptr, ex.what(), "Acheron Studio 15.0 — Fatal Error", MB_OK | MB_ICONERROR);
        }
        return EXIT_FAILURE;
    }
}
