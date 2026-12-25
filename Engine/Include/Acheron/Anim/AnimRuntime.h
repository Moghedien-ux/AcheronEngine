#pragma once
// =====================================================================================
// T22.1 — Animation Runtime:
//   * Versioned .achanim binary clip format (bone tracks, named float curves, morphs,
//     events, root motion flag, loop, frame rate)
//   * Error-bounded clip compression: key reduction + smallest-three 48-bit quaternion
//     & AABB 48-bit position quantization, tolerance in metres at bone-chain endpoints
//   * Fast zero-allocation sampling with per-track key cursors
//   * Exact root motion extraction across loop points & through blends
//   * Named reusable BoneMasks, override & additive layers, one-shot actions
//   * Bollo (GDC 2018) quintic inertial blending with global toggle (--no-inertial-blend)
//   * Pre-pose and post-pose hooks enforcing the fixed 10-stage evaluation order
// Docs/Gameplay/Phase22.md (section T22.1).
// =====================================================================================

#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Math/Math.h>
#include <Acheron/World/Components.h>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace acheron::world
{
    class Scene;
}

namespace acheron::anim
{
    struct Pose;

    // =================================================================================
    // Fixed per-frame character pose evaluation order (T22.1)
    //   1. ClipOrGraph   — base pose from givenPose (e.g. Hero locomotion), single clip,
    //                      or AnimGraphInstance; extracts root motion, curves & events
    //   2. Layers        — persistent / stance / override / additive layers with BoneMasks
    //   3. OneShot       — temporary one-shot actions over the running graph
    //   4. PrePoseHooks  — registered BeforePose hooks
    //   5. LookAt        — chest/neck/head/eye look-at solver
    //   6. IK            — Two-Bone analytical or FABRIK chain IK, then handle goals (T22.3)
    //   7. GripsAndJolt  — off-hand weapon grips and spring hit jolt (T21.6)
    //   8. PostPoseHooks — registered AfterPose hooks
    //   9. DynamicBones  — CPU XPBD secondary bone-chain simulation (T23.1, Phase 2)
    //  10. Attachments   — AttachToBone entities placed from final boneModelMatrices (T21.6)
    // =================================================================================
    enum class PoseStage : u8
    {
        ClipOrGraph = 0,
        Layers,
        OneShot,
        PrePoseHooks,
        LookAt,
        IK,
        GripsAndJolt,
        PostPoseHooks,
        DynamicBones,
        Attachments,
        Count
    };

    // ---- .achanim binary format & I/O -----------------------------------------------
    inline constexpr u32 kAchAnimMagic   = 0x41484341u;  // "ACHA"
    inline constexpr u32 kAchAnimVersion = 1u;
    inline constexpr u32 kAchAnimVersionSource = 2u;  // T22.2: the same, then the keys as they were set

    [[nodiscard]] std::vector<u8> serializeAnimClip(const content::AnimClipAsset& clip);
    [[nodiscard]] bool deserializeAnimClip(const u8* data, usize size, content::AnimClipAsset& outClip);
    [[nodiscard]] bool saveAnimClipFile(const std::string& diskPath, const content::AnimClipAsset& clip);
    [[nodiscard]] bool loadAnimClipFromDisk(const std::string& diskPath, content::AnimClipAsset& outClip);
    u64 loadAnimClipFile(content::AssetDatabase& assets, const std::string& assetPath);

    // ---- Clip compression (error-bounded in metres at bone-chain endpoints) ---------
    struct ClipCompressionReport
    {
        usize uncompressedBytes{ 0 };
        usize compressedBytes{ 0 };
        f32 ratio{ 1.0f };
        f32 maxErrorMeters{ 0.0f };
        u32 keysBefore{ 0 };
        u32 keysAfter{ 0 };
    };

    [[nodiscard]] usize estimateUncompressedClipBytes(const content::AnimClipAsset& clip) noexcept;
    void packQuatSmallestThree(const Quat& q, u16& a, u16& b, u16& c) noexcept;
    [[nodiscard]] Quat unpackQuatSmallestThree(u16 a, u16 b, u16 c) noexcept;

    // Compresses `clip` into `clip.compressed` with worst-case end-effector error <= `toleranceMeters`.
    ClipCompressionReport compressAnimClip(content::AnimClipAsset& clip,
                                           const content::SkeletonAsset* skel = nullptr,
                                           f32 toleranceMeters = 0.002f);

    // ---- Fast zero-allocation sampling & root motion --------------------------------
    struct AnimSampleCursor
    {
        u64 clipId{ 0 };
        u64 skelId{ 0 };
        u32 trackCount{ 0 };
        u32 revision{ 0 };
        bool compressed{ false };
        i32 rootBoneIndex{ 0 };
        std::vector<i32> boneMap;      // per track -> resolved skeleton bone index (-1 = skip)
        std::vector<u32> posHint;
        std::vector<u32> rotHint;
        std::vector<u32> scaleHint;
        std::vector<u32> morphHint;
        std::vector<u32> curveHint;

