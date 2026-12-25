#pragma once
// =====================================================================================
// T22.2 — making and changing animation clips. What an owner sets is a ClipSource: keys on whole
// frames, each with an ease. The tracks the game plays are made from it (bakeSource).
// Everything here works without a window; the panel is Editor/ClipPanel.cpp.
// Docs/Gameplay/Phase22.md (section T22.2).
// =====================================================================================

#include <Acheron/Anim/AnimSystem.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Math/Math.h>
#include <compare>
#include <set>
#include <span>
#include <string>
#include <vector>

namespace acheron::world { class Scene; }

namespace acheron::anim
{
    using content::ClipSource;
    using content::KeyEase;

    // ---- what a source says at a frame (frames may be broken: 3.5) ----------------------------------
    // Smooth keys never swing past their neighbours, so a foot that stands on the ground in two keys stands on it between them.
    [[nodiscard]] f32  valueAt(const ClipSource::Keys<f32>& keys, f32 frame, const ClipSource& clip, f32 without = 0.0f);
    [[nodiscard]] Vec3 valueAt(const ClipSource::Keys<Vec3>& keys, f32 frame, const ClipSource& clip, const Vec3& without);
    [[nodiscard]] Quat valueAt(const ClipSource::Keys<Quat>& keys, f32 frame, const ClipSource& clip, const Quat& without);
    void sampleSource(const content::SkeletonAsset& skel, const ClipSource& clip, f32 frame, Pose& out);  // in place: without its travel

    // The tracks of `clip` from its source.
    void bakeSource(const content::SkeletonAsset& skel, ClipSource source, content::AnimClipAsset& clip);

    // The source of a clip; one that has none (imported, recorded) gets as few keys as keep its joints within the tolerance.
    struct OpenReport { u32 keysBefore{ 0 }, keysAfter{ 0 }; f32 worstMeters{ 0.0f }; };
    [[nodiscard]] ClipSource openClip(const content::SkeletonAsset& skel, const content::AnimClipAsset& clip, f32 toleranceMeters = 0.002f, OpenReport* report = nullptr);

    // ---- keys ---------------------------------------------------------------------------------------
    enum class RowKind : u8 { Bone, Morph, Curve, Event, Handle };
    struct KeyRef
    {
        RowKind kind{ RowKind::Bone };
        std::string row;
        i32 frame{ 0 };
        auto operator<=>(const KeyRef&) const = default;
    };
    using KeySet = std::set<KeyRef>;

    [[nodiscard]] KeySet allKeys(const ClipSource& clip);
    [[nodiscard]] std::vector<i32> keyFrames(const ClipSource& clip, RowKind kind, const std::string& row);  // in order
    [[nodiscard]] i32 rootOf(const content::SkeletonAsset& skel, const ClipSource& clip);
    // Turns are always kept; places and sizes only where they differ from rest, are keyed already, or belong to the root.
    void keyPose(ClipSource& clip, const content::SkeletonAsset& skel, const Pose& pose, std::span<const i32> bones, i32 frame);
    void keyNumber(ClipSource& clip, RowKind kind, const std::string& row, i32 frame, f32 value);
    void removeKeys(ClipSource& clip, const KeySet& keys);
    KeySet moveKeys(ClipSource& clip, const KeySet& keys, i32 by, bool copy = false);  // they replace what is there; returns where they are now
    void easeKeys(ClipSource& clip, const KeySet& keys, KeyEase ease);
    [[nodiscard]] ClipSource takeKeys(const ClipSource& clip, const KeySet& keys);     // a copy of only these, the first one at frame 0
    KeySet putKeys(ClipSource& clip, const ClipSource& taken, i32 at);
    void stretch(ClipSource& clip, i32 frames);                                        // the same movement in more or fewer frames

    // ---- poses --------------------------------------------------------------------------------------
    [[nodiscard]] Pose mirrorPose(const content::SkeletonAsset& skel, std::span<const i32> mirror, const Pose& pose);  // mirror: content::mirrorBones
    // A loop of two halves: the second one is the first with left and right exchanged. The length becomes even.
    void mirrorHalf(ClipSource& clip, const content::SkeletonAsset& skel, std::span<const i32> mirror);

