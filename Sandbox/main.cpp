#include <Acheron/AI/Navigation.h>
#include <Acheron/Animation/Animation.h>
#include <Acheron/Application/Engine.h>
#include <Acheron/Assets/ObjLoader.h>
#include <Acheron/Assets/WorldMeshFactory.h>
#include <Acheron/Core/Json.h>
#include <Acheron/Core/Logger.h>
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
#include <Acheron/World/WorldPartition.h>
#include <Windows.h>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>

namespace
{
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

        std::cout << "Self-Tests Summary: " << passed << " passed, " << failures << " failed.\n";
        std::cout << (failures == 0 ? "ALL ENGINE SELF-TESTS PASSED!\n" : "SELF-TESTS HAD FAILURES!\n");
        return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
    }
}

int main(int argc, char** argv)
{
    acheron::EngineLaunchOptions opts{};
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
            MessageBoxA(nullptr, ex.what(), "Acheron Studio 10.0 — Fatal Error", MB_OK | MB_ICONERROR);
        }
        return EXIT_FAILURE;
    }
}
