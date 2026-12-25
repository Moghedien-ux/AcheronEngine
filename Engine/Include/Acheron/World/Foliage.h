#pragma once
// =====================================================================================
// Foliage — procedural botanical meshes (grass clumps, pine trees, bushes, boulders),
// height/slope-masked scatter over Terrain or ground, interactive paint/erase, and
// GPU-instanced rendering with vertex wind sway.
// =====================================================================================

#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/World/Scene.h>
#include <span>

namespace acheron::world
{
    class SurfaceRays;

    inline constexpr u32 kMaxFoliageInstances = 65536;  // per component

    struct BuiltinFoliageIds
    {
        u64 grassMesh{ 0 };
        u64 pineMesh{ 0 };
        u64 bushMesh{ 0 };
        u64 boulderMesh{ 0 };
        u64 grassMaterial{ 0 };
        u64 pineMaterial{ 0 };
        u64 rockMaterial{ 0 };
    };

    BuiltinFoliageIds registerBuiltinFoliage(content::AssetDatabase& assets);

    // Rebuilds scatter transforms for any dirty FoliageComponent in `scene`.
    void updateSceneFoliage(Scene& scene);

    // T25.3: plants and props placed by hand. A stroke of the brush puts new ones within `radius` of `at`, at least `spacing` from
    // each other, on the surfaces of `rays`; or takes away those within. storePlants() writes them into the component for saving.
    struct PlantBrush { DVec3 at{}; Vec3 normal{ 0, 1, 0 }; f32 radius{ 3.0f }, spacing{ 1.5f }; u32 tries{ 12 }; bool erase{ false }; };
    u32 paintPlants(FoliageComponent& fc, const SurfaceRays* rays, const PlantBrush& brush, u32& chance);  // how many came or went
    void storePlants(FoliageComponent& fc);

    // Trunks of painted plants within `reach`, added to `out`.
    void nearPlantTrunks(const Scene& scene, const DVec3& at, f32 reach, std::vector<Scene::Trunk>& out);
    [[nodiscard]] std::string checkPlants();  // self-test; empty = fine
}
