#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/ECS/Entity.h>
#include <Acheron/Gameplay/Reflection.h>
#include <Acheron/Math/Math.h>
#include <Acheron/Renderer/RenderCamera.h>
#include <functional>
#include <string>
#include <vector>

namespace acheron
{
    class Engine;
    class Scene;
    class AssetManager;
    class PhysicsWorld;
    class AudioEngine;
    class Input;
    class DebugRenderer;

    namespace ui
    {
        class AcheronUI;
        struct Rect;
    }

    namespace ecs
    {
        struct TransformComponent;
        struct RigidBodyComponent;
        struct MeshRendererComponent;
    }

    struct GameplayContext
    {
        Scene* scene{ nullptr };
        AssetManager* assets{ nullptr };
        PhysicsWorld* physics{ nullptr };
        AudioEngine* audio{ nullptr };
        const Input* input{ nullptr };
        DebugRenderer* debug{ nullptr };
        f32 elapsedTime{ 0.0f };
        bool inputCapturedByUi{ false };

        std::function<void(i32)> addScore;
        std::function<void(const std::string&)> postBanner;
        std::function<void(const Vec3&, const Vec3&)> launchOrb;
    };

    // Base C++ class attachable to any Entity in Acheron (analogous to custom actor/script classes)
    class Vessel : public AcheronObject
    {
        ACH_CLASS(Vessel, AcheronObject, Vessel)
    public:
        static void reflectProperties(TypeBuilder<Vessel>& b)
        {
            b.desc("Base gameplay controller class attachable to any scene entity.")
             .prop("tickEnabled", "Tick Enabled", &Vessel::tickEnabled);
        }

        void bindEntity(ecs::EntityId id) noexcept { m_entity = id; }
        [[nodiscard]] ecs::EntityId entity() const noexcept { return m_entity; }

        virtual void onSpawn(GameplayContext& ctx) { (void)ctx; }
        virtual void onTick(GameplayContext& ctx, f32 dt) { (void)ctx; (void)dt; }
        virtual void onCollision(GameplayContext& ctx, ecs::EntityId other, f32 impulse)
        {
            (void)ctx; (void)other; (void)impulse;
        }
        virtual void onDestroy(GameplayContext& ctx) { (void)ctx; }

        bool tickEnabled{ true };

    protected:
        ecs::TransformComponent* getTransform(GameplayContext& ctx) const;
        ecs::RigidBodyComponent* getRigidBody(GameplayContext& ctx) const;
        ecs::MeshRendererComponent* getMeshRenderer(GameplayContext& ctx) const;

        ecs::EntityId m_entity{ ecs::kNullEntity };
    };

    // Base C++ playable Character / Pawn class with built-in locomotion, jumping, and 3rd/1st-person camera
    class Avatar : public Vessel
    {
        ACH_CLASS(Avatar, Vessel, Avatar)
    public:
        static void reflectProperties(TypeBuilder<Avatar>& b)
        {
            b.desc("Playable character base class with movement, jumping, skeletal locomotion, and camera rig.")
             .prop("walkSpeed",      "Walk Speed (m/s)",  &Avatar::walkSpeed,      1.0f, 25.0f, 0.2f)
             .prop("sprintSpeed",    "Sprint Speed",      &Avatar::sprintSpeed,    2.0f, 40.0f, 0.2f)
             .prop("jumpVelocity",   "Jump Velocity",     &Avatar::jumpVelocity,   1.0f, 25.0f, 0.2f)
             .prop("cameraDistance", "Camera Arm Dist",   &Avatar::cameraDistance, 1.5f, 18.0f, 0.2f)
             .prop("cameraHeight",   "Camera Height",     &Avatar::cameraHeight,   0.5f,  6.0f, 0.1f)
             .prop("firstPerson",    "First-Person Mode", &Avatar::firstPerson);
        }

        void onSpawn(GameplayContext& ctx) override;
        void onTick(GameplayContext& ctx, f32 dt) override;

