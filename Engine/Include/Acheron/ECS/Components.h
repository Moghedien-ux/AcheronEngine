#pragma once

#include <Acheron/Animation/Animation.h>
#include <Acheron/Core/Types.h>
#include <Acheron/ECS/Entity.h>
#include <Acheron/Gameplay/GameplayFramework.h>
#include <Acheron/Math/Math.h>
#include <Acheron/Scripting/AcheronScript.h>
#include <Acheron/Scripting/ConduitGraph.h>
#include <Acheron/VFX/EmberVFX.h>
#include <array>
#include <memory>
#include <string>
#include <vector>

namespace acheron::ecs
{
    struct TagComponent
    {
        std::string name{ "Entity" };
        std::string tag{ "Default" };
        bool active{ true };
    };

    struct TransformComponent
    {
        Vec3 position{ 0.0f, 0.0f, 0.0f };
        Quat rotation{ Quat::identity() };
        Vec3 scale{ 1.0f, 1.0f, 1.0f };

        EntityId parent{ kNullEntity };
        std::vector<EntityId> children;

        Mat4 worldMatrix{ Mat4::identity() };
        Vec3 worldPosition{ 0.0f, 0.0f, 0.0f };
        Quat worldRotation{ Quat::identity() };
        Vec3 worldScale{ 1.0f, 1.0f, 1.0f };

        [[nodiscard]] Mat4 localMatrix() const noexcept
        {
            return Mat4::trs(position, rotation, scale);
        }

        [[nodiscard]] Vec3 forward() const noexcept { return worldRotation.rotate(Vec3::unitZ()).normalized(); }
        [[nodiscard]] Vec3 right()   const noexcept { return worldRotation.rotate(Vec3::unitX()).normalized(); }
        [[nodiscard]] Vec3 up()      const noexcept { return worldRotation.rotate(Vec3::unitY()).normalized(); }
    };

    struct MeshRendererComponent
    {
        MeshHandle mesh{};
        MaterialHandle material{};
        std::string meshName;
        std::string materialName;
        std::vector<std::string> materialOverrides;
        bool useMeshSubmeshMaterials{ true };
        Vec4 colorTint{ 1.0f, 1.0f, 1.0f, 1.0f };
        bool castShadows{ true };
        bool receiveShadows{ true };
        bool visible{ true };
        bool wireframe{ false };
    };

    struct AnimatorComponent
    {
        SkeletonHandle skeleton{};
        std::string skeletonName;

        std::string activeClipName{ "Idle" };
        std::string previousClipName;
        f32 time{ 0.0f };
        f32 prevTime{ 0.0f };
        f32 speed{ 1.0f };
        f32 blendDuration{ 0.18f };
        f32 blendElapsed{ 1.0f };
        bool playing{ true };
        bool looping{ true };
        bool drawSkeleton{ false };
        bool enableFootIK{ true };
        AnimStateMachine stateMachine{};

        bool hasValidPose{ false };
        std::array<Mat4, kMaxBones> skinMatrices{};
        std::vector<Vec3> boneModelPositions;

        AnimatorComponent()
        {
            for (auto& m : skinMatrices) m = Mat4::identity();
        }

        void playClip(const std::string& clipName, f32 crossFadeSec = 0.18f)
        {
            if (activeClipName == clipName) return;
            previousClipName = activeClipName;
            prevTime         = time;
            activeClipName   = clipName;
            time             = 0.0f;
            blendDuration    = (std::max)(0.01f, crossFadeSec);
            blendElapsed     = 0.0f;
            playing          = true;
        }
    };

    struct MotionTrackComponent
    {
        std::vector<MotionKeyframe> keyframes;
        f32 currentTime{ 0.0f };
        f32 duration{ 4.0f };
        f32 playbackSpeed{ 1.0f };
        bool playing{ true };
        bool looping{ true };
        bool animateColor{ false };
        bool animateLight{ false };
        bool animateCamera{ false };
        bool previewCamera{ false };
        f32 sampledCameraFov{ 60.0f };
    };

    struct VesselComponent
    {
        std::string className;
        std::shared_ptr<Vessel> instance;
        bool spawned{ false };

        void instantiate(const std::string& clsName, EntityId owner)
        {
            className = clsName;
            spawned   = false;
            if (clsName.empty())
            {
                instance.reset();
                return;
            }
            auto obj = ClassRegistry::instance().create(clsName);
            if (auto* v = dynamic_cast<Vessel*>(obj.get()))
            {
                (void)obj.release();
                instance.reset(v);
                instance->bindEntity(owner);
            }
            else
            {
                instance.reset();
            }
        }
    };

    enum class LightType : u8
    {
        Directional = 0,
        Point       = 1,
        Spot        = 2
    };

    struct LightComponent
    {
        LightType type{ LightType::Point };
        Vec3 color{ 1.0f, 0.96f, 0.90f };
        f32 intensity{ 6.0f };
        f32 range{ 16.0f };
        f32 innerConeDeg{ 22.0f };
        f32 outerConeDeg{ 38.0f };
        bool castShadows{ true };
        bool enabled{ true };
    };

