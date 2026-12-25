#pragma once
// =====================================================================================
// T22.4 — Animation Graph Asset (.achanimgraph), Compiler & Zero-Alloc Runtime
//
//   * Versioned JSON asset format (format "AcheronAnimGraph", version 1) with lossless
//     preservation of unknown fields at every object level.
//   * Supports: layers (with BoneMask, weight, override/additive, reference clip),
//     states (Empty, Clip, Blend1D, Blend2D, SubGraph), entry state, Any State transitions,
//     transition duration, blend curve (including Bollo inertialization), exit time,
//     interruption mode, priority, sync groups, state events, and typed parameters
//     (Float, Bool, Int, Trigger).
//   * Condition expressions comparing graph parameters, entity class properties (`prop.x`),
//     and game facts (`fact.x`) joined with `and`/`or`/`not` and parentheses; validated at
//     load time with errors naming the layer, state, and transition.
//   * Compiled once per asset into an immutable flat `CompiledAnimGraph` shared across all
//     characters. Per-character `AnimGraphPlayer` is small, zero-alloc in steady state,
//     lock-free on worker threads, hot-reloadable (keeps state by name), and saveable.
// Docs/Gameplay/Phase22.md (section T22.4).
// =====================================================================================

#include <Acheron/Anim/AnimRuntime.h>
#include <Acheron/Anim/AnimSystem.h>
#include <Acheron/Anim/MotionMatch.h>
#include <Acheron/Core/Json.h>
#include <Acheron/Math/Math.h>
#include <array>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace acheron::content { class AssetDatabase; struct SkeletonAsset; }
namespace acheron::game { class Facts; }
namespace acheron::world { class Scene; struct SkinnedMeshComponent; }

namespace acheron::anim
{
    struct Pose;

    inline constexpr const char* kAnimGraphFormat    = "AcheronAnimGraph";
    inline constexpr u32         kAnimGraphVersion   = 1u;
    inline constexpr const char* kAnimGraphExtension = ".achanimgraph";
    inline constexpr const char* kHeroLocomotionGraphPath      = "Content/Animations/HeroLocomotion.achanimgraph";
    inline constexpr const char* kMannequinLocomotionGraphPath = "Content/Animations/MannequinLocomotion.achanimgraph";

    // ---- Authoring enums ------------------------------------------------------------
    enum class AnimGraphParamType : u8 { Float = 0, Bool = 1, Int = 2, Trigger = 3 };
    enum class AnimStateKind      : u8 { Empty = 0, Clip = 1, Blend1D = 2, Blend2D = 3, SubGraph = 4, Match = 5 };  // Match: T26.11, Anim/MotionMatch.h
    enum class AnimTransitionCurve : u8 { Linear = 0, SmoothStep = 1, EaseIn = 2, EaseOut = 3, Cubic = 4, Inertial = 5 };
    enum class AnimInterruptMode  : u8 { None = 0, Current = 1, Next = 2, Both = 3 };

    [[nodiscard]] const char* paramTypeName(AnimGraphParamType t) noexcept;
    [[nodiscard]] const char* stateKindName(AnimStateKind k) noexcept;
    [[nodiscard]] const char* transitionCurveName(AnimTransitionCurve c) noexcept;
    [[nodiscard]] const char* interruptModeName(AnimInterruptMode m) noexcept;

    // ---- Authoring Document (lossless JSON round-trip) ------------------------------
    struct AnimGraphParamDef
    {
        std::string name;
        AnimGraphParamType type{ AnimGraphParamType::Float };
        f32 defaultValue{ 0.0f };
        f32 min{ 0.0f };
        f32 max{ 10.0f };
        JsonValue::Object extra;
    };

    struct AnimBlendSample1DDef
    {
        f32 coord{ 0.0f };
        std::string clipPath;
        JsonValue::Object extra;
    };

    struct AnimBlendSample2DDef
    {
        Vec2 coord{ 0.0f, 0.0f };
        std::string clipPath;
        JsonValue::Object extra;
    };

    struct AnimGraphEventDef
    {
        f32 time{ 0.0f };  // normalized [0, 1] or seconds depending on normalized flag
        std::string name;
        f32 value{ 1.0f };
        bool normalized{ false };
        JsonValue::Object extra;
    };

