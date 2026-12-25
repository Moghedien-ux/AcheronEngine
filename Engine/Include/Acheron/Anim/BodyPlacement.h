#pragma once
// T26.4: bodies in the world. Feet that find the ground for any skeleton with any number of legs, a spine that aims a part of the
// body at a place, and one-shot moves that are bent so that they end where and when they should.
#include <Acheron/Anim/AnimSystem.h>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace acheron::world { class Scene; }

namespace acheron::anim
{
    // Off (--no-body-placement): poses stay as the clips made them. Bent moves still are.
    void setBodyPlacementEnabled(bool enabled) noexcept;
    [[nodiscard]] bool bodyPlacementEnabled() noexcept;

    struct Leg
    {
        std::vector<i32> bones;  // from the hip down to the foot
        Vec3 rest{};             // the foot in the rest pose, model space
        f32 length{ 0.0f };      // of the leg, stretched
        f32 ahead{ 0.0f };       // how far its toes reach along z (m), 0 = a hoof
    };
    struct LegRig
    {
        std::vector<Leg> legs;
        i32 body{ -1 };          // the bone that all legs hang on, by way of others
        f32 height{ 0.0f };      // of the whole skeleton
    };
    // `feet`: names of the foot bones; none = they are found by the shape of the rest pose.
    [[nodiscard]] LegRig findLegs(const content::SkeletonAsset& skel, std::span<const std::string> feet = {});

    struct FeetSettings
    {
        f32 up{ 0.45f }, down{ 0.45f };  // m a foot may find the ground above or below the place the body stands on
        f32 lean{ 1.0f };                // 0..1: how much a body on three legs or more follows the slope
        f32 tilt{ 1.0f };                // 0..1: how much a foot lies flat on the ground
        f32 weight{ 1.0f };
    };
    struct FeetState
    {
        struct Foot { f32 ground{ 0.0f }; Vec3 normal{ 0, 1, 0 }; f32 contact{ 0.0f }; Vec3 last{}, speed{}, slid{}, heldNormal{}; f32 held{ 0.0f }; bool planted{ false }; };
        std::vector<Foot> feet;
        f32 sink{ 0.0f }, pitch{ 0.0f }, roll{ 0.0f }, weight{ 0.0f };
        bool fresh{ true };
    };
    // Height of the ground (model space, over the plane the body stands on) and its normal below a place; false = none in reach.
    using GroundBelow = std::function<bool(const Vec3& place, f32& height, Vec3& normal)>;
    // Moves body and legs of `pose` onto the ground. dt 0 = all at once. `moved`: the way of the whole body since the frame before (model space,
    // without what a lift or platform does): a controller goes up a stair at once, feet that stand stay where they are and the body follows.
    void placeFeet(const content::SkeletonAsset& skel, const LegRig& rig, const FeetSettings& settings, const GroundBelow& ground, f32 dt, const Vec3& moved, FeetState& state, Pose& pose);

    struct AimRig
    {
        std::vector<i32> spine;  // from the hips up; they share the turn
        i32 pointer{ -1 };       // the bone that is to point there
    };
    [[nodiscard]] AimRig findAim(const content::SkeletonAsset& skel, std::span<const std::string> bones, const std::string& pointer);
    struct AimSettings
    {
        Vec3 axis{ 0, 0, 1 };             // where the pointer points in the rest pose, model space
        f32 sideways{ 1.2f }, up{ 0.8f }; // rad, how far the spine turns; what is farther off is let go
        f32 speed{ 6.0f };                // rad/s
        f32 weight{ 1.0f };
    };
    struct AimState { f32 yaw{ 0.0f }, pitch{ 0.0f }, off{ 3.14159265f }; bool inReach{ false }; };  // off: rad between where it points and the target
    // `on` false: the spine goes back.
    void aimSpine(const content::SkeletonAsset& skel, const AimRig& rig, const AimSettings& settings, const Vec3& target, bool on, f32 dt, AimState& state, Pose& pose);

    // The step of a bent move: `step` is what the clip moves now, `rest` what it still would from here to the end of the window, `wanted` what is
    // really left to go, `share` the part of the time until then that passes now. At the end nothing is left over.
    [[nodiscard]] inline Vec3 bentStep(const Vec3& step, const Vec3& rest, const Vec3& wanted, f32 share) { return step + (wanted - rest) * share; }

    // The running action or one-shot of a character ends its way at `at`, while its clip is between `from` and `to` seconds. `yaw`: where it looks then
    // (rad), null = as the clip turns it. False: nothing is playing.
    bool bendMove(world::Scene& scene, const content::AssetDatabase& assets, ecs::EntityId character, const DVec3& at, const f32* yaw, f32 from, f32 to);
    // The nearest edge ahead that one could stand on, `lowest` to `highest` above the feet. `yaw`: straight at it.
    [[nodiscard]] bool findLedge(const world::Scene& scene, ecs::EntityId character, f32 reach, f32 lowest, f32 highest, DVec3& edge, f32& yaw);

    // Ground for feet: terrain, colliders, and the floor of a level without either. `reach` up and down from `at`.
    [[nodiscard]] bool groundBelow(const world::Scene& scene, const DVec3& at, f32 reach, ecs::EntityId ignore, f32& height, Vec3& normal);

    [[nodiscard]] std::string checkBodyPlacement(content::AssetDatabase& assets);  // self-test: empty = passed
}
