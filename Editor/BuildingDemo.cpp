// T25.3: a small level made with nothing but the building tools: --building-demo [so many blocks in rows beside it]. Not part of any game.
#include "EditorApp.h"
#include <Acheron/World/Foliage.h>
#include <Acheron/World/Terrain.h>
#include <cmath>
#include <format>

namespace acheron::editor
{
    using namespace acheron::world;

    void EditorApp::createBuildingDemoScene(u32 blocks)
    {
        m_scene.clear();
        m_selected = ecs::kNullEntity;
        ecs::Registry& reg = m_scene.registry();
        const auto mat = [&](const char* name) { return m_assets->resolve(std::string("builtin://material/") + name, reflect::AssetKind::Material); };

        reg.emplace<EnvironmentComponent>(m_scene.createEntity("Environment"));
        const EntityId sun = createLight(LightType::Directional);
        m_scene.transform(sun).rotation = Quat::fromEulerDegrees({ 38.0f, -50.0f, 0.0f });
        const EntityId land = m_scene.createEntity("Terrain");
        TerrainComponent& t = reg.emplace<TerrainComponent>(land);
        t.maxHeight      = 6.0f;
        t.noiseFrequency = 0.014f;
        t.roughness      = 0.35f;
        m_scene.updateTransforms();
        updateSceneTerrains(m_scene, *m_assets, *m_device);

        const auto ground = [&](f64 x, f64 z) { SurfaceHit h; return surfaces().cast({ x, 100, z }, { 0, -1, 0 }, 500.0f, h) ? h.point : DVec3{ x, 0, z }; };
        m_make.rays.reset();
        std::vector<Vec3> way;
        for (const Vec2& p : { Vec2{ -52, -14 }, Vec2{ -30, -8 }, Vec2{ -12, -13 }, Vec2{ 6, -9 }, Vec2{ 22, 4 }, Vec2{ 28, 24 }, Vec2{ 20, 50 } }) way.push_back(ground(p.x, p.y).toFloat());
        (void)createCurve(CurveKind::Road, ecs::kNullEntity, way);

        // A house beside it: two rooms' worth of walls, a roof, steps to the door
        const DVec3 at = ground(0, 8);
        const EntityId house = createRoom("House", { 8, 3, 6 }, 0.3f);
        m_scene.transform(house).position = at + DVec3{ 0, 0.35, 0 };
        m_scene.transform(house).rotation = Quat::fromEulerDegrees({ 0, 12, 0 });
        (void)createBlock("Base", BlockShape::Box, { 9.4f, 3.0f, 7.4f }, house, { 0, -3.0, 0 });
        (void)createBlock("Roof", BlockShape::Roof, { 9.6f, 2.4f, 7.8f }, house, { 0, 3.2, 0 });
        (void)createBlock("Steps", BlockShape::Stairs, { 1.8f, 1.0f, 1.6f }, house, { 0, -0.8, -4.2 });
        for (const EntityId e : m_scene.childrenOf(house))
            if (auto* mr = reg.tryGet<MeshRendererComponent>(e)) mr->material.id = m_scene.name(e) == "Roof" || m_scene.name(e) == "Floor" ? mat("Wood") : m_scene.name(e) == "Base" || m_scene.name(e) == "Steps" ? mat("Rough Stone") : m_assets->defaultMaterial;
        for (const f64 s : { -1.0, 1.0 }) (void)createBlock("Column", BlockShape::Column, { 0.3f, 3.0f, 0.3f }, house, { s * 1.3, 0.2, -4.0 });

        way.clear();
        for (const Vec2& p : { Vec2{ -9, -1 }, Vec2{ -11, 8 }, Vec2{ -9, 18 }, Vec2{ 2, 21 }, Vec2{ 12, 18 }, Vec2{ 12, 6 }, Vec2{ 9, 0 } }) way.push_back(ground(p.x, p.y).toFloat());
        (void)createCurve(CurveKind::Fence, ecs::kNullEntity, way);
        way.clear();
        for (const Vec2& p : { Vec2{ 1.2f, 2.6f }, Vec2{ 2.6f, -1.5f }, Vec2{ 2.0f, -8.0f } }) way.push_back(ground(p.x, p.y).toFloat());
        (void)createCurve(CurveKind::Path, ecs::kNullEntity, way);
        m_scene.updateTransforms();
        m_build.update(m_scene, *m_assets, true);

        // The wood behind it, with strokes of the brush
        const EntityId without[] = { house, m_scene.findByName("Fence") };
        const SurfaceRays rays(m_scene, without);
        u32 chance = 77;
        const auto stroke = [&](const char* kind, std::initializer_list<Vec2> places, f32 radius, u32 tries) {
            const EntityId e = createPlant(kind);
            FoliageComponent& f = reg.get<FoliageComponent>(e);
            for (const Vec2& p : places) (void)paintPlants(f, &rays, { ground(p.x, p.y), { 0, 1, 0 }, radius, f.spacing, tries, false }, chance);
            for (const Vec3& p : { Vec3{ 0, 0, 8 }, Vec3{ 2, 0, -2 } }) (void)paintPlants(f, nullptr, { ground(p.x, p.z), {}, p.z > 0 ? 6.5f : 1.6f, 0, 0, true }, chance);
            if (const SplineCurve road = splineOf(m_scene, m_scene.findByName("Road")); road.parts() > 0)  // not on the road
                for (f32 d = 0.0f; d < road.length; d += 1.5f) (void)paintPlants(f, nullptr, { DVec3(road.at(d).position), {}, 3.4f, 0, 0, true }, chance);
            storePlants(f);
            return e; };
        (void)stroke("Fir", { { -30, 20 }, { -20, 32 }, { -5, 38 }, { 8, 42 }, { -40, 38 } }, 11.0f, 60);
        (void)stroke("Birch", { { 40, -8 }, { 42, 6 }, { -38, 6 }, { -18, 26 } }, 9.0f, 30);
        (void)stroke("Fern", { { -30, 20 }, { -20, 32 }, { -5, 38 }, { 40, -8 } }, 11.0f, 150);
        (void)stroke("Grass", { { -15, -2 }, { 18, -8 }, { 22, 12 }, { -20, 10 }, { 0, -20 }, { 0, 28 }, { -3, 3 }, { 7, 14 } }, 12.0f, 1400);
        (void)stroke("Boulder", { { 20, -18 }, { -26, -20 }, { 34, 14 } }, 7.0f, 5);

        for (u32 i = 0; i < blocks; ++i) (void)createBlock(std::format("Block {}", i), static_cast<BlockShape>(i % 5), { 2.0f, 1.0f + 0.5f * static_cast<f32>(i % 7), 2.0f }, ecs::kNullEntity, { 70.0 + 3.0 * (i % 40), 0.0, -60.0 + 3.0 * (i / 40) });

        // Something that goes round on its own
        const EntityId cart = createBlock("Cart", BlockShape::Box, { 1.4f, 1.0f, 2.4f });
        SplineFollowerComponent& f = reg.emplace<SplineFollowerComponent>(cart);
        f.spline.uuid = m_scene.uuid(m_scene.findByName("Road"));
        f.speed       = 6.0f;
        f.atEnd       = SplineEnd::Return;
        f.offset      = { 1.2f, 0.1f, 0.0f };
        reg.get<MeshRendererComponent>(cart).material.id = mat("Copper");
        m_scene.transform(cart).position = DVec3(way.back());

        const EntityId player = spawnPlayer({}, 0.0f, true);
        m_scene.transform(player).position = ground(4, -4) + DVec3{ 0, 0.05, 0 };

        m_scene.updateTransforms();
        select(ecs::kNullEntity);
        for (ViewportPane& vp : m_viewports) vp.cameraCut = true;
        m_scenePath.clear();
        m_viewports[0].camera.position = ground(-20, -24) + DVec3{ 0, 9, 0 };
        m_viewports[0].camera.yaw      = 0.62f;
        m_viewports[0].camera.pitch    = -0.22f;
        notify("Loaded the building demo");
    }
}
