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
    class Scene;
    class AssetManager;
    class PhysicsWorld;
    class AudioEngine;
    class Input;
    class DebugRenderer;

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

        [[nodiscard]] RenderCameraData computeCameraData(const Scene& scene, Extent2u viewport) const;
        [[nodiscard]] bool isGrounded() const noexcept { return m_grounded; }
        [[nodiscard]] f32 horizontalSpeed() const noexcept { return m_planarSpeed; }
        [[nodiscard]] f32 viewYaw() const noexcept { return m_camYaw; }
        [[nodiscard]] Vec3 lookDirection() const noexcept;

        f32 walkSpeed{ 6.2f };
        f32 sprintSpeed{ 11.0f };
        f32 jumpVelocity{ 7.8f };
        f32 cameraDistance{ 6.8f };
        f32 cameraHeight{ 2.15f };
        bool firstPerson{ false };

    protected:
        virtual void onJump(GameplayContext& ctx);
        virtual void onPrimaryAction(GameplayContext& ctx);

        f32 m_camYaw{ 0.0f };
        f32 m_camPitch{ -0.22f };
        f32 m_facingYaw{ 0.0f };
        f32 m_verticalVel{ 0.0f };
        f32 m_planarSpeed{ 0.0f };
        f32 m_coyoteTimer{ 0.0f };
        bool m_grounded{ true };
        i32 m_jumpsRemaining{ 1 };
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
            b.desc("Free-camera demolition challenge: fire kinetic spheres (G) to topple structures!");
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
}