        [[nodiscard]] RenderCameraData computeCameraData(const Scene& scene, Extent2u viewport, const AssetManager* assets = nullptr) const;
        [[nodiscard]] bool isGrounded() const noexcept { return m_grounded; }
        [[nodiscard]] bool isAiming() const noexcept { return m_aiming; }
        [[nodiscard]] bool isCrouching() const noexcept { return m_crouching; }
        [[nodiscard]] bool isMantling() const noexcept { return m_mantling; }
        [[nodiscard]] bool isGrappling() const noexcept { return m_grappling; }
        [[nodiscard]] bool isClimbing() const noexcept { return m_climbing; }
        [[nodiscard]] bool isSwimming() const noexcept { return m_swimming; }
        [[nodiscard]] bool hasNearbyInteractable() const noexcept { return !m_activeInteractPrompt.empty(); }
        [[nodiscard]] const std::string& activeInteractPrompt() const noexcept { return m_activeInteractPrompt; }
        [[nodiscard]] f32 horizontalSpeed() const noexcept { return m_planarSpeed; }
        [[nodiscard]] f32 viewYaw() const noexcept { return m_camYaw; }
        [[nodiscard]] Vec3 lookDirection() const noexcept;

        void addCameraTrauma(f32 amount) noexcept { m_cameraTrauma = (std::min)(1.0f, m_cameraTrauma + amount); }
        static void triggerEnemyRagdoll(Scene& scene, ecs::EntityId target, const Vec3& impulseDir);

        f32 walkSpeed{ 6.2f };
        f32 sprintSpeed{ 11.0f };
        f32 jumpVelocity{ 7.8f };
        f32 cameraDistance{ 6.8f };
        f32 cameraHeight{ 2.15f };
        bool firstPerson{ false };
        // Opt-in flag for sample action/expedition mechanics; FALSE by default so base Avatar stays 100% genre-agnostic!
        bool enableSampleActionKit{ false };

    protected:
        virtual void onJump(GameplayContext& ctx);
        virtual void onPrimaryAction(GameplayContext& ctx);
        bool tryLedgeMantle(GameplayContext& ctx, const Vec3& fwdDir);
        bool tryVaultOrBarricade(GameplayContext& ctx, bool pressSpace, bool pressInteract);
        bool tryGrappleAnchor(GameplayContext& ctx);
        bool tryLatchClimbWall(GameplayContext& ctx);
        void fireHitscanWeapon(GameplayContext& ctx, i32 pellets, f32 spreadRad, f32 damagePerPellet, f32 range, const Vec4& tracerColor);

        f32 m_camYaw{ 0.0f };
        f32 m_camPitch{ -0.22f };
        f32 m_facingYaw{ 0.0f };
        f32 m_verticalVel{ 0.0f };
        f32 m_planarSpeed{ 0.0f };
        f32 m_coyoteTimer{ 0.0f };
        bool m_grounded{ true };
        i32 m_jumpsRemaining{ 1 };

        // Acheron 7.0 / 8.0 Multi-Genre Third-Person Mechanics (Aim, Mantle, Grapple, Vault)
        bool m_aiming{ false };
        f32  m_aimBlend{ 0.0f };
        bool m_crouching{ false };
        f32  m_crouchBlend{ 0.0f };
        bool m_mantling{ false };
        f32  m_mantleProgress{ 0.0f };
        Vec3 m_mantleStart{ 0.0f };
        Vec3 m_mantleTarget{ 0.0f };
        bool m_grappling{ false };
        f32  m_grappleProgress{ 0.0f };
        Vec3 m_grappleStart{ 0.0f };
        Vec3 m_grappleTarget{ 0.0f };
        Vec3 m_grappleAnchorPos{ 0.0f };
        bool m_climbing{ false };
        ecs::EntityId m_climbWallEntity{ ecs::kNullEntity };
        bool m_swimming{ false };
        f32  m_dodgeTimer{ 0.0f };
        Vec3 m_dodgeDir{ 0.0f, 0.0f, 1.0f };
        f32  m_cameraTrauma{ 0.0f };
        f32  m_shakeClock{ 0.0f };
        f32  m_strideDist{ 0.0f };
        std::string m_activeInteractPrompt;
    };

    struct RealmHudState
    {
        std::string directiveTitle;
        std::string objectiveText;
        std::string bannerText;
        f32 bannerTimer{ 0.0f };
        i32 score{ 0 };
        i32 targetScore{ 0 };
        f32 timeRemaining{ 0.0f };
        bool showTimer{ false };
        bool showScore{ false };
        bool completed{ false };
    };