    struct AnimGraphStateDef
    {
        u32 id{ 0 };
        std::string name;
        AnimStateKind kind{ AnimStateKind::Clip };
        std::string clipPath;
        std::string subGraphPath;
        f32 speed{ 1.0f };
        bool looping{ true };
        std::string syncGroup;
        Vec2 pos{ 0.0f, 0.0f };
        bool isEntry{ false };
        // Blend1D / Blend2D parameters & samples
        std::string paramX;
        std::string paramY;
        std::vector<AnimBlendSample1DDef> samples1D;
        std::vector<AnimBlendSample2DDef> samples2D;
        // Match: the clips it looks for its moments in
        std::vector<std::string> matchClips;
        MatchSettings match;
        // State-authored events (supplementing clip events)
        std::vector<AnimGraphEventDef> events;
        JsonValue::Object extra;
    };

    struct AnimGraphTransitionDef
    {
        u32 id{ 0 };
        std::string fromState;  // "" or "*" = Any State
        std::string toState;
        std::string condition;  // e.g. "speed > 2.8 and grounded == true"
        f32 duration{ 0.20f };
        AnimTransitionCurve curve{ AnimTransitionCurve::SmoothStep };
        bool hasExitTime{ false };
        f32 exitTime{ 0.85f };  // normalized [0, 1]
        bool canInterrupt{ true };
        AnimInterruptMode interruptMode{ AnimInterruptMode::Both };
        i32 priority{ 0 };
        bool canTransitionToSelf{ false };
        JsonValue::Object extra;
    };

    struct AnimGraphLayerDef
    {
        std::string name{ "Base" };
        std::string mask;       // empty = full body; named BoneMask or bone name
        f32 weight{ 1.0f };
        bool additive{ false };
        std::string referenceClip;
        f32 referenceTime{ 0.0f };
        bool referenceFromRest{ true };
        std::string entryState;
        std::vector<AnimGraphStateDef> states;
        std::vector<AnimGraphTransitionDef> transitions;
        JsonValue::Object extra;
    };

    struct AnimGraphDoc
    {
        u32 version{ kAnimGraphVersion };
        std::string name{ "AnimGraph" };
        u32 nextId{ 1 };
        std::vector<AnimGraphParamDef> parameters;
        std::vector<AnimGraphLayerDef> layers;
        JsonValue::Object extra;

        [[nodiscard]] AnimGraphStateDef* findState(usize layerIdx, u32 id) noexcept;
        [[nodiscard]] const AnimGraphStateDef* findState(usize layerIdx, u32 id) const noexcept;
        [[nodiscard]] AnimGraphTransitionDef* findTransition(usize layerIdx, u32 id) noexcept;
        [[nodiscard]] const AnimGraphTransitionDef* findTransition(usize layerIdx, u32 id) const noexcept;
    };

    [[nodiscard]] bool readAnimGraph(const std::string& jsonText, AnimGraphDoc& outDoc, std::string& outError);
    [[nodiscard]] std::string writeAnimGraph(const AnimGraphDoc& doc, bool pretty = true);

    // ---- Condition Bytecode (flat, zero-alloc evaluation) ---------------------------
    struct CondVal
    {
        f32 num{ 0.0f };
        u32 strHash{ 0 };
        bool isStr{ false };

        static CondVal fromNumber(f32 v) noexcept { return { v, 0u, false }; }
        static CondVal fromBool(bool b) noexcept  { return { b ? 1.0f : 0.0f, 0u, false }; }
        static CondVal fromString(std::string_view s) noexcept { return { 0.0f, content::morphHash(s), true }; }
    };

    enum class CondOpKind : u8
    {
        PushConstNum = 0,
        PushConstStr,
        PushParam,
        PushProp,
        PushFact,
        CmpGt,
        CmpGe,
        CmpLt,
        CmpLe,
        CmpEq,
        CmpNe,
        And,
        Or,
        Not
    };

    struct CondOp
    {
        CondOpKind kind{ CondOpKind::PushConstNum };
        u32 index{ 0 };   // param/prop/fact index or string hash
        f32 value{ 0.0f };
    };

    // ---- Compiled Read-Only Runtime Graph (shared across all instances) -------------
    inline constexpr u32 kMaxSyncGroupsPerLayer = 16;
    inline constexpr u32 kMaxBlendSamples = 32;
    inline constexpr u32 kMaxSubGraphDepth = 4;

