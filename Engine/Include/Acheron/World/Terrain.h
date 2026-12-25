#pragma once
// =====================================================================================
// Terrain — chunked heightfield terrain with 4-layer splatmap (Grass/Rock/Dirt/Snow),
// real-time viewport brush sculpting & painting, meshlet/LOD chunks, and exact height/
// normal/raycast queries shared by Physics, Foliage, and Studio brushes.
// =====================================================================================

#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/World/Scene.h>

namespace acheron::world
{
    // Generates or rebuilds chunk meshes + splat texture for every dirty TerrainComponent in `scene`.
    void updateSceneTerrains(Scene& scene, content::AssetDatabase& assets, gfx::GfxDevice& device);

    // Exact bilinear height & central-difference normal queries in world space.
    [[nodiscard]] f32 sampleTerrainHeight(const TerrainComponent& tc, const Mat4& world, f32 wx, f32 wz);
    [[nodiscard]] Vec3 sampleTerrainNormal(const TerrainComponent& tc, const Mat4& world, f32 wx, f32 wz);

    // Searches `scene` for the first TerrainComponent overlapping (wx, wz).
    [[nodiscard]] bool sampleSceneTerrain(const Scene& scene, f64 wx, f64 wz, f32& outHeight, Vec3& outNormal);  // T10.1: double world xz

    // T26.10: the ground for something whose feet are (or were, one step ago) at `feet`. The same, but in a hole and in a cave - more than
    // kUnderLand below the surface of a terrain that has holes - there is none: height kNoGround. False: no terrain at this place at all.
    inline constexpr f32 kUnderLand = 1.0f, kNoGround = -1.0e6f;
    [[nodiscard]] bool groundFor(const Scene& scene, const DVec3& feet, f32& outHeight, Vec3& outNormal);

    // Ray-terrain intersection (stepped march + binary refinement) for viewport sculpting brushes.
    [[nodiscard]] bool raycastTerrain(const TerrainComponent& tc, const Mat4& world, const Vec3& origin, const Vec3& dir, Vec3& outHit);

    // Applies the active sculpt or layer paint brush around `hitWorld` and updates affected chunks.
    void applyTerrainBrush(TerrainComponent& tc, const Mat4& world, const Vec3& hitWorld, f32 dt,
                           content::AssetDatabase& assets, gfx::GfxDevice& device);
}