    struct CameraComponent
    {
        f32 fovDeg{ 60.0f };
        f32 nearZ{ 0.1f };
        f32 farZ{ 500.0f };
        bool primary{ false };
    };

    enum class BodyType : u8
    {
        Static    = 0,
        Dynamic   = 1,
        Kinematic = 2
    };

    struct RigidBodyComponent
    {
        BodyType type{ BodyType::Dynamic };
        f32 mass{ 1.0f };
        f32 invMass{ 1.0f };
        bool useGravity{ true };
        bool freezeRotation{ false };

        f32 restitution{ 0.35f };
        f32 friction{ 0.55f };
        f32 linearDamping{ 0.04f };
        f32 angularDamping{ 0.08f };

        Vec3 velocity{ 0.0f };
        Vec3 angularVelocity{ 0.0f };
        Vec3 forceAccum{ 0.0f };
        Vec3 torqueAccum{ 0.0f };

        Vec3 localInertia{ 1.0f, 1.0f, 1.0f };
        Vec3 localInvInertia{ 1.0f, 1.0f, 1.0f };

        bool sleeping{ false };
        f32 sleepTimer{ 0.0f };

        void setMass(f32 m) noexcept
        {
            mass = (std::max)(0.01f, m);
            invMass = (type == BodyType::Dynamic) ? (1.0f / mass) : 0.0f;
        }

        void setType(BodyType t) noexcept
        {
            type = t;
            invMass = (type == BodyType::Dynamic) ? (1.0f / (std::max)(0.01f, mass)) : 0.0f;
            if (type != BodyType::Dynamic)
            {
                velocity = Vec3::zero();
                angularVelocity = Vec3::zero();
                localInvInertia = Vec3::zero();
            }
        }

        void wake() noexcept { sleeping = false; sleepTimer = 0.0f; }

        void applyForce(const Vec3& f) noexcept
        {
            if (type != BodyType::Dynamic) return;
            forceAccum += f;
            wake();
        }

        void applyImpulse(const Vec3& j) noexcept
        {
            if (type != BodyType::Dynamic) return;
            velocity += j * invMass;
            wake();
        }

        [[nodiscard]] f32 kineticEnergy() const noexcept
        {
            if (type != BodyType::Dynamic) return 0.0f;
            const f32 lin = 0.5f * mass * velocity.lengthSq();
            const f32 ang = 0.5f * (localInertia.x * angularVelocity.x * angularVelocity.x +
                                    localInertia.y * angularVelocity.y * angularVelocity.y +
                                    localInertia.z * angularVelocity.z * angularVelocity.z);
            return lin + ang;
        }
    };

    enum class ColliderShape : u8
    {
        Box     = 0,
        Sphere  = 1,
        Capsule = 2,
        Plane   = 3
    };

    struct ColliderComponent
    {
        ColliderShape shape{ ColliderShape::Box };
        Vec3 halfExtents{ 0.5f, 0.5f, 0.5f };
        f32 radius{ 0.5f };
        f32 height{ 1.0f };
        Vec3 offset{ 0.0f };
        bool isTrigger{ false };
    };

    enum class BehaviorType : u8
    {
        None          = 0,
        Spin          = 1,
        HoverBob      = 2,
        OrbitOrigin   = 3,
        Pendulum      = 4,
        PulseEmissive = 5
    };

    struct BehaviorComponent
    {
        BehaviorType type{ BehaviorType::None };
        Vec3 axis{ 0.0f, 1.0f, 0.0f };
        f32 speed{ 1.0f };
        f32 amplitude{ 0.5f };
        f32 phase{ 0.0f };
        Vec3 anchorPosition{ 0.0f };
        bool anchorInitialized{ false };
        bool enabled{ true };
    };

    struct AudioSourceComponent
    {
        bool playOnCollision{ true };
        f32 volume{ 0.7f };
        f32 pitch{ 1.0f };
        std::string wavPath;
    };

    struct EmberEmitterComponent
    {
        EmberEmitterSettings settings{};
        f32 emitAccumulator{ 0.0f };
        u32 pendingBurstCount{ 0 };
        std::vector<EmberParticle> particles;

        void burst(u32 count) noexcept { pendingBurstCount += count; }
    };

    struct ConduitComponent
    {
        ConduitGraph graph;
    };

    struct ScriptComponent
    {
        std::string scriptPath;        // Project-relative or absolute path to .achs AcheronScript file
        bool enabled{ true };
        bool started{ false };
        bool compileOk{ false };
        std::string lastError;
        i64 lastWriteStamp{ 0 };       // Filesystem write-time tick for live hot-reload
        std::shared_ptr<AcheronScriptVM> vm;
    };

    struct NavAgentComponent
    {
        bool enabled{ true };
        f32 moveSpeed{ 3.2f };
        f32 turnSpeed{ 5.0f };
        f32 stoppingDist{ 1.1f };
        bool loopWaypoints{ true };
        std::vector<Vec3> waypoints;
        usize currentWaypoint{ 0 };
        std::vector<Vec3> activePath;
        usize pathIndex{ 0 };
        f32 repathTimer{ 0.0f };
        std::string walkClip{ "Golem_Walk" };
        std::string idleClip{ "Golem_Idle" };
    };
}