    struct CompiledParam
    {
        std::string name;
        AnimGraphParamType type{ AnimGraphParamType::Float };
        f32 defaultValue{ 0.0f };
        f32 min{ 0.0f };
        f32 max{ 10.0f };
    };

    struct CompiledSample1D
    {
        f32 coord{ 0.0f };
        u64 clipId{ 0 };
    };

    struct CompiledSample2D
    {
        Vec2 coord{ 0.0f, 0.0f };
        u64 clipId{ 0 };
    };

    struct CompiledEvent
    {
        f32 time{ 0.0f };
        std::string name;
        f32 value{ 1.0f };
        bool normalized{ false };
    };

    struct CompiledTransition
    {
        u32 authorId{ 0 };
        u32 fromState{ kInvalidIndex };  // kInvalidIndex = Any State
        u32 toState{ 0 };
        u32 condFirst{ 0 };
        u32 condCount{ 0 };
        f32 duration{ 0.20f };
        AnimTransitionCurve curve{ AnimTransitionCurve::SmoothStep };
        bool hasExitTime{ false };
        f32 exitTime{ 0.85f };
        bool canInterrupt{ true };
        AnimInterruptMode interruptMode{ AnimInterruptMode::Both };
        i32 priority{ 0 };
        bool canTransitionToSelf{ false };
        // Trigger param indices referenced positively in this transition (consumed on fire)
        u32 triggerFirst{ 0 };
        u32 triggerCount{ 0 };
        std::string conditionText;       // kept for editor live diagnostics only
    };

    struct CompiledState
    {
        u32 authorId{ 0 };
        std::string name;
        AnimStateKind kind{ AnimStateKind::Clip };
        u64 clipId{ 0 };
        u64 subGraphId{ 0 };
        f32 speed{ 1.0f };
        bool looping{ true };
        u32 syncGroup{ kInvalidIndex };
        u32 paramX{ kInvalidIndex };
        u32 paramY{ kInvalidIndex };
        u32 sampleFirst{ 0 };
        u32 sampleCount{ 0 };
        u32 eventFirst{ 0 };
        u32 eventCount{ 0 };
        u32 transFirst{ 0 };
        u32 transCount{ 0 };
        std::shared_ptr<const MatchDef> match;
    };

    struct CompiledLayer
    {
        std::string name;
        std::string maskName;
        f32 weight{ 1.0f };
        bool additive{ false };
        u64 referenceClipId{ 0 };
        f32 referenceTime{ 0.0f };
        bool referenceFromRest{ true };
        u32 entryState{ 0 };       // local state index within [0, stateCount)
        u32 stateFirst{ 0 };
        u32 stateCount{ 0 };
        u32 anyTransFirst{ 0 };
        u32 anyTransCount{ 0 };
        bool history{ false };     // it has blends that need the last two poses
        bool subGraphs{ false };
        bool matches{ false };
    };

    struct CompiledAnimGraph
    {
        u32 version{ kAnimGraphVersion };
        std::string name;
        std::vector<CompiledParam> params;
        std::unordered_map<std::string, u32> paramIndex;  // load/bind-time lookup only
        std::vector<std::string> propRefs;                // unique class property names
        std::vector<std::string> factRefs;                // unique game fact names
        std::vector<std::string> syncGroupNames;
        std::vector<CompiledLayer> layers;
        std::vector<CompiledState> states;
        std::vector<CompiledSample1D> samples1D;          // pre-sorted per state
        std::vector<CompiledSample2D> samples2D;
        std::vector<CompiledTransition> transitions;      // pre-sorted by priority
        std::vector<CondOp> condOps;
        std::vector<u32> triggerParamIndices;
        std::vector<CompiledEvent> events;
        bool matches{ false };                            // it has states that match motion

        [[nodiscard]] u32 findParam(std::string_view paramName) const noexcept;
        [[nodiscard]] u32 findLayer(std::string_view layerName) const noexcept;
        [[nodiscard]] u32 findState(u32 layerIdx, std::string_view stateName) const noexcept;
    };

    // Compiles `doc` into a shared read-only `CompiledAnimGraph`. Returns nullptr with `outError` on any error.
    [[nodiscard]] std::shared_ptr<const CompiledAnimGraph> compileAnimGraph(
        const AnimGraphDoc& doc, content::AssetDatabase& assets, std::string& outError, bool validateClips = true);

