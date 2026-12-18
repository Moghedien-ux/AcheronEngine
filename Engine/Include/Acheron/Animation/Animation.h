#pragma once

#include <Acheron/Assets/Mesh.h>
#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <array>
#include <memory>
#include <string>
#include <vector>

namespace acheron
{
    constexpr u32 kMaxBones = 256;

    struct SkeletonTag {};
    struct AnimationClipTag {};
    using SkeletonHandle      = Handle<SkeletonTag>;
    using AnimationClipHandle = Handle<AnimationClipTag>;

    struct Bone
    {
        std::string name;
        i32 parentIndex{ -1 };
        Vec3 restPosition{ 0.0f };
        Quat restRotation{ Quat::identity() };
        Vec3 restScale{ 1.0f, 1.0f, 1.0f };
        Mat4 inverseBindMatrix{ Mat4::identity() };
    };

    struct Skeleton
    {
        std::string name;
        std::vector<Bone> bones;

        [[nodiscard]] i32 findBone(const std::string& boneName) const noexcept;
        void computeBindPoseMatrices();
    };

    struct KeyframeVec3
    {
        f32 time{ 0.0f };
        Vec3 value{ 0.0f };
    };

    struct KeyframeQuat
    {
        f32 time{ 0.0f };
        Quat value{ Quat::identity() };
    };

    struct BoneTrack
    {
        u32 boneIndex{ 0 };
        std::vector<KeyframeVec3> positions;
        std::vector<KeyframeQuat> rotations;
        std::vector<KeyframeVec3> scales;

        [[nodiscard]] Vec3 samplePosition(f32 t, const Vec3& fallback) const noexcept;
        [[nodiscard]] Quat sampleRotation(f32 t, const Quat& fallback) const noexcept;
        [[nodiscard]] Vec3 sampleScale(f32 t, const Vec3& fallback) const noexcept;
    };

    struct AnimationClip
    {
        std::string name;
        f32 duration{ 1.0f };
        bool looping{ true };
        std::vector<BoneTrack> tracks;
    };

    // Runtime skeletal pose evaluation & cross-fade blending
    struct BonePose
    {
        Vec3 position{ 0.0f };
        Quat rotation{ Quat::identity() };
        Vec3 scale{ 1.0f, 1.0f, 1.0f };
    };

    class MotionEvaluator final
    {
    public:
        static void evaluatePose(
            const Skeleton& skeleton,
            const AnimationClip* clip,
            f32 time,
            std::vector<BonePose>& outLocalPoses);

        static void blendPoses(
            const std::vector<BonePose>& poseA,
            const std::vector<BonePose>& poseB,
            f32 alpha,
            std::vector<BonePose>& outBlended);

        static void computeSkinningPalette(
            const Skeleton& skeleton,
            const std::vector<BonePose>& localPoses,
            std::array<Mat4, kMaxBones>& outSkinMatrices,
            std::vector<Vec3>* outBoneWorldPositions = nullptr);

        // Analytical 2-bone IK solver in model space (adjusts upper + lower bone rotations so end bone reaches target)
        static void solveTwoBoneIK(
            const Skeleton& skeleton,
            std::vector<BonePose>& inOutLocalPoses,
            i32 upperBoneIdx,
            i32 lowerBoneIdx,
            i32 endBoneIdx,
            const Vec3& targetModelPos,
            const Vec3& poleHintModelDir,
            f32 weight = 1.0f);

        // Model-space Head/Neck/Chest Look-At IK within natural anatomical cone limits
        static void solveLookAtIK(
            const Skeleton& skeleton,
            std::vector<BonePose>& inOutLocalPoses,
            const Vec3& targetModelPos,
            f32 weight = 1.0f);
    };

    // Motion Matching Pose Feature Database (queries continuous velocity/facing/speed cost across clips)
    struct MotionFeaturePose
    {
        std::string clipName;
        f32 time{ 0.0f };
        f32 speed{ 0.0f };
        Vec3 velDirLocal{ 0.0f, 0.0f, 1.0f };
        Vec3 facingDir{ 0.0f, 0.0f, 1.0f };
    };

