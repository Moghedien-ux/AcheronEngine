#pragma once
// =====================================================================================
// T22.3 — control rig: a few handles that move a whole body. Hands and feet take their limb along,
// chest and head bend the bones below them together, elbows and knees swing around their limb. It is made
// from the shape of the skeleton; an owner adds handles for tails, ears or wings (RigAsset::chains).
// The keys of held hands and feet are in ClipEdit.h; in a game, HandleGoalComponent moves the same handles.
// Docs/Gameplay/Phase22.md (section T22.3).
// =====================================================================================

#include <Acheron/Anim/ClipEdit.h>
#include <Acheron/Content/Rig.h>
#include <span>
#include <string>
#include <vector>

namespace acheron::anim
{
    enum class HandleKind : u8 { Hips, Chain, Limb, Bend };
    struct RigHandle
    {
        HandleKind kind{ HandleKind::Chain };
        i32 bone{ -1 };              // what is pulled
        std::vector<i32> chain;      // Chain: the bones that bend, from the body to `bone`
        i32 limb{ -1 };              // Limb and Bend: 0, 1 = arms, 2, 3 = legs
    };
    [[nodiscard]] std::vector<RigHandle> controlRig(const content::SkeletonAsset& skel, const Limbs& limbs, const content::RigAsset* rig);
    [[nodiscard]] const Limbs::Limb& limbOf(const Limbs& limbs, i32 limb);

    // Both leave the pose as it is and return false when the handle cannot go there. Places and turns are in the model.
    bool moveHandle(const content::SkeletonAsset& skel, const Limbs& limbs, const RigHandle& handle, Pose& pose, const Vec3& to, bool feetStay);
    bool turnHandle(const content::SkeletonAsset& skel, const Limbs& limbs, const RigHandle& handle, Pose& pose, const Quat& turn, bool feetStay);

    // ---- in a game ----------------------------------------------------------------------------------
    // Collects the goals of all characters (HandleGoalComponent) into their skinned meshes; before the poses are made.
    void gatherGoals(world::Scene& scene, const content::AssetDatabase& assets, f32 dt);
    void applyGoals(const content::SkeletonAsset& skel, std::span<const world::AnimGoal> goals, Pose& pose);

    [[nodiscard]] std::string checkControlRig(content::AssetDatabase& assets);  // empty = passed
}