        void bind(const content::SkeletonAsset& skel, const content::AnimClipAsset& clip);
    };

    struct RootMotionDelta
    {
        Vec3 translation{ 0.0f, 0.0f, 0.0f };  // character-local displacement (metres)
        Quat rotation{ Quat::identity() };     // character-local yaw rotation
        bool valid{ false };

        void reset() noexcept { translation = {}; rotation = Quat::identity(); valid = false; }
    };

    void sampleClipFast(const content::SkeletonAsset& skel, const content::AnimClipAsset& clip,
                        f32 time, Pose& outPose, AnimSampleCursor* cursor = nullptr);

    // Extracts exact root motion over [prevTime, currTime] (handles multiple loop wraps).
    [[nodiscard]] RootMotionDelta extractRootMotion(const content::SkeletonAsset& skel,
                                                    const content::AnimClipAsset& clip,
                                                    f32 prevTime, f32 currTime,
                                                    AnimSampleCursor* cursor = nullptr);

    // Removes extracted root translation/yaw from `pose` so the mesh stays centred on the entity.
    void stripRootMotionFromPose(const content::SkeletonAsset& skel,
                                 const content::AnimClipAsset& clip,
                                 Pose& pose,
                                 AnimSampleCursor* cursor = nullptr);

    [[nodiscard]] f32 sampleFloatCurve(const content::FloatCurve& curve, f32 time, u32* hint = nullptr) noexcept;
    [[nodiscard]] f32 findCurveValue(const std::vector<std::pair<u32, f32>>& curves,
                                     std::string_view name, f32 fallback = 0.0f) noexcept;

    // ---- Named reusable BoneMasks & override / additive layer blending --------------
    enum class LayerBlendMode : u8
    {
        Override = 0,
        Additive = 1
    };

    struct BoneMask
    {
        std::string name;
        f32 defaultWeight{ 0.0f };
        std::vector<std::pair<std::string, f32>> branches;     // bone and all descendants
        std::vector<std::pair<std::string, f32>> boneWeights;  // explicit per-bone overrides

        void resolve(const content::SkeletonAsset& skel, std::vector<f32>& outWeights) const;

        [[nodiscard]] static BoneMask fromBranch(std::string maskName, std::string rootBone, f32 weight = 1.0f);
    };

    void registerBoneMask(BoneMask mask);
    void setSkeletonMasks(u64 skeleton, std::vector<BoneMask> masks);  // T23.3: these go before the others for this skeleton; they replace its old ones
    [[nodiscard]] u32 boneMaskVersion() noexcept;  // another one after every change
    [[nodiscard]] const BoneMask* findBoneMask(std::string_view name);
    void resolveMaskWeights(const content::SkeletonAsset& skel, std::string_view maskName,
                            i32 fallbackBone, std::vector<f32>& outWeights);

    void blendPoseMasked(Pose& base, const Pose& over, const std::vector<f32>& maskWeights, f32 layerWeight);
    void applyAdditivePose(Pose& base, const Pose& additive, const Pose& reference,
                           const std::vector<f32>& maskWeights, f32 layerWeight);

    // ---- Inertial blending (Bollo, GDC 2018) ----------------------------------------
    void setInertialBlendingEnabled(bool enabled) noexcept;
    [[nodiscard]] bool inertialBlendingEnabled() noexcept;

    struct InertialScalar
    {
        f32 x0{ 0.0f }, v0{ 0.0f }, a0{ 0.0f };
        f32 A{ 0.0f }, B{ 0.0f }, C{ 0.0f };
        f32 duration{ 0.0f };

        void init(f32 offset, f32 velocity, f32 blendDuration) noexcept;
        [[nodiscard]] f32 evaluate(f32 t) const noexcept;
    };

    struct InertialBone
    {
        InertialScalar pos[3]{};
        InertialScalar rot[3]{};    // axis-angle rotation vector delta
        InertialScalar scale[3]{};
    };

    struct InertialBlendState
    {
        std::vector<InertialBone> bones;
        f32 elapsed{ 0.0f };
        f32 maxDuration{ 0.0f };
        bool active{ false };

        // Begins an inertial blend from the previous output pose (and its velocity) into `targetNow` (with its velocity).
        void start(const Pose& fromNow, const Pose& fromPrev, f32 prevDt,
                   const Pose& targetNow, const Pose& targetNext, f32 nextDt,
                   f32 duration);

        // Applies the decaying inertial offset onto `targetPose` in-place.
        void apply(f32 dt, Pose& pose);
        void reset() noexcept { elapsed = 0.0f; maxDuration = 0.0f; active = false; }
    };

