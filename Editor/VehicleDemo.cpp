// T25.2: a small stage to try vehicles on: --vehicle-demo [0-3: whose camera, 0 = none]. Not part of any game.
#include "EditorApp.h"
#include <Acheron/Entity/EntityClass.h>
#include <format>

namespace acheron::editor
{
    using namespace acheron::world;

    void EditorApp::createVehicleDemoScene(u32 view)
    {
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        ecs::Registry& reg = m_scene.registry();
        content::AssetDatabase& assets = *m_assets;
        const auto mat = [&](const char* name) { return assets.resolve(std::string("builtin://material/") + name, reflect::AssetKind::Material); };
        const u64 grid = mat("Prototype Grid"), stone = mat("Rough Stone"), copper = mat("Copper");

        reg.emplace<EnvironmentComponent>(m_scene.createEntity("Environment"));
        const EntityId sun = createLight(LightType::Directional);
        m_scene.transform(sun).rotation = Quat::fromEulerDegrees({ 42.0f, -35.0f, 0.0f });

        const auto fixed = [&](const std::string& name, const DVec3& at, const Vec3& size, u64 material, const Vec3& degrees = {}) {
            const EntityId e = createPrimitive(name, assets.cube, material);
            m_scene.transform(e).position = at;
            m_scene.transform(e).scale    = size;
            m_scene.transform(e).rotation = Quat::fromEulerDegrees(degrees);
            reg.emplace<ColliderComponent>(e).material = "Stone";
            return e;
        };
        // Ground with a basin of 80 x 80 m
        fixed("Ground South", { 0, -0.5, -100 }, { 400, 1, 200 }, grid);
        fixed("Ground North", { 0, -0.5, 230 }, { 400, 1, 300 }, grid);
        fixed("Ground West", { -120, -0.5, 40 }, { 160, 1, 80 }, grid);
        fixed("Ground East", { 120, -0.5, 40 }, { 160, 1, 80 }, grid);
        fixed("Basin", { 0, -6.5, 40 }, { 82, 1, 82 }, stone);
        for (u32 i = 0; i < 4; ++i) fixed(std::format("Bank {}", i), { i < 2 ? (i ? 40.5 : -40.5) : 0.0, -3.5, i < 2 ? 40.0 : (i == 2 ? -0.5 : 80.5) }, i < 2 ? Vec3{ 1, 5, 82 } : Vec3{ 82, 5, 1 }, stone);
        const EntityId lake = m_scene.createEntity("Lake");
        m_scene.transform(lake).position = { 0, -0.7, 40 };
        LakeComponent& water = reg.emplace<LakeComponent>(lake);
        water.radius = 57.0f;
        water.level  = 0.0f;
        water.depth  = 5.5f;

        // Things in the way
        fixed("Ramp", { -14, 0.55, -30 }, { 4, 0.3f, 9 }, copper, { -12, 0, 0 });
        for (u32 i = 0; i < 6; ++i) fixed(std::format("Bump {}", i), { 14.0, 0.0, -48.0 + 3.0 * i }, { 5, 0.16f, 0.6f }, copper);
        for (u32 i = 0; i < 12; ++i)
        {
            const EntityId e = createPrimitive(std::format("Crate {}", i), assets.cube, i % 2 ? copper : stone);
            m_scene.transform(e).position = i < 6 ? DVec3{ -14.0 - 0.55 + 1.1 * (i % 2), 0.5 + 1.01 * (i / 2), 2.0 - 20.0 } : DVec3{ -14.0 + 4.0 * (i - 6), 0.6, 26.0 + 3.0 * (i % 3) };
            reg.emplace<ColliderComponent>(e).material = "Wood";
            reg.emplace<RigidBodyComponent>(e).mass = 150.0f + 130.0f * (i % 6);
        }

        const auto spawn = [&](const char* name, const DVec3& at, f32 yaw) { return assets.classLibrary().spawn(m_scene, assets.resolve(std::string("Content/Classes/Library/") + name + ".achclass", reflect::AssetKind::Class), at, Quat::fromEulerDegrees({ 0, yaw, 0 })); };
        const EntityId car = spawn("Car", { 3, 0.05, -40 }, 0), boat = spawn("Boat", { 6, -0.7, 22 }, 20), glider = spawn("Glider", { -30, 22, -60 }, 25);
        (void)spawn("Player", { -1, 0.05, -40 }, 90);
        // Driven by nobody: the levers stay where they are until somebody gets in.
        u32 number = 0;
        for (const EntityId e : { car, boat, glider })
        {
            ++number;
            if (!m_scene.isValid(e)) continue;
            VehicleComponent& v = reg.get<VehicleComponent>(e);
            v.throttle = number == 1 ? 0.45f : number == 2 ? 0.8f : 0.7f;
            v.steer    = number == 1 ? 0.55f : number == 2 ? 0.45f : 0.0f;
            if (number == 3) { reg.get<RigidBodyComponent>(e).linearVelocity = m_scene.transform(e).rotation.rotate({ 0, 0, 32 }); v.roll = 0.06f; v.pitch = 0.1f; }
            if (number == view) if (auto* c = reg.tryGet<CameraComponent>(entity::ClassLibrary::part(m_scene, e, "View"))) c->priority = 20;
        }

        m_scene.updateTransforms();
        for (ViewportPane& vp : m_viewports) vp.cameraCut = true;
        m_scenePath.clear();
        m_viewports[0].camera.position = { -6.0, 9.0, -64.0 };
        m_viewports[0].camera.yaw      = 0.12f;
        m_viewports[0].camera.pitch    = -0.2f;
        notify("Loaded the vehicle demo: press Play, E gets in and out");
    }
}
