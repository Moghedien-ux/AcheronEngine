#pragma once
// =====================================================================================
// Acheron Anim — skeletal animation graph with 1D/2D blend spaces, state machine
// transitions, Two-Bone analytical IK, FABRIK chain IK, and procedural character assets.
// =====================================================================================

#include <Acheron/Anim/AnimRuntime.h>
#include <Acheron/Anim/Crowd.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Math/Math.h>
#include <string>
#include <unordered_map>
#include <vector>

namespace acheron::world
{
    class Scene;
}
namespace acheron::game { class Facts; }

namespace acheron { class JobSystem; }

namespace acheron::anim
{
    inline constexpr u32 kMaxBones = 128;

    struct Pose
    {
        std::vector<Vec3> positions;
        std::vector<Quat> rotations;
        std::vector<Vec3> scales;
        std::vector<std::pair<u32, f32>> morphs;  // T13.6: hash of the target's name, weight
        std::vector<std::pair<u32, f32>> curves;  // T22.1: hash of float curve name, value

        void setRestPose(const content::SkeletonAsset& skel);
        [[nodiscard]] usize boneCount() const noexcept { return positions.size(); }
    };

    struct BlendSample1D
    {
        f32 coord{ 0.0f };
        u64 clipId{ 0 };
    };

    struct BlendSpace1D
    {
        std::string name;
        std::string paramName{ "speed" };
        std::vector<BlendSample1D> samples;

        void evaluate(const content::SkeletonAsset& skel, const content::AssetDatabase& assets,
                      f32 param, f32 normalizedPhase, Pose& outPose,
                      f32 prevNormalizedPhase = -1.0f, RootMotionDelta* outRootMotion = nullptr,
                      AnimSampleCursor* cursorA = nullptr, AnimSampleCursor* cursorB = nullptr) const;
    };

    struct BlendSample2D
    {
        Vec2 coord{ 0.0f, 0.0f };
        u64 clipId{ 0 };
    };

    struct BlendSpace2D
    {
        std::string name;
        std::string paramX{ "speed" };
        std::string paramY{ "direction" };
        std::vector<BlendSample2D> samples;

        void evaluate(const content::SkeletonAsset& skel, const content::AssetDatabase& assets,
                      Vec2 param, f32 normalizedPhase, Pose& outPose,
                      f32 prevNormalizedPhase = -1.0f, RootMotionDelta* outRootMotion = nullptr) const;
    };

    enum class CompareOp : u8 { Greater, Less, Equal };

    struct AnimTransition
    {
        u32 fromState{ 0 };
        u32 toState{ 0 };
        std::string paramName;
        CompareOp op{ CompareOp::Greater };
        f32 threshold{ 0.5f };
        f32 duration{ 0.25f };
        bool inertial{ false };  // T22.1: use Bollo GDC 2018 inertialization instead of cross-fade
    };

    struct AnimState
    {
        std::string name;
        enum class Kind : u8 { Clip, Blend1D, Blend2D } kind{ Kind::Clip };
        u64 clipId{ 0 };
        BlendSpace1D blend1D;
        BlendSpace2D blend2D;
    };

    struct AnimGraphInstance
    {
        std::vector<AnimState> states;
        std::vector<AnimTransition> transitions;
        std::unordered_map<std::string, f32> params;
        u32 currentState{ 0 };
        u32 prevState{ 0 };
        f32 stateTime{ 0.0f };
        f32 prevStateTime{ 0.0f };
        f32 transitionElapsed{ 1.0f };
        f32 transitionDuration{ 0.0f };
        bool inTransition{ false };
        bool useInertialBlend{ false };  // T22.1: enables inertial blending on all transitions when global toggle is on

        // T22.1 zero-alloc runtime state (cursors, inertial blending history)
        InertialBlendState inertialState;
        Pose prevOutputPose;
        Pose lastOutputPose;
        f32 lastDt{ 0.0f };
        bool hasLastOutput{ false };
        AnimSampleCursor cursorA, cursorB, cursorPrevA, cursorPrevB;

        void setParam(const std::string& name, f32 value) { params[name] = value; }
        [[nodiscard]] f32 getParam(const std::string& name, f32 def = 0.0f) const;
        void update(f32 dt, const content::SkeletonAsset& skel, const content::AssetDatabase& assets,
                    Pose& outPose, RootMotionDelta* outRootMotion = nullptr);
    };

    // Clip sampling & pose blending
    void sampleClip(const content::SkeletonAsset& skel, const content::AnimClipAsset& clip, f32 time, Pose& outPose);
    void blendPoses(const Pose& a, const Pose& b, f32 alpha, Pose& outPose);

    // Model-space bone transforms & GPU skinning palette (inverseBind * modelMatrix)
    void computeModelMatrices(const content::SkeletonAsset& skel, const Pose& pose, std::vector<Mat4>& outModel);
    [[nodiscard]] Mat4 boneModelMatrix(const content::SkeletonAsset& skel, const Pose& pose, i32 bone);  // of one bone, by way of those above it only
    void computeSkinPalette(const content::SkeletonAsset& skel, const Pose& pose, std::vector<Mat4>& outSkin);

    // Inverse Kinematics solvers (targets in model space of the skeleton root)
        // T13.6: chest, neck, head and eyes turn towards a place (model space), each within its range.
    bool solveLookAt(const content::SkeletonAsset& skel, Pose& pose, const Vec3& targetModel, f32 weight);
bool solveTwoBoneIK(const content::SkeletonAsset& skel, Pose& pose, i32 rootBone, i32 midBone, i32 tipBone,
                        const Vec3& targetModel, const Vec3& poleModel, f32 weight = 1.0f);
    bool solveFabrikIK(const content::SkeletonAsset& skel, Pose& pose, const std::vector<i32>& chain,
                       const Vec3& targetModel, f32 weight = 1.0f, u32 maxIterations = 12, f32 tolerance = 0.005f);

    // Registers built-in skinned mannequin mesh, 12-bone skeleton, and Idle/Walk/Run/Wave clips.
    struct BuiltinCharacterIds
    {
        u64 meshId{ 0 };
        u64 skeletonId{ 0 };
        u64 idleClip{ 0 };
        u64 walkClip{ 0 };
        u64 runClip{ 0 };
        u64 waveClip{ 0 };
    };
    BuiltinCharacterIds registerBuiltinCharacter(content::AssetDatabase& assets);

    // Builds the default locomotion + wave animation graph for the built-in character.
    AnimGraphInstance createDefaultLocomotionGraph(const BuiltinCharacterIds& ids);

    // Evaluates all SkinnedMeshComponents in `scene` for the current frame (and T23.1 DynamicBonesComponents).
    // T26.12: the pose that is seen of this mesh: its own, or from far away that of another character
    [[nodiscard]] const world::SkinnedMeshComponent& poseShown(const world::Scene& scene, const world::SkinnedMeshComponent& mesh);
    void updateSceneAnimations(world::Scene& scene, const content::AssetDatabase& assets, f32 dt, bool advanceTime,
                               JobSystem* jobs = nullptr, bool inPlayMode = true, const DVec3* cameraPos = nullptr,
                               const game::Facts* facts = nullptr,
                               std::span<const CrowdView> views = {});  // T26.12: who looks; none = everybody gets a pose every frame
}