    // The parts of a body that are pulled by their ends; -1 where there is none.
    struct Limbs
    {
        struct Limb { i32 upper{ -1 }, middle{ -1 }, end{ -1 }; [[nodiscard]] bool whole() const noexcept { return upper >= 0 && middle >= 0 && end >= 0; } };
        Limb arms[2], legs[2];
        i32 hips{ -1 }, head{ -1 };
        Vec3 facing{ 0.0f, 0.0f, 1.0f };
    };
    [[nodiscard]] Limbs limbsOf(const content::SkeletonAsset& skel);
    // Moves a bone to a place in the model: the root goes there, a hand or foot takes its limb along, another bone turns its parent towards it.
    // With `feetStay` the feet keep their place while the hips move or turn. False: this bone cannot be moved.
    bool pullBone(const content::SkeletonAsset& skel, const Limbs& limbs, Pose& pose, i32 bone, const Vec3& to, bool feetStay);
    void turnBone(const content::SkeletonAsset& skel, const Limbs& limbs, Pose& pose, i32 bone, const Quat& turnInModel, bool feetStay);

    // ---- handles (T22.3) ----------------------------------------------------------------------------
    // While a hand or foot is held, it keeps its place whatever the body does, also between the keys. Its place belongs to the character, to
    // a bone (the left hand on a staff in the right one) or to the ground (a foot of somebody who walks on).
    inline constexpr const char* kFollowsGround = "#ground";
    struct LimbGoal
    {
        Limbs::Limb limb;
        Vec3 straight{ 0, 0, 1 };   // where the middle goes when the limb is stretched
        Vec3 place{};               // of its end, in the model
        Quat turn{ Quat::identity() };
        f32 bend{ 0.0f }, weight{ 1.0f };
    };
    void placeLimb(const content::SkeletonAsset& skel, Pose& pose, const LimbGoal& goal);
    [[nodiscard]] const ClipSource::Handle* handleOf(const ClipSource& clip, const std::string& bone);
    [[nodiscard]] f32 holdAt(const ClipSource& clip, const std::string& bone, f32 frame);  // 0 .. 1
    // Holds it from this frame on, or gives it back to the bones. Neither moves anything at that frame. False: it is no hand or foot.
    bool switchHandle(ClipSource& clip, const content::SkeletonAsset& skel, const Limbs& limbs, const std::string& bone, i32 frame, const Pose& pose, bool held);
    void keyHandle(ClipSource& clip, const content::SkeletonAsset& skel, const std::string& bone, i32 frame, const Pose& pose);  // where it is in the pose, elbow or knee included
    // The swing (degrees) of a held limb with which its elbow or knee points to a place.
    [[nodiscard]] f32 bendTowards(const content::SkeletonAsset& skel, const ClipSource& clip, const std::string& bone, f32 frame, const Vec3& to);
    void keyBend(ClipSource& clip, const std::string& bone, i32 frame, f32 degrees);
    // Posing with held limbs. `moved` is the bone that was pulled, -1 = the whole pose is new.
    void keepHeld(const content::SkeletonAsset& skel, const ClipSource& clip, f32 frame, Pose& pose, i32 moved);  // the others go back to where they are held
    void keyHeldPose(ClipSource& clip, const content::SkeletonAsset& skel, const Pose& pose, std::span<const i32> bones, i32 frame, i32 moved);  // a held limb gets keys of its handle
    // Its keys stay where they are. False: this would go round in a circle.
    bool followWith(ClipSource& clip, const content::SkeletonAsset& skel, const std::string& bone, const std::string& follows);
    void applyHandles(const content::SkeletonAsset& skel, const ClipSource& clip, f32 frame, Pose& pose);  // sampleSource does this

    // A saved pose (the first frame of a clip) laid over another one: only the bones it has keys for, and only `below` if that is a bone.
    // With `mirror` (content::mirrorBones) left and right change places.
    [[nodiscard]] Pose blendSavedPose(const content::SkeletonAsset& skel, const Pose& now, const ClipSource& saved, std::span<const i32> mirror, f32 weight, i32 below);

    // ---- properties ---------------------------------------------------------------------------------
    // A curve called "Component.field", "Component.field.x" or "Child/Component.field" moves that field while a game plays the clip. When the
    // clip stops saying anything about it, it gets its value back.
    void noteProperties(const content::AnimClipAsset& clip);
    void applyProperties(world::Scene& scene);
    [[nodiscard]] std::string checkProperty(const std::string& name);  // empty = there is such a field

    [[nodiscard]] std::string checkClipEdit(content::AssetDatabase& assets);  // empty = passed
}
