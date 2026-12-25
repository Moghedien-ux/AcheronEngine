// T25.9: a small scene to try breakable things: --breaking-demo [pieces of the brick wall]. Not part of any game.
#include "EditorApp.h"
#include <format>

namespace acheron::editor
{
    using namespace acheron::world;

    void EditorApp::createBreakingDemoScene(u32 bricks)
    {
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        ecs::Registry& reg = m_scene.registry();
        const auto mat = [&](const char* name) { return m_assets->resolve(std::string("builtin://material/") + name, reflect::AssetKind::Material); };
        const auto dust = reflect::AssetRef{ m_assets->resolve("Content/Classes/Library/BreakDust.achclass", reflect::AssetKind::Class) };
        const auto sound = reflect::AssetRef{ m_assets->resolve("builtin://audio/impact", reflect::AssetKind::Audio) };

        reg.emplace<EnvironmentComponent>(m_scene.createEntity("Environment"));
        const EntityId sun = createLight(LightType::Directional);
        m_scene.transform(sun).rotation = Quat::fromEulerDegrees({ 42.0f, 35.0f, 0.0f });

        const auto box = [&](const std::string& name, const DVec3& at, const Vec3& size, const char* material, const char* made) {
            const EntityId e = createPrimitive(name, m_assets->cube, mat(material));
            m_scene.transform(e).position = at;
            m_scene.transform(e).scale = size;
            reg.emplace<ColliderComponent>(e).material = made;
            return e; };
        const auto breaks = [&](EntityId e, BreakPattern pattern, i32 pieces, f32 strength, f32 carries) -> BreakableComponent& {
            BreakableComponent& b = reg.emplace<BreakableComponent>(e);
            b.pattern = pattern; b.pieces = pieces; b.strength = strength; b.carries = carries; b.sound = sound; b.effect = dust;
            return b; };

        (void)box("Ground", { 0, -0.5, 0 }, { 80, 1, 80 }, "Rough Stone", "Stone");
        breaks(box("Brick Wall", { 0, 1.6, 6 }, { 7, 3.2f, 0.35f }, "Default", "Stone"), BreakPattern::Bricks, static_cast<i32>(bricks), 60.0f, 9.0f).inside.id = mat("Rough Stone");
        (void)breaks(box("Stone Wall", { 8.5, 1.5, 4 }, { 5, 3, 0.4f }, "Rough Stone", "Stone"), BreakPattern::Chunks, 70, 80.0f, 0.0f);
        for (i32 i = 0; i < 6; ++i)
        {
            const EntityId crate = box(std::format("Crate {}", i + 1), { -7.0 + (i % 3) * 1.05 + (i / 3) * 0.5, 0.5 + 1.0 * (i / 3), 4.0 }, { 1, 1, 1 }, "Wood", "Wood");
            (void)breaks(crate, BreakPattern::Splinters, 24, 12.0f, 0.0f);
            reg.emplace<RigidBodyComponent>(crate).mass = 25.0f;
        }
        const u64 thrower = m_assets->resolve("Content/Classes/Examples/Thrower.achclass", reflect::AssetKind::Class);
        const auto throws = [&](const char* name, const DVec3& at, f32 first, f32 wide) {
            const EntityId e = m_assets->classLibrary().spawn(m_scene, thrower, at);
            if (!m_scene.isValid(e)) return;
            m_scene.name(e) = name;
            auto& values = reg.get<entity::ClassInstanceComponent>(e).values;
            if (f32* v = values.find<f32>("first")) *v = bricks <= 60 ? first * 0.1f : first;  // the small one is for checks of few frames
            if (f32* v = values.find<f32>("wide")) *v = wide; };
        throws("Thrower At The Bricks", { 0, 1.5, -10 }, 1.0f, 2.0f);
        throws("Thrower At The Stone", { 8.5, 1.4, -10 }, 1.7f, 1.4f);
        throws("Thrower At The Crates", { -6.0, 0.9, -10 }, 2.2f, 0.6f);
        const EntityId camera = m_scene.createEntity("Camera");
        reg.emplace<CameraComponent>(camera).priority = 1;
        m_scene.transform(camera).position = { -1.5, 3.4, -8.5 };
        m_scene.transform(camera).rotation = Quat::fromEulerDegrees({ 8.0f, 8.0f, 0.0f });
        m_scene.updateTransforms();
        m_viewports[0].camera.position = { -1.5, 3.4, -8.5 };
        m_viewports[0].camera.yaw = 0.14f; m_viewports[0].camera.pitch = -0.14f;
    }
}
