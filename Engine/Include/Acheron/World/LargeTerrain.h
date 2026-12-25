#pragma once
// =====================================================================================
// T11.1: LargeTerrainComponent on the CPU - opening or generating the tiles, height queries, sculpting,
// and the edits file next to the scene. The renderer's half is Engine/Source/Render/TerrainSystem.
// A large terrain is axis-aligned and unscaled: only the entity's position counts (the world's centre,
// height 0). One per scene.
// =====================================================================================

#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/World/Scene.h>
#include <filesystem>
#include <algorithm>

namespace acheron::world
{
    // Opens the tiles of every large terrain; missing ones are generated for `budgetMs` per call (< 0: to the end).
    void updateLargeTerrains(Scene& scene, content::AssetDatabase& assets, gfx::GfxDevice& device, f64 budgetMs = 12.0);

    [[nodiscard]] DVec3 largeTerrainCorner(const LargeTerrainComponent& tc, const TransformComponent& t);  // lowest x and z, height 0
    [[nodiscard]] f32 largeTerrainExtent(const LargeTerrainComponent& tc);                                  // m per side

    // World space. False outside the terrain or without tiles.
    [[nodiscard]] bool sampleLargeTerrain(const LargeTerrainComponent& tc, const TransformComponent& t, f64 wx, f64 wz, f32& height, Vec3& normal);
    [[nodiscard]] bool raycastLargeTerrain(const LargeTerrainComponent& tc, const TransformComponent& t, const DVec3& origin, const Vec3& dir, f32 maxDistance, f32& distance, bool closed = false);
    // XYZ relative to origin, W half width. One point represents a lake.
    void waterCurve(Scene&, ecs::EntityId, DVec3 origin, std::vector<Vec4>& knots, std::vector<Vec4>& points, std::vector<float>* flight=nullptr);
    void carveWater(Scene&, ecs::EntityId, ecs::EntityId joinLake=ecs::kNullEntity);

    // Road-mask coordinates (x,z,radius,unused). A zero-length capsule covers a lake.
    template<class F> void eachWaterBank(Scene& scene, DVec3 corner, std::vector<Vec4>& knots, F use)
    {
        scene.registry().each<RiverComponent>([&](ecs::EntityId e, RiverComponent& river) {
            knots.clear();
            for (auto child : scene.childrenOf(e))
            {
                const auto& t=scene.transform(child);
                auto p=(t.worldPosition-corner).toFloat();
                float radius=std::clamp(0.5f*t.scale.x*river.width,0.5f,100.f);
                knots.emplace_back(p.x,p.z,radius*0.75f+1.15f,0.f);
            }
            if (knots.size()>1) use(e.index);
        });
        scene.registry().each<LakeComponent>([&](ecs::EntityId e, LakeComponent& lake) {
            auto p=(scene.transform(e).worldPosition-corner).toFloat();
            knots.assign(2,Vec4(p.x,p.z,std::clamp(lake.radius,2.f,500.f)*0.84f+1.15f,0.f));
            use(e.index);
        });
    }

    template<class F> void eachWaterfall(Scene& scene, F use)
    {
        scene.registry().each<RiverComponent>([&](ecs::EntityId river, RiverComponent& r) {
            const auto& children=scene.childrenOf(river);
            for (usize j=1;j<children.size();++j)
            {
                auto& foot=scene.transform(children[j]);
                const auto drop=scene.transform(children[j-1]).worldPosition-foot.worldPosition;
                if (drop.y>1 && drop.y>0.6*std::hypot(drop.x,drop.z))
                    use(children[j],foot,r.width*foot.scale.x);
            }
        });
    }
    void applyLargeTerrainBrush(LargeTerrainComponent& tc, const TransformComponent& t, const DVec3& hit, f32 dt);
    void cutLargeTerrain(LargeTerrainComponent& tc, const TransformComponent& t, const DVec3& center, f32 radius, bool open = true);  // T26.10: a round hole, or fills it

    // <scene>_<entity uuid>.achterrain
    void saveTerrainEdits(Scene& scene, const std::filesystem::path& scenePath);
    [[nodiscard]] u64 packageTerrains(const Scene& scene, const std::filesystem::path& outDir, std::string& error);  // bytes copied to <outDir>\Terrain

    // Undo and play mode rebuild the scene from text: the open tiles, sculpted ones included, move over by entity uuid.
    using TerrainStores = std::vector<std::pair<u64, std::shared_ptr<content::TerrainStore>>>;
    [[nodiscard]] TerrainStores openTerrainStores(const Scene& scene);
    void giveTerrainStores(Scene& scene, const TerrainStores& stores);
    void loadTerrainEdits(Scene& scene, const std::filesystem::path& scenePath);  // applied as soon as the tiles are open
}