    // ---- Fast parameter handle (zero string lookup per frame) -----------------------
    struct AnimParamHandle
    {
        u64 graphId{ 0 };
        u32 graphRevision{ 0 };
        u32 index{ kInvalidIndex };

        [[nodiscard]] bool valid() const noexcept { return index != kInvalidIndex; }
    };

    struct AnimStateChangeEvent
    {
        std::string stateName;
        std::string layerName;
        bool entered{ true };
    };

    // ---- Per-Character Small Runtime State (zero alloc in steady state) -------------
    struct AnimGraphLayerRuntime
    {
        u32 currentState{ 0 };
        u32 prevState{ 0 };
        f32 stateTime{ 0.0f };
        f32 prevStateTime{ 0.0f };
        f32 normalizedTime{ 0.0f };
        f32 transitionElapsed{ 0.0f };
        f32 transitionDuration{ 0.0f };
        AnimTransitionCurve transitionCurve{ AnimTransitionCurve::SmoothStep };
        AnimInterruptMode activeInterrupt{ AnimInterruptMode::Both };
        bool inTransition{ false };
        u32 activeTransitionIdx{ kInvalidIndex };
        std::array<f32, kMaxSyncGroupsPerLayer> syncPhases{};

        // Inertial blending + fast cursors + cached mask weights (T22.1 lead review)
        InertialBlendState inertialState;
        Pose prevOutputPose;
        Pose lastOutputPose;
        f32 lastDt{ 0.0f };
        bool hasLastOutput{ false };
        AnimSampleCursor curA, curB, curPrevA, curPrevB;
        std::vector<f32> cachedMaskWeights;
        u64 cachedMaskSkel{ 0 };
        u32 cachedMaskVersion{ 0 };
        Pose scratchPose;
        Pose scratchPrevPose;
        Pose scratchRefPose;
        f32 duration{ 0.0f }, prevDuration{ 0.0f };  // of the two states in the last frame; that of a blend changes with its parameters
        // What a blend begins with: the state before, or, when it interrupts another one, the pose that was seen then
        bool fromPicture{ false };
        Pose picture;
        f32 fromShown{ 0.0f }, shown{ 0.0f };        // how much of the layer is seen (0 = Empty)
        // By state, only for states that are graphs themselves
        std::vector<std::unique_ptr<struct AnimGraphPlayer>> subs;
        std::vector<std::unique_ptr<MatchRun>> matches;  // the same for motion matching
    };

    struct AnimGraphPlayer
    {
        std::shared_ptr<const CompiledAnimGraph> graph;
        u64 graphId{ 0 };
        u32 graphRevision{ 0 };
        std::vector<f32> params;
        std::vector<CondVal> propValues;
        std::vector<CondVal> factValues;
        std::vector<AnimGraphLayerRuntime> layers;
        std::vector<u32> outer;  // for a graph in a state: which parameter of the graph around it each of its own takes its value from
        MatchWish wish;          // T26.11: where the body is wanted, for states that match motion; set before evaluate()
        bool led{ false };       // out: the clips of such a state move the character

        // Hot-reload safe bind: keeps parameter values and each layer's state/time by name.
        void bind(u64 assetId, u32 revision, std::shared_ptr<const CompiledAnimGraph> compiled);
        void resetToDefaults();
        // Makes the players of the graphs in its states. evaluate() does it too; before it, their properties and facts can be filled in.
        void prepare(const content::AssetDatabase& assets, u32 depth = 0);

        void setParam(u32 index, f32 value) noexcept
        {
            if (index < params.size()) params[index] = value;
        }
        [[nodiscard]] f32 getParam(u32 index, f32 def = 0.0f) const noexcept
        {
            return index < params.size() ? params[index] : def;
        }
        [[nodiscard]] bool setParamByName(std::string_view name, f32 value) noexcept;
        [[nodiscard]] f32 getParamByName(std::string_view name, f32 def = 0.0f) const noexcept;
        [[nodiscard]] std::string_view currentStateName(u32 layerIdx = 0) const noexcept;

        // Evaluates all layers in-place (zero heap alloc once bound and warmed up).
        void evaluate(f32 dt, const content::SkeletonAsset& skel, const content::AssetDatabase& assets,
                      bool useInertialGlobal, Pose& outPose, RootMotionDelta* outRootMotion = nullptr,
                      std::vector<std::pair<std::string, f32>>* outAnimEvents = nullptr,
                      std::vector<AnimStateChangeEvent>* outStateEvents = nullptr,
                      u32 maskVersion = 0, u32 subDepth = 0);

