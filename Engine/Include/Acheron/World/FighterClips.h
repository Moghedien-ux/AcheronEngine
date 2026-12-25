#pragma once
// =====================================================================================
// T21.6: a staff and the moves that go with it, made in code for the built-in creature. A move is written down as where the staff
// is (grip and direction) and how the back turns; arms and hands follow by IK and are baked into an ordinary clip with events.
// =====================================================================================
#include <Acheron/Content/AssetDatabase.h>
#include <string>

namespace acheron::world
{
    inline constexpr const char* kStaffMesh      = "builtin://mesh/combat_staff";       // grip at the origin, head along +y
    inline constexpr const char* kStaffCoreMesh  = "builtin://mesh/combat_staff_core";
    inline constexpr const char* kRockShardMesh  = "builtin://mesh/combat_rock_shard";
    inline constexpr const char* kStaffBronze    = "builtin://material/Combat Staff Bronze";
    inline constexpr const char* kStaffCore      = "builtin://material/Combat Staff Core";
    inline constexpr const char* kGuardClip      = "builtin://anim/creature_guard";      // stance, loops
    inline constexpr const char* kSwingLeftClip  = "builtin://anim/creature_swing_left";   // from its right to its left
    inline constexpr const char* kSwingRightClip = "builtin://anim/creature_swing_right";  // and back
    inline constexpr const char* kSlamClip       = "builtin://anim/creature_slam";
    inline constexpr const char* kHurtClip       = "builtin://anim/creature_hurt";
    inline constexpr const char* kFallClip       = "builtin://anim/creature_fall";       // the whole body; stays down

    // One mesh, material or clip of the above by its id; false = none of them.
    bool loadFighterAsset(content::AssetDatabase& assets, u64 id);

    // How the staff lies in the closed right hand: values for AttachToBoneComponent.
    struct StaffGrip { Vec3 offset{}, rotation{}; Vec3 secondPoint{}, secondAxis{}, secondPalm{}; };
    [[nodiscard]] StaffGrip staffGrip();

    [[nodiscard]] std::string checkFighterClips(content::AssetDatabase& assets);
}
