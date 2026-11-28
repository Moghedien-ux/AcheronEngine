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
#include <Acheron/RHI/D3D12ShaderCompiler.h>
#include <Acheron/Scene/SceneSerializer.h>
#include <Acheron/Scripting/ConduitGraph.h>
#include <Acheron/Shaders/PrismGraph.h>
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
        auto expect = [&](bool cond, const char* msg) {
            if (!cond)
            {
                std::cerr << "[TEST FAIL] " << msg << "\n";
                ++failures;
            }
            else
            {
                std::cout << "[TEST PASS] " << msg << "\n";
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

        // 3. JSON Parser test (powers glTF 2.0 / GLB loader)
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
        else if (arg == "--tab" && i + 1 < argc)
        {
            opts.initialBottomTab = std::stoi(argv[++i]);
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
            MessageBoxA(nullptr, ex.what(), "Acheron Studio — Fatal Error", MB_OK | MB_ICONERROR);
        }
        return EXIT_FAILURE;
    }
}
