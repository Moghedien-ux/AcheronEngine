#pragma once
// =====================================================================================
// T23.1: Dynamic Bones — CPU XPBD secondary-motion simulation for bone chains
// (garments, capes, skirts, coats, hair, tails, straps, chains).
//
// Runs in AnimSystem after the animated pose (clip, graph, IK, look-at, HeroComponent)
// and before the GPU skinning palette, parallelised per character on JobSystem.
// Docs/Gameplay/Phase23.md.
// =====================================================================================

#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Math/Math.h>
#include <Acheron/World/Components.h>
#include <Acheron/World/Fur.h>
#include <array>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace acheron::world
{
    class Scene;
    struct SkinnedMeshComponent;
    struct DynamicBonesComponent;
}

namespace acheron
{
    class JobSystem;
}

namespace acheron::anim
{
    struct Pose;

    // 3-point curve along a chain: root (u=0), mid (u=0.5), tip (u=1).
    struct ChainCurve
    {
        f32 root{ 0.5f };
        f32 mid{ 0.25f };
        f32 tip{ 0.1f };

        [[nodiscard]] f32 evaluate(f32 u) const noexcept
        {
            const f32 t = u < 0.0f ? 0.0f : (u > 1.0f ? 1.0f : u);
            if (t <= 0.5f)
            {
                const f32 s = t * 2.0f;
                return root + (mid - root) * s;
            }
            const f32 s = (t - 0.5f) * 2.0f;
            return mid + (tip - mid) * s;
        }
    };

    enum class DynamicBonePreset : i32
    {
        Custom = 0,
        Cape,
        Skirt,
        Coat,
        Hair,
        Tail,
        Strap,
        Chain,
        Count
    };

    [[nodiscard]] const char* presetName(DynamicBonePreset preset) noexcept;

    struct DynamicBoneGroup
    {
        std::string name{ "Chain" };
        DynamicBonePreset preset{ DynamicBonePreset::Coat };
        bool enabled{ true };

        // Root bone names of the chains in this group (each root walks its descendants).
        std::vector<std::string> roots;
        bool tieSideways{ false };    // link corresponding depth joints of adjacent chains
        bool closedRing{ false };     // also link last chain to first chain (closed skirts)
        f32 sideStiffness{ 0.70f };   // 0..1 sideways constraint stiffness

        // Per-chain-parameter curves (root -> mid -> tip)
        ChainCurve stiffness{ 0.45f, 0.18f, 0.06f };  // 0..1 pull toward animated pose
        ChainCurve damping{ 0.25f, 0.20f, 0.15f };    // 0..1 velocity damping
        ChainCurve gravity{ 0.80f, 1.00f, 1.00f };    // multiplier on -9.81 m/s^2
        ChainCurve wind{ 0.25f, 0.55f, 0.85f };       // multiplier on engine wind

        f32 radiusRoot{ 0.025f };     // m, collision radius at root
        f32 radiusTip{ 0.020f };      // m, collision radius at tip

        f32 angleLimitDeg{ 55.0f };   // cone half-angle limit per joint (degrees, 180 = free)
        f32 strength{ 1.0f };         // 0..1 overall blend over animated pose
        f32 windMultiplier{ 1.0f };   // 0..4 group wind scale (also script-accessible)
        f32 drag{ 2.5f };             // 1/s air drag
        f32 inertia{ 0.85f };         // 0..1 world-motion transfer
        f32 bodyMargin{ 0.020f };     // m extra clearance from body capsules
        f32 friction{ 0.30f };        // 0..1 collision tangential friction
        bool collideBody{ true };     // collide with character body capsules
        bool collideGround{ true };   // collide with terrain / ground plane
        f32 groundOffset{ 0.02f };    // m clearance above ground
        i32 substeps{ 4 };            // XPBD substeps per 1/60 s fixed step (1..12)
    };

    // Fills simulation fields of `g` from a preset (preserving name and roots).
    void applyDynamicBonePreset(DynamicBoneGroup& g, DynamicBonePreset preset);
    [[nodiscard]] DynamicBonePreset guessPresetForBone(std::string_view boneName) noexcept;

    // Compact text serialization stored in DynamicBonesComponent::groups (reflected string).
    [[nodiscard]] std::string serializeDynamicBoneGroups(std::span<const DynamicBoneGroup> groups);
    [[nodiscard]] std::vector<DynamicBoneGroup> deserializeDynamicBoneGroups(std::string_view text);

