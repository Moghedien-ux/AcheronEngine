#pragma once
// =====================================================================================
// T21.6: what fighting is made of, for scripts, graphs and C++ alike. Docs/Gameplay/Phase21.md, section T21.6.
//   * Layers: a stance and actions on top of whatever pose a character has (AnimLayer).
//   * Attack windows: events "<name>_start" and "<name>_end" of the action's clip. They are worked out from the time of the
//     action, so an attack that is cut short closes its window by itself.
//   * Hit volumes, swept from frame to frame, against the limbs of characters and against colliders.
//   * Hit stop, blows that a spring takes back, things in the hand.
//   * Attributes and effects that change them for a while.
// "Character" below: the entity with the CharacterController, or the topmost one if there is none.
// =====================================================================================

#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/World/Scene.h>
#include <string>
#include <string_view>
#include <vector>

namespace acheron::world
{
    [[nodiscard]] EntityId characterOf(const Scene& scene, EntityId e);

    // ---- layers ----
    struct PlayOptions
    {
        AnimLayer::Slot slot{ AnimLayer::Action };
        std::string_view bone{};     // this one and all below it; empty = the whole body
        f32 rate{ 1.0f };
        f32 fadeIn{ 0.10f }, fadeOut{ 0.18f };
        bool stays{ false };         // keeps its last frame until something else plays
    };
    // On all skinned meshes of the character. The number of this playing; 0 = there is no such clip or mesh.
    u32 playLayer(Scene& scene, content::AssetDatabase& assets, EntityId character, u64 clip, const PlayOptions& options);
    void stopLayer(Scene& scene, EntityId character, AnimLayer::Slot slot, f32 fadeOut = 0.18f);
    [[nodiscard]] const AnimLayer* playingLayer(const Scene& scene, EntityId character, AnimLayer::Slot slot);  // null = none, or it is on its way out
    void advanceLayers(SkinnedMeshComponent& mesh, const content::AssetDatabase& assets, f32 step);             // once a frame, by updateSceneAnimations
    [[nodiscard]] bool layerCrossed(const AnimLayer& layer, const content::AnimClipAsset& clip, f32 time);      // in this frame
    [[nodiscard]] bool windowOpen(const content::AnimClipAsset& clip, std::string_view window, f32 before, f32 time);

    // ---- reactions ----
    void holdStill(Scene& scene, EntityId character, f32 seconds);
    // `direction` in the world: where the blow goes. `degrees`: how far the bone gives way at most, about.
    void joltBone(Scene& scene, const content::AssetDatabase& assets, EntityId character, std::string_view bone, const Vec3& direction, f32 degrees);

    // ---- T23.3: what characters wear hides the body below it (EquipmentComponent), once a frame ----
    inline constexpr u64 kNothingShown = ~0ull;
    void updateEquipment(Scene& scene, content::AssetDatabase& assets, bool wait);  // wait: for pictures that must be the same every time
    [[nodiscard]] u64 bodyOfCovered(std::string_view path);  // the mesh that a mesh without its covered parts was made from, 0 = it is none

    // ---- things on bones (AttachToBoneComponent), by updateSceneAnimations ----
    [[nodiscard]] Quat rotationOf(const Mat4& m);  // of a matrix that also scales
    void gripAttachments(Scene& scene, const content::AssetDatabase& assets);   // before the poses
    void placeAttachments(Scene& scene, const content::AssetDatabase& assets);  // after them

    // ---- hits ----
    struct HitEvent
    {
        EntityId volume{ ecs::kNullEntity };
        EntityId target{ ecs::kNullEntity };  // the character, or the entity with the collider; null = the ground
        std::string bone;                     // of a HurtBody
        DVec3 point{};
        Vec3 direction{ 0, 0, 1 };            // the way the volume went
    };
    // Call when poses and transforms of the frame are done.
    void updateHits(Scene& scene, const content::AssetDatabase& assets, std::vector<HitEvent>& out);

    // ---- attributes ----
    struct AttributeEvent { EntityId entity{ ecs::kNullEntity }; bool effectEnded{ false }; std::string name; };  // else: an attribute is empty now
    [[nodiscard]] AttributesComponent* attributesOf(Scene& scene, EntityId e);  // its own or the nearest above it
    // What is wrong with the list, or empty. Values that are there already keep their share.
    std::string readAttributes(AttributesComponent& a);
    [[nodiscard]] f32 attributeValue(AttributesComponent& a, std::string_view name, f32 fallback = 0.0f);  // with its effects
    [[nodiscard]] f32 attributeMost(AttributesComponent& a, std::string_view name);
    // The change that was possible. Taking something away starts its rest.
    f32 changeAttribute(AttributesComponent& a, std::string_view name, f32 by);
    void addEffect(AttributesComponent& a, AttributesComponent::Effect effect);  // one of the same name is replaced
    bool removeEffect(AttributesComponent& a, std::string_view name);
    [[nodiscard]] const AttributesComponent::Effect* findEffect(const AttributesComponent& a, std::string_view name);
    void updateAttributes(Scene& scene, f32 dt, std::vector<AttributeEvent>& out);

    // Self-test. Empty = fine.
    [[nodiscard]] std::string checkCombat(content::AssetDatabase& assets);
}