    // ---- One-shot actions & persistent layers over the running graph ----------------
    struct OneShotOptions
    {
        std::string_view mask{};      // named BoneMask or bone name ("this bone and all below"); empty = full body
        f32 fadeIn{ 0.10f };
        f32 fadeOut{ 0.18f };
        f32 rate{ 1.0f };
        f32 weight{ 1.0f };
        LayerBlendMode blendMode{ LayerBlendMode::Override };
        bool stays{ false };
    };

    u32 playOneShot(world::Scene& scene, content::AssetDatabase& assets, ecs::EntityId entity,
                    u64 clipId, const OneShotOptions& options = {});
    void stopOneShot(world::Scene& scene, ecs::EntityId entity, f32 fadeOut = 0.18f);
    [[nodiscard]] bool isOneShotPlaying(const world::Scene& scene, ecs::EntityId entity);
    [[nodiscard]] std::string oneShotPart(const world::Scene& scene, ecs::EntityId entity);
    [[nodiscard]] f32 oneShotTime(const world::Scene& scene, ecs::EntityId entity);

    struct LayerOptions
    {
        std::string_view mask{};
        LayerBlendMode blendMode{ LayerBlendMode::Override };
        f32 weight{ 1.0f };
        f32 fadeIn{ 0.15f };
        f32 fadeOut{ 0.15f };
        f32 rate{ 1.0f };
        u64 referenceClip{ 0 };
        f32 referenceTime{ 0.0f };
        bool referenceFromRest{ false };
    };

    u32 addAnimLayer(world::Scene& scene, content::AssetDatabase& assets, ecs::EntityId entity,
                     u64 clipId, const LayerOptions& options = {});
    void removeAnimLayer(world::Scene& scene, ecs::EntityId entity, u32 layerId, f32 fadeOut = 0.15f);
    void setAnimLayerWeight(world::Scene& scene, ecs::EntityId entity, u32 layerId, f32 weight);
    [[nodiscard]] f32 getAnimCurveValue(const world::Scene& scene, ecs::EntityId entity,
                                        std::string_view name, f32 fallback = 0.0f);

    // ---- Pre-pose and post-pose hooks -----------------------------------------------
    enum class PoseHookPoint : u8
    {
        BeforePose = 0,  // Stage 4: after clip/graph, layers, one-shots; before look-at, IK, grips, jolt
        AfterPose  = 1   // Stage 8: after look-at, IK, grips, jolt; before dynamic bones & attachments
    };

    struct PoseHookContext
    {
        const world::Scene& scene;
        ecs::EntityId entity{ ecs::kNullEntity };
        const world::SkinnedMeshComponent& component;
        const content::SkeletonAsset& skeleton;
        f32 dt{ 0.0f };
        Pose& pose;
    };

    using PoseHookFn = std::function<void(PoseHookContext&)>;

    struct PoseHookHandle
    {
        u32 id{ 0 };
        [[nodiscard]] explicit operator bool() const noexcept { return id != 0; }
    };

    PoseHookHandle registerPoseHook(PoseHookPoint point, i32 priority, PoseHookFn fn,
                                    ecs::EntityId entity = ecs::kNullEntity);
    void unregisterPoseHook(PoseHookHandle handle);
    void clearPoseHooks();

    struct RegisteredPoseHook
    {
        u32 id{ 0 };
        PoseHookPoint point{ PoseHookPoint::BeforePose };
        i32 priority{ 0 };
        ecs::EntityId entity{ ecs::kNullEntity };
        PoseHookFn fn;
    };

    void snapshotPoseHooks(std::vector<RegisteredPoseHook>& preHooks,
                           std::vector<RegisteredPoseHook>& postHooks);

    // ---- Hero upper-body wave clip (.achanim) ---------------------------------------
    inline constexpr const char* kHeroWaveClipPath = "Content/Animations/HeroWave.achanim";
    [[nodiscard]] content::AnimClipAsset makeHeroWaveClip(const content::SkeletonAsset& skel);
    u64 ensureHeroWaveClip(content::AssetDatabase& assets);

    // ---- Telemetry & self-test ------------------------------------------------------
    struct AnimSystemStats
    {
        u32 evaluatedCharacters{ 0 };
        u32 copiedCharacters{ 0 };
        f64 lastFrameCpuMs{ 0.0 };
    };

    [[nodiscard]] AnimSystemStats lastAnimSystemStats() noexcept;
    void setLastAnimSystemStats(const AnimSystemStats& stats) noexcept;

    // Runs all T22.1 checks + 100-character CPU benchmark. Empty string = PASSED.
    [[nodiscard]] std::string checkAnimRuntime(content::AssetDatabase& assets);
}