    struct MotionMatchResult
    {
        std::string clipName;
        f32 time{ 0.0f };
        f32 cost{ 1e9f };
        bool found{ false };
    };

    class MotionMatchingDatabase final
    {
    public:
        void clear() noexcept { m_entries.clear(); }
        void addEntry(MotionFeaturePose entry) { m_entries.push_back(std::move(entry)); }
        void buildFromLocomotionClips(
            const Skeleton& skeleton,
            const std::vector<const AnimationClip*>& clips);

        [[nodiscard]] MotionMatchResult query(
            f32 desiredSpeed,
            const Vec3& desiredVelDirLocal,
            const std::string& currentClip = {}) const noexcept;

        [[nodiscard]] usize entryCount() const noexcept { return m_entries.size(); }

    private:
        std::vector<MotionFeaturePose> m_entries;
    };

    // Animation State Machine (smooth blended clip selection driven by gameplay parameters)
    struct AnimStateMachine
    {
        f32 moveSpeed{ 0.0f };
        bool isGrounded{ true };
        bool isDashing{ false };
        f32 attackTimer{ 0.0f };
        f32 emoteTimer{ 0.0f };

        f32 walkThreshold{ 0.45f };
        f32 runThreshold{ 7.5f };
        f32 crossFadeDuration{ 0.18f };
        f32 ikWeight{ 0.85f };

        std::string idleClip{ "Idle" };
        std::string walkClip{ "Walk" };
        std::string runClip{ "Run" };
        std::string jumpClip{ "Jump" };
        std::string dashClip{ "Dash" };
        std::string attackClip{ "Attack" };
        std::string emoteClip{ "EmoteWave" };

        [[nodiscard]] std::string evaluateTargetClip(f32 dt) noexcept
        {
            if (attackTimer > 0.0f) { attackTimer = (std::max)(0.0f, attackTimer - dt); return attackClip; }
            if (isDashing)          { return dashClip; }
            if (!isGrounded)        { return jumpClip; }
            if (emoteTimer > 0.0f)  { emoteTimer = (std::max)(0.0f, emoteTimer - dt); return emoteClip; }
            if (moveSpeed > runThreshold)  { return runClip; }
            if (moveSpeed > walkThreshold) { return walkClip; }
            return idleClip;
        }
    };

    // Sculpted anatomical rigged character bundles (multi-material smooth-skinned meshes + full clips)
    struct CharacterRigBundle
    {
        std::unique_ptr<Mesh> mesh;
        std::unique_ptr<Skeleton> skeleton;
        std::vector<std::unique_ptr<AnimationClip>> clips;
    };

    using SentinelRigBundle = CharacterRigBundle;

    class HumanoidRigFactory final
    {
    public:
        static CharacterRigBundle createSentinelCharacter();
        static CharacterRigBundle createAetherGolem();
    };

    // Property Keyframe Timeline Sequencer (works on ANY entity in the scene!)
    enum class EaseMode : u8
    {
        Linear = 0,
        SmoothStep,
        EaseInOutCubic,
        Bounce
    };

    struct MotionKeyframe
    {
        f32 time{ 0.0f };
        Vec3 position{ 0.0f };
        Vec3 rotationDeg{ 0.0f };
        Vec3 scale{ 1.0f, 1.0f, 1.0f };
        Vec4 colorTint{ 1.0f, 1.0f, 1.0f, 1.0f };
        EaseMode ease{ EaseMode::SmoothStep };
        f32 lightIntensity{ -1.0f };
        Vec3 lightColor{ 1.0f, 0.92f, 0.78f };
        f32 emissiveStrength{ -1.0f };
        f32 cameraFov{ 60.0f };
    };

    f32 evaluateEase(EaseMode mode, f32 t) noexcept;
    void sampleMotionKeyframes(const std::vector<MotionKeyframe>& keys, f32 time, MotionKeyframe& outSample) noexcept;
}
