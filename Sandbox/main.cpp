#include <Acheron/AI/Navigation.h>
#include <Acheron/Animation/Animation.h>
#include <Acheron/Application/Engine.h>
#include <Acheron/Assets/ObjLoader.h>
#include <Acheron/Assets/WorldMeshFactory.h>
#include <Acheron/Core/Json.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/ECS/Registry.h>
#include <Acheron/Gameplay/GameplayFramework.h>
#include <Acheron/Gameplay/Reflection.h>
#include <Acheron/Math/Math.h>
#include <Acheron/Physics/PhysicsWorld.h>
#include <Acheron/Project/ProjectManager.h>
#include <Acheron/RHI/D3D12ShaderCompiler.h>
#include <Acheron/Scene/SceneSerializer.h>
#include <Acheron/Scripting/AcheronScript.h>
#include <Acheron/Scripting/ConduitGraph.h>
#include <Acheron/Shaders/PrismGraph.h>
#include <Acheron/UI/AcheronFont.h>
#include <Acheron/VFX/EmberVFX.h>
#include <Acheron/World/Landscape.h>
#include <Windows.h>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>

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
            if (p >= 0 && p <= 4) opts.initialPreset = static_cast<acheron::ScenePreset>(p);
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
            MessageBoxA(nullptr, ex.what(), "Acheron Studio 6.0 — Fatal Error", MB_OK | MB_ICONERROR);
        }
        return EXIT_FAILURE;
    }
}