        // Save / restore for saved games (T21.7)
        [[nodiscard]] JsonValue saveState() const;
        void applySavedState(const JsonValue& saved, const content::AssetDatabase& assets);
    };

    // Live editor diagnostics (called only by the editor UI for the watched entity; zero runtime cost).
    struct TransitionLiveDiag
    {
        bool active{ false };
        bool conditionMet{ false };
        bool blockedByExitTime{ false };
        bool blockedByInterrupt{ false };
        bool blockedBySelf{ false };
        f32 progress{ 0.0f };
        std::string reason;
    };

    [[nodiscard]] TransitionLiveDiag inspectTransitionLive(const CompiledAnimGraph& graph,
                                                           const AnimGraphPlayer& player,
                                                           u32 layerIdx, u32 transitionIdx);

    // ---- Asset I/O, hot-reload & scene helpers --------------------------------------
    u64 loadAnimGraphFile(content::AssetDatabase& assets, const std::string& path);
    bool saveAnimGraphFile(const std::string& diskPath, const AnimGraphDoc& doc);
    // Recompiles an in-memory graph asset; keeps the previous compiled graph if `jsonText` has errors.
    bool updateAnimGraphAsset(content::AssetDatabase& assets, u64 id, const std::string& jsonText, std::string& outError);
    // Polls all loaded `.achanimgraph` assets on disk and hot-reloads changed files.
    std::vector<std::string> pollAnimGraphHotReload(content::AssetDatabase& assets);

    // Scene/component parameter access (supports cached handles & scripts; safe before first update).
    [[nodiscard]] i32 findEntityAnimParam(world::Scene& scene, const content::AssetDatabase& assets, ecs::EntityId entity,
                                          std::string_view name);
    void setEntityAnimParamByIndex(world::Scene& scene, const content::AssetDatabase& assets, ecs::EntityId entity,
                                   i32 paramIndex, f32 value);
    [[nodiscard]] f32 getEntityAnimParamByIndex(const world::Scene& scene, ecs::EntityId entity,
                                                i32 paramIndex, f32 fallback = 0.0f);
    void setEntityAnimParam(world::Scene& scene, const content::AssetDatabase& assets, ecs::EntityId entity,
                            std::string_view name, f32 value);
    void setEntityAnimParamFast(world::SkinnedMeshComponent& sk, const content::AssetDatabase& assets,
                                AnimParamHandle& handle, std::string_view name, f32 value);
    void setEntityAnimTrigger(world::Scene& scene, const content::AssetDatabase& assets, ecs::EntityId entity,
                              std::string_view name);
    [[nodiscard]] f32 getEntityAnimParam(const world::Scene& scene, ecs::EntityId entity,
                                         std::string_view name, f32 fallback = 0.0f);
    [[nodiscard]] std::string getEntityAnimState(const world::Scene& scene, ecs::EntityId entity,
                                                 std::string_view layerName = {});
    [[nodiscard]] const AnimGraphPlayer* inspectEntityAnimGraph(const world::SkinnedMeshComponent& sk) noexcept;
    [[nodiscard]] AnimGraphPlayer* mutableEntityAnimGraph(world::SkinnedMeshComponent& sk) noexcept;

    // Built-in / project graph generators
    [[nodiscard]] AnimGraphDoc makeStarterAnimGraph(const std::string& name);
    [[nodiscard]] AnimGraphDoc makeHeroLocomotionGraphDoc();
    [[nodiscard]] AnimGraphDoc makeMannequinLocomotionGraphDoc();
    u64 ensureHeroLocomotionGraph(content::AssetDatabase& assets);
    u64 ensureMannequinLocomotionGraph(content::AssetDatabase& assets);

    // Self-test (T22.4): parity, damaged files, conditions on props/facts, layers, sync groups,
    // hot-reload, saved games, scripts, multi-threaded (>3 chars) & 100-char CPU benchmark.
    [[nodiscard]] std::string checkAnimGraphEditor(content::AssetDatabase& assets);
    [[nodiscard]] std::string checkAnimGraphBlending(content::AssetDatabase& assets);
}