    // Script / convenience helpers: read or set strength and wind multiplier of a group by name.
    bool setDynamicBoneGroupStrength(world::DynamicBonesComponent& comp, std::string_view groupName, f32 strength);
    [[nodiscard]] f32 getDynamicBoneGroupStrength(const world::DynamicBonesComponent& comp, std::string_view groupName, f32 fallback = 0.0f);
    bool setDynamicBoneGroupWind(world::DynamicBonesComponent& comp, std::string_view groupName, f32 wind);
    [[nodiscard]] f32 getDynamicBoneGroupWind(const world::DynamicBonesComponent& comp, std::string_view groupName, f32 fallback = 0.0f);

    // Sibling-chain detection for the editor's "Make Dynamic (Tie N Siblings)" suggestion.
    struct SiblingChainSuggestion
    {
        std::vector<i32> boneIndices;  // sorted in spatial/angular order around parent
        std::string groupName;
        DynamicBonePreset preset{ DynamicBonePreset::Coat };
        bool closedRing{ false };
    };
    [[nodiscard]] SiblingChainSuggestion detectSiblingChains(const content::SkeletonAsset& skel, i32 selectedBone);

    // Global simulation toggle (independent of RenderSettings; CLI --no-dynamic-bones).
    void setDynamicBonesEnabled(bool enabled) noexcept;
    [[nodiscard]] bool dynamicBonesEnabled() noexcept;

    struct DynamicBonesStats
    {
        u32 activeComponents{ 0 };
        u32 sleepingComponents{ 0 };
        u32 activeChains{ 0 };
        u32 activeParticles{ 0 };
        f32 lastCpuMs{ 0.0f };
    };
    [[nodiscard]] DynamicBonesStats lastDynamicBonesStats() noexcept;

    // Viewport debug visualization snapshot extracted from an entity's runtime state.
    struct DynamicBoneDebugData
    {
        struct Segment { Vec3 a, b; f32 radiusA, radiusB; bool sleeping; };
        struct Tie { Vec3 a, b; };
        struct Cone { Vec3 origin, axis; f32 halfAngleRad, length; };
        struct Capsule { Vec3 a, b; f32 radius; };
        std::vector<Segment> segments;
        std::vector<Tie> ties;
        std::vector<Cone> cones;
        std::vector<Capsule> capsules;
        bool hasGround{ false };
        Vec3 groundPoint{};
        Vec3 groundNormal{ 0, 1, 0 };
    };
    bool extractDynamicBoneDebug(const world::DynamicBonesComponent& comp, DynamicBoneDebugData& out);

    // Resets simulation state on a component (next frame re-initializes to animated pose).
    void resetDynamicBones(world::DynamicBonesComponent& comp);

    // Bakes the entity's running animation + dynamic bones into a new AnimClipAsset.
    [[nodiscard]] content::AnimClipAsset bakeDynamicBonesToClip(
        world::Scene& scene, ecs::EntityId entity, const content::AssetDatabase& assets,
        f32 durationSeconds, u32 sampleRateHz = 30, f32 warmupSeconds = 0.5f);

    // Called from AnimSystem::updateSceneAnimations (Phase 1 saves animated pose; Phase 2 simulates in parallel).
    void saveAnimatedPoseForDynamicBones(world::DynamicBonesComponent& comp, const Pose& pose);
    void updateSceneDynamicBones(world::Scene& scene, const content::AssetDatabase& assets,
                                 f32 dt, bool advanceTime, bool inPlayMode,
                                 const DVec3* cameraPos, JobSystem* jobs);

    // ---- T23.1 Demo garment (--dynamic-bones-demo): 8-chain x 4-bone skinned battle coat for the hero ----
    inline constexpr const char* kHeroCoatMesh     = "builtin://mesh/hero_coat";
    inline constexpr const char* kHeroCoatSkeleton = "builtin://skeleton/hero_coat";
    inline constexpr const char* kHeroCoatMaterial = "builtin://material/Hero Coat";

    [[nodiscard]] content::SkeletonAsset makeHeroCoatSkeleton();
    [[nodiscard]] content::MeshData makeHeroCoatMesh(u32 cols = 32, u32 rows = 20);
    ecs::EntityId attachHeroCoat(world::Scene& scene, content::AssetDatabase& assets, ecs::EntityId heroRoot);

    // Self-test + CPU benchmark (20 chains and 100 chains of 4 bones). Empty string = passed.
    [[nodiscard]] std::string checkDynamicBones(content::AssetDatabase& assets);
}