    // Base C++ World/Match Rules class (controls playable Avatar possession, scoring, timers, match flow)
    class RealmDirective : public AcheronObject
    {
        ACH_CLASS(RealmDirective, AcheronObject, RealmDirective)
    public:
        static void reflectProperties(TypeBuilder<RealmDirective>& b)
        {
            b.desc("Base world rules & match flow controller.")
             .prop("autoPossessAvatar", "Possess Playable Avatar", &RealmDirective::autoPossessAvatar)
             .prop("defaultAvatarClass", "Default Avatar Class",   &RealmDirective::defaultAvatarClass)
             .prop("timeLimitSeconds",  "Match Time Limit (s)",    &RealmDirective::timeLimitSeconds, 0.0f, 600.0f, 5.0f)
             .prop("targetScore",       "Target Score",            &RealmDirective::targetScore, 0, 10000);
        }

        virtual void onRealmBegin(GameplayContext& ctx);
        virtual void onRealmTick(GameplayContext& ctx, f32 dt);
        virtual void onRealmEnd(GameplayContext& ctx) { (void)ctx; }
        virtual void onScoreAdded(GameplayContext& ctx, i32 delta);

        // Extensible per-game Play-Mode HUD hook (games/samples draw their own custom HUD via AcheronUI; return true to own full HUD)
        virtual bool onDrawGameHud(Engine& engine, ui::AcheronUI& ui, ui::Rect viewport);

        [[nodiscard]] const RealmHudState& hudState() const noexcept { return m_hud; }
        void postBanner(const std::string& text, f32 duration = 2.8f);

        bool autoPossessAvatar{ true };
        std::string defaultAvatarClass{ "SentinelAvatar" };
        f32 timeLimitSeconds{ 0.0f };
        i32 targetScore{ 0 };

    protected:
        RealmHudState m_hud{};
    };

    // Built-in standard Directives
    class FreeRoamDirective : public RealmDirective
    {
        ACH_CLASS(FreeRoamDirective, RealmDirective, RealmDirective)
    public:
        FreeRoamDirective() { autoPossessAvatar = true; defaultAvatarClass = "SentinelAvatar"; }
        static void reflectProperties(TypeBuilder<FreeRoamDirective>& b)
        {
            b.desc("Open exploration directive: control a playable Avatar or shoot physics orbs.");
        }
        void onRealmBegin(GameplayContext& ctx) override;
    };

    class ArenaTrialDirective : public RealmDirective
    {
        ACH_CLASS(ArenaTrialDirective, RealmDirective, RealmDirective)
    public:
        ArenaTrialDirective() { autoPossessAvatar = true; defaultAvatarClass = "SentinelAvatar"; timeLimitSeconds = 90.0f; targetScore = 500; }
        static void reflectProperties(TypeBuilder<ArenaTrialDirective>& b)
        {
            b.desc("Timed Relic Trial: sprint, jump, and collect glowing Relics around the arena!");
        }
        void onRealmBegin(GameplayContext& ctx) override;
        void onRealmTick(GameplayContext& ctx, f32 dt) override;
    };

    class DemolitionDirective : public RealmDirective
    {
        ACH_CLASS(DemolitionDirective, RealmDirective, RealmDirective)
    public:
        DemolitionDirective() { autoPossessAvatar = false; timeLimitSeconds = 60.0f; targetScore = 1000; }
        static void reflectProperties(TypeBuilder<DemolitionDirective>& b)
        {
            b.desc("Free-camera physics sandbox directive: fire kinetic spheres (G) to test rigid-body structures.");
        }
        void onRealmBegin(GameplayContext& ctx) override;
    };

    // C++ Class Generator ("Class Forge") — creates user-derived .h/.cpp source files inside the project!
    struct ForgePropertySpec
    {
        std::string name;
        std::string displayName;
        PropertyType type{ PropertyType::Float };
        std::string defaultValue{ "1.0f" };
    };

    class ClassForge final
    {
    public:
        static Result<std::pair<std::string, std::string>> generateClassFiles(
            const std::string& outputDir,
            const std::string& className,
            const std::string& baseClassName,
            ClassCategory category,
            const std::vector<ForgePropertySpec>& props);
    };

