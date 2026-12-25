#pragma once
// =====================================================================================
// T13.1: the test creature of phase 13, made in code: a furred, upright, monkey-like humanoid.
// The body is one signed distance field (smooth unions of muscles and bones). The same field gives
// the mesh, the skin weights and every texture. Docs/Graphics/Phase13.md.
// =====================================================================================

#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/World/Fur.h>
#include <Acheron/World/Scene.h>

namespace acheron::world
{
    inline constexpr const char* kCreatureMesh     = "builtin://mesh/creature";
    inline constexpr const char* kCreatureEyesMesh = "builtin://mesh/creature_eyes";
    inline constexpr const char* kCreatureSkin     = "builtin://material/Creature Skin";
    inline constexpr const char* kCreatureEye      = "builtin://material/Creature Eye";
    inline constexpr const char* kCreatureSkeleton = "builtin://skeleton/creature";
    inline constexpr const char* kCreatureIdle     = "builtin://anim/creature_idle";
    inline constexpr const char* kCreatureWalk     = "builtin://anim/creature_walk";
    inline constexpr const char* kCreatureTeeth     = "builtin://mesh/creature_teeth";  // T13.6
    inline constexpr const char* kCreatureTongue    = "builtin://mesh/creature_tongue";
    inline constexpr const char* kCreatureEnamel    = "builtin://material/Creature Enamel";
    inline constexpr const char* kCreatureTongueSkin = "builtin://material/Creature Tongue";
    inline constexpr const char* kCreatureCape     = "builtin://mesh/creature_cape";  // T13.5

    // `detail` 1 = as shipped; 2 = cells twice as large (quick tests).
    [[nodiscard]] content::MeshData makeCreatureBody(f32 detail = 1.0f);
    [[nodiscard]] content::MeshData makeCreatureEyes();
    [[nodiscard]] content::MeshData makeCreatureMouth(bool tongue);  // T13.6: or the teeth
    [[nodiscard]] content::SkeletonAsset makeCreatureSkeleton();
    // T13.5: a cape laid over its shoulders, both sides, skinned. `freedom` gets one value per vertex (Cloth.h).
    [[nodiscard]] content::MeshData makeCreatureCape(std::vector<f32>* freedom = nullptr);
    [[nodiscard]] std::string checkCreatureCape();

    // Made the first time a scene uses them (as loadReferencedTrees). Call once a frame, before animation and renderer.
    void loadReferencedCreature(Scene& scene, content::AssetDatabase& assets);
    // The same for one mesh, material, skeleton or clip id; false = not a part of the creature.
    bool loadBuiltinCreature(content::AssetDatabase& assets, u64 id);
    // The whole creature: a parent with a body and an eyes entity. `walk` picks the clip.
    ecs::EntityId spawnCreature(Scene& scene, content::AssetDatabase& assets, const Vec3& position, f32 yawDegrees, bool walk, bool cape = false);
    // How its fur lies, how long it is and what colour it has at a place of the body (T13.3). Bare on face, ears, palms and soles.
    [[nodiscard]] FurPoint creatureFur(const Vec3& position, const Vec3& normal, f32 chance);
    // Self-test: same twice, closed, valid weights, charts inside the atlas. Empty = fine.
    [[nodiscard]] std::string checkCreature();
    // T13.6: its expressions (morph targets of the body mesh) move the face without tearing it, and the lids shut.
    [[nodiscard]] std::string checkCreatureFace();
}
