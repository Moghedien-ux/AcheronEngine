// T25.1: a small stage to try the physics on: --physics-demo [bodies]. Not part of any game.
#include "EditorApp.h"
#include <algorithm>
#include <format>

namespace acheron::editor
{
    using namespace acheron::world;

    void EditorApp::createPhysicsDemoScene(u32 count)
    {
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        ecs::Registry& reg = m_scene.registry();
        content::AssetDatabase& assets = *m_assets;
        const auto mat = [&](const char* name) { return assets.resolve(std::string("builtin://material/") + name, reflect::AssetKind::Material); };
        const u64 colours[] = { mat("Copper"), mat("Gold"), mat("Blue Plastic"), mat("Prototype Grid") };

        reg.emplace<EnvironmentComponent>(m_scene.createEntity("Environment"));
        const EntityId sun = createLight(LightType::Directional);
        m_scene.transform(sun).rotation = Quat::fromEulerDegrees({ 48.0f, -35.0f, 0.0f });

        const auto make = [&](const std::string& name, u64 mesh, u64 material, const DVec3& at, const Vec3& scale, ColliderShape shape, f32 mass, const char* made = "") {  // mass < 0: stands still, 0: worked out
            const EntityId e = createPrimitive(name, mesh, material);
            m_scene.transform(e).position = at;
            m_scene.transform(e).scale    = scale;
            ColliderComponent& c = reg.emplace<ColliderComponent>(e);
            c.shape    = shape;
            c.material = made;
            if (mass >= 0.0f) reg.emplace<RigidBodyComponent>(e).mass = mass;
            return e;
        };
        const auto fixed = [&](const std::string& name, const DVec3& at, const Vec3& size, u64 material) { return make(name, assets.cube, material, at, size, ColliderShape::Box, -1.0f, "Stone"); };
        const auto place = [&](EntityId e) -> TransformComponent& { return m_scene.transform(e); };

        fixed("Floor", { 0, -0.5, 0 }, { 80, 1, 80 }, colours[3]);

        // A bowl of triangles and what falls into it
        const EntityId ring = make("Ring (Mesh)", assets.torus, colours[2], { -9, 0.9, 0 }, { 7, 7, 7 }, ColliderShape::Mesh, -1.0f, "Stone");
        (void)ring;
        for (u32 i = 0; i < 24; ++i)
        {
            const u64 mesh = i % 3 == 0 ? assets.cone : i % 3 == 1 ? assets.cylinder : assets.cube;
            const EntityId e = make(std::format("Hull {}", i), mesh, colours[i % 2], { -9.0 + 0.9 * (i % 4) - 1.35, 3.0 + 0.9 * (i / 4), 0.9 * (i % 3) - 0.9 }, { 0.7f, 0.7f, 0.7f }, ColliderShape::Hull, 0.0f, i % 2 ? "Metal" : "Wood");
            place(e).rotation = Quat::fromEulerDegrees({ 37.0f * i, 21.0f * i, 0 });
        }

        // A bridge of planks on ball joints, with a load
        const f64 bx = 0.0, bz = 6.0;
        fixed("Post A", { bx - 4.5, 1.0, bz }, { 1, 2, 2 }, colours[1]);
        fixed("Post B", { bx + 4.5, 1.0, bz }, { 1, 2, 2 }, colours[1]);
        EntityId before = ecs::kNullEntity;
        constexpr u32 kPlanks = 16;
        const f32 step = 8.0f / kPlanks;
        for (u32 i = 0; i < kPlanks; ++i)
        {
            const EntityId e = make(std::format("Plank {}", i), assets.cube, colours[0], { bx - 4.0 + step * (i + 0.5), 1.95, bz }, { step * 0.94f, 0.08f, 1.6f }, ColliderShape::Box, 12.0f, "Wood");
            JointComponent& j = reg.emplace<JointComponent>(e);
            j.kind   = JointKind::Hinge;
            j.axis   = { 0, 0, 1 };
            j.anchor = { -0.5f / 0.94f, 0, 0 };
            if (m_scene.isValid(before)) j.other.uuid = m_scene.uuid(before);
            if (i + 1 == kPlanks)
            {
                const EntityId hook = m_scene.createEntity("Hook", e);
                JointComponent& last = reg.emplace<JointComponent>(hook);
                last.kind   = JointKind::Ball;
                last.anchor = { 0.5f / 0.94f, 0, 0 };
            }
            before = e;
        }
        for (u32 i = 0; i < 5; ++i) make(std::format("Load {}", i), assets.sphere, colours[1], { bx - 1.6 + 0.8 * i, 3.2, bz }, { 0.6f, 0.6f, 0.6f }, ColliderShape::Sphere, 15.0f, "Stone");

        // A mill that a motor turns, a door with a spring, a weight on a spring, a lamp on a chain
        fixed("Mill Post", { 7, 1.5, -1.0 }, { 0.3f, 3, 0.3f }, colours[2]);
        const EntityId mill = make("Mill", assets.cube, colours[1], { 7, 2.6, -0.7 }, { 4.0f, 0.25f, 0.12f }, ColliderShape::Box, 30.0f);
        {
            JointComponent& j = reg.emplace<JointComponent>(mill);
            j.axis       = { 0, 0, 1 };
            j.motor      = true;
            j.motorSpeed = 90.0f;
            j.motorForce = 400.0f;
        }
        const EntityId door = make("Door", assets.cube, colours[0], { 3.6, 1.06, 0 }, { 1.0f, 2.1f, 0.06f }, ColliderShape::Box, 25.0f, "Wood");
        {
            JointComponent& j = reg.emplace<JointComponent>(door);
            j.anchor  = { -0.5f, 0, 0 };
            j.limited = true;
            j.low     = -110.0f;
            j.high    = 110.0f;
            j.spring  = 0.35f;
            j.springDamping = 0.5f;
            reg.get<RigidBodyComponent>(door).angularVelocity = { 0, 5, 0 };
        }
        const EntityId weight = make("Weight", assets.cube, colours[1], { 11, 3.0, 2 }, { 0.8f, 0.8f, 0.8f }, ColliderShape::Box, 40.0f);
        {
            JointComponent& j = reg.emplace<JointComponent>(weight);
            j.kind    = JointKind::Slider;
            j.axis    = { 0, 1, 0 };
            j.limited = true;
            j.low     = -2.4f;
            j.high    = 2.0f;
            j.spring  = 1.0f;
            j.springDamping = 0.03f;
        }
        before = ecs::kNullEntity;
        for (u32 i = 0; i < 12; ++i)
        {
            const bool lamp = i == 11;
            const EntityId e = make(lamp ? "Lamp" : std::format("Link {}", i), lamp ? assets.sphere : assets.cube, colours[lamp ? 1 : 0], { -3.0 + 0.25 * i + (lamp ? 0.2 : 0.0), 5.0, -4 }, lamp ? Vec3{ 0.6f, 0.6f, 0.6f } : Vec3{ 0.23f, 0.06f, 0.06f }, lamp ? ColliderShape::Sphere : ColliderShape::Box, lamp ? 20.0f : 1.0f);
            JointComponent& j = reg.emplace<JointComponent>(e);
            j.kind   = JointKind::Ball;
            j.anchor = { lamp ? -0.5f : -0.125f / 0.23f, 0, 0 };
            if (m_scene.isValid(before)) j.other.uuid = m_scene.uuid(before);
            before = e;
        }

        // Air that blows up a shaft
        const EntityId wind = m_scene.createEntity("Force Zone");
        place(wind).position = { 13, 3, -5 };
        ColliderComponent& zone = reg.emplace<ColliderComponent>(wind);
        zone.isTrigger   = true;
        zone.halfExtents = { 1.5f, 3.0f, 1.5f };
        ForceZoneComponent& force = reg.emplace<ForceZoneComponent>(wind);
        force.strength = 16.0f;
        force.falloff  = 0.6f;
        force.drag     = 0.8f;
        for (u32 i = 0; i < 6; ++i) make(std::format("Foam {}", i), assets.sphere, colours[2], { 12.4 + 0.6 * (i % 3), 0.5 + 0.5 * (i / 3), -5 }, { 0.4f, 0.4f, 0.4f }, ColliderShape::Sphere, 0.0f, "Foam");

        // A wall of bricks and a fast ball through it; more bricks behind if asked for
        for (u32 i = 0; i < count; ++i)
        {
            const u32 wall = i / 200, k = i % 200, row = k / 10;
            const f32 shift = row % 2 ? 0.25f : 0.0f;
            make(std::format("Brick {}", i), assets.cube, colours[(k * 7 + row) % 2], { -2.5 + 0.505 * (k % 10) + shift + 6.0 * (wall % 5) - 12.0 * (wall >= 1), 0.125 + 0.251 * row, -9.0 - 2.2 * (wall / 5) }, { 0.5f, 0.25f, 0.25f }, ColliderShape::Box, 0.0f, "Stone");
        }
        const EntityId ball = make("Ball", assets.sphere, colours[1], { 0.1, 2.2, 4.0 }, { 0.5f, 0.5f, 0.5f }, ColliderShape::Sphere, 0.0f, "Metal");
        reg.get<RigidBodyComponent>(ball).linearVelocity = { 0, 2.0f, -45.0f };

        m_scene.updateTransforms();
        for (ViewportPane& vp : m_viewports) vp.cameraCut = true;
        m_scenePath.clear();
        m_viewports[0].camera.position = { 2.0, 6.5, 17.0 };
        m_viewports[0].camera.yaw      = kPi;
        m_viewports[0].camera.pitch    = -0.28f;
        notify("Loaded the physics demo: press Play");
    }
}