    // =========================================================================
    // Acheron 16.0: Native C++ Gameplay Class Hierarchy
    // Actor & GameMode — pure C++ counterpart to AcheronScript (.achs) scripting.
    // These are reflected, serializable, and instantiable via ClassRegistry,
    // giving developers scripted vs. native C++ gameplay duality:
    //   - .achs scripts  = visual/scripted gameplay
    //   - C++ classes    = native code gameplay
    // Both attach to entities via ScriptComponent / Vessel / new component system.
    // =========================================================================

    // Base native C++ gameplay object that owns components and can be placed in a scene.
    class Actor : public AcheronObject
    {
        ACH_CLASS(Actor, AcheronObject, Object)
    public:
        static void reflectProperties(TypeBuilder<Actor>& b)
        {
            b.desc("Base native C++ gameplay object. Owns components and can be placed in a scene.")
             .prop("actorName",      "Actor Name",    &Actor::actorName)
             .prop("actorTag",       "Actor Tag",     &Actor::actorTag)
             .prop("isPlayerControlled", "Player Controlled", &Actor::isPlayerControlled)
             .prop("spawnAtStart",   "Spawn At Start", &Actor::spawnAtStart);
        }

        Actor() = default;
        virtual ~Actor() = default;

        virtual void onSpawn(GameplayContext& ctx) { (void)ctx; }
        virtual void onTick(GameplayContext& ctx, f32 dt) { (void)ctx; (void)dt; }
        virtual void onDestroy(GameplayContext& ctx) { (void)ctx; }

        [[nodiscard]] const std::string& name() const noexcept { return actorName; }
        [[nodiscard]] const std::string& tag() const noexcept { return actorTag; }
        [[nodiscard]] bool isPlayer() const noexcept { return isPlayerControlled; }
        [[nodiscard]] ecs::EntityId boundEntity() const noexcept { return boundEntityId; }
        void bindEntity(ecs::EntityId id) noexcept { boundEntityId = id; }

        std::string actorName{ "Actor" };
        std::string actorTag{ "Default" };
        bool isPlayerControlled{ false };
        bool spawnAtStart{ true };

    protected:
        ecs::EntityId boundEntityId{ ecs::kNullEntity };
    };

    // Native C++ GameMode — world rules / match flow controller (singleton per scene).
    class GameMode : public AcheronObject
    {
        ACH_CLASS(GameMode, AcheronObject, RealmDirective)
    public:
        static void reflectProperties(TypeBuilder<GameMode>& b)
        {
            b.desc("Native C++ world rules & match flow controller.")
             .prop("gameModeName",   "GameMode Name",   &GameMode::gameModeName)
             .prop("timeLimit",      "Time Limit (s)",  &GameMode::timeLimit_,      0.0f, 3600.0f, 5.0f)
             .prop("targetScore",    "Target Score",    &GameMode::targetScore_,    0, 100000)
             .prop("defaultPlayerClass", "Default Player Class", &GameMode::defaultPlayerClass)
             .prop("autoSpawnPlayer", "Auto Spawn Player", &GameMode::autoSpawnPlayer_);
        }

        GameMode() = default;
        virtual ~GameMode() = default;

        virtual void onRealmBegin(GameplayContext& ctx) { (void)ctx; }
        virtual void onRealmTick(GameplayContext& ctx, f32 dt) { (void)ctx; (void)dt; }
        virtual void onRealmEnd(GameplayContext& ctx) { (void)ctx; }
        virtual void onScoreAdded(GameplayContext& ctx, i32 delta) { (void)ctx; (void)delta; }

        [[nodiscard]] bool matchActive() const noexcept { return matchActive_; }
        [[nodiscard]] f32 matchTime() const noexcept { return matchTime_; }
        [[nodiscard]] i32 currentScore() const noexcept { return currentScore_; }

        void setMatchActive(bool active) noexcept { matchActive_ = active; }
        void addScore(i32 delta) { currentScore_ += delta; }

        std::string gameModeName{ "DefaultGameMode" };
        bool matchActive_{ false };
        f32 matchTime_{ 0.0f };
        f32 timeLimit_{ 0.0f };
        i32 targetScore_{ 0 };
        i32 currentScore_{ 0 };
        std::string defaultPlayerClass{ "Avatar" };
        bool autoSpawnPlayer_{ true };
    };
}
