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
#include <unordered_map>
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
        bool enableClothSpring{ true };
        bool useMotionMatching{ false };
        Vec3 lookAtTarget{ 0.0f };
        f32  lookAtWeight{ 0.0f };
        AnimStateMachine stateMachine{};

        // Secondary spring-bone cloth/cape physics & upper-body aim offset state
        Vec3 prevWorldPos{ 0.0f };
        bool prevWorldValid{ false };
        Vec3 smoothedVel{ 0.0f };
        f32  capeSwingAngle{ 0.0f };
        f32  capeSwingVel{ 0.0f };
        f32  aimPitchOffset{ 0.0f };
        std::vector<f32> morphWeights;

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
        Spot        = 2,
        AreaRect    = 3,
        AreaDisk    = 4
    };

    struct LightComponent
    {
        LightType type{ LightType::Point };
        Vec3 color{ 1.0f, 0.96f, 0.90f };
        f32 intensity{ 6.0f };
        f32 range{ 16.0f };
        f32 innerConeDeg{ 22.0f };
        f32 outerConeDeg{ 38.0f };
        f32 areaWidth{ 1.5f };
        f32 areaHeight{ 1.5f };
        bool areaTwoSided{ false };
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
        Box          = 0,
        Sphere       = 1,
        Capsule      = 2,
        Plane        = 3,
        TriangleMesh = 4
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

    enum class AiState : u8
    {
        Patrol = 0,
        Investigate,
        Chase,
        Attack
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
        std::string attackClip{ "Golem_Slam" };

        // Acheron 7.0 AI Perception & Combat State Machine
        bool hostileToAvatar{ false };
        AiState aiState{ AiState::Patrol };
        f32 sightRange{ 14.0f };
        f32 sightHalfAngleDeg{ 65.0f };
        f32 attackRange{ 2.4f };
        f32 attackDamage{ 16.0f };
        f32 attackCooldown{ 0.0f };
        f32 alertTimer{ 0.0f };
        Vec3 lastSeenTargetPos{ 0.0f };
    };

    // =========================================================================
    // Acheron 7.0: Projected PBR Decals & AAA Action-Adventure Gameplay Components
    // =========================================================================
    enum class DecalKind : u8
    {
        AncientRunes = 0,
        FrostPatch,
        ScorchMark,
        MossOvergrowth,
        CrackedStone,
        OchreGlyph,
        BloodScratch,
        BulletCrater
    };

    struct DecalComponent
    {
        DecalKind kind{ DecalKind::AncientRunes };
        Vec4 color{ 1.0f, 1.0f, 1.0f, 0.92f };
        Vec3 emissiveColor{ 0.16f, 0.86f, 1.0f };
        f32  emissiveStrength{ 1.6f };
        bool enabled{ true };
    };

    enum class TriggerActionKind : u8
    {
        PostBanner = 0,
        PlayCutscene,
        OpenDoor,
        LightBraziers,
        DamageHazard,
        Checkpoint
    };

    struct TriggerVolumeComponent
    {
        Vec3 halfExtents{ 2.5f, 2.0f, 2.5f };
        TriggerActionKind action{ TriggerActionKind::PostBanner };
        std::string targetName;
        std::string bannerMessage{ "Discovered Ancient Chamber" };
        f32 damagePerSecond{ 12.0f };
        bool oneShot{ true };
        bool enabled{ true };
        bool triggered{ false };
        bool playerInside{ false };
    };

    enum class InteractActionKind : u8
    {
        Examine = 0,
        ToggleDoor,
        LightBrazier,
        CollectItem,
        TriggerCutscene,
        SaveCheckpoint
    };

    struct InteractableComponent
    {
        std::string promptText{ "[E] Interact" };
        f32 interactRadius{ 3.4f };
        InteractActionKind action{ InteractActionKind::Examine };
        std::string targetEntityName;
        std::string rewardItem{ "Relic" };
        i32 rewardCount{ 1 };
        std::string examineMessage{ "Ancient inscription glows faintly..." };
        bool repeatable{ false };
        bool used{ false };
    };

    struct CombatStatsComponent
    {
        f32 hp{ 100.0f };
        f32 maxHp{ 100.0f };
        f32 stamina{ 100.0f };
        f32 maxStamina{ 100.0f };
        f32 armor{ 0.0f };
        f32 invulnTimer{ 0.0f };
        f32 hitFlashTimer{ 0.0f };
        bool isHostile{ false };

        [[nodiscard]] bool isAlive() const noexcept { return hp > 0.0f; }

        f32 applyDamage(f32 rawAmount) noexcept
        {
            if (rawAmount <= 0.0f || invulnTimer > 0.0f || !isAlive()) return 0.0f;
            const f32 reduced = (std::max)(1.0f, rawAmount * (1.0f - std::clamp(armor, 0.0f, 0.8f)));
            hp = (std::max)(0.0f, hp - reduced);
            invulnTimer   = 0.45f;
            hitFlashTimer = 0.25f;
            return reduced;
        }

        void heal(f32 amount) noexcept
        {
            if (amount <= 0.0f) return;
            hp = (std::min)(maxHp, hp + amount);
        }
    };

    struct InventoryComponent
    {
        std::unordered_map<std::string, i32> items;

        void addItem(const std::string& name, i32 count = 1)
        {
            if (count <= 0) return;
            items[name] += count;
        }

        bool consumeItem(const std::string& name, i32 count = 1)
        {
            const auto it = items.find(name);
            if (it == items.end() || it->second < count) return false;
            it->second -= count;
            return true;
        }

        [[nodiscard]] i32 countOf(const std::string& name) const
        {
            const auto it = items.find(name);
            return (it != items.end()) ? it->second : 0;
        }

        bool craftArrows()
        {
            if (!consumeItem("Wood", 1)) return false;
            addItem("Arrows", 4);
            return true;
        }
    };

    // =========================================================================
    // Acheron 8.0: Multi-Genre AAA Components (Destructibles, Grapple/Vault,
    // Skill-Check Objectives, Weapons/Grid-Build, Networking & World Streaming)
    // =========================================================================
    struct DestructibleComponent
    {
        f32 hp{ 80.0f };
        f32 maxHp{ 80.0f };
        bool shattered{ false };
        std::string harvestResource{ "Wood" };
        i32 harvestYield{ 4 };
        u32 debrisCount{ 6 };
        Vec3 debrisColor{ 0.52f, 0.38f, 0.24f };

        bool applyDamage(f32 dmg) noexcept
        {
            if (shattered || dmg <= 0.0f) return false;
            hp = (std::max)(0.0f, hp - dmg);
            if (hp <= 0.0f)
            {
                shattered = true;
                return true;
            }
            return false;
        }
    };

    struct GrappleAnchorComponent
    {
        f32 maxRange{ 18.0f };
        bool isZipline{ false };
        Vec3 ziplineEnd{ 0.0f };
        std::string promptText{ "[E] Grapple Swing / Ascend" };
        bool enabled{ true };
    };

    struct VaultableComponent
    {
        bool isBarricade{ false };
        bool dropped{ false };
        f32 vaultHeight{ 1.15f };
        f32 interactRadius{ 2.8f };
        std::string promptText{ "[Space] Vault Obstacle" };
    };

    struct ObjectiveComponent
    {
        std::string title{ "Ritual Generator" };
        f32 progress{ 0.0f };            // 0..1 completion
        f32 repairRate{ 0.14f };         // progress per second while holding E
        bool completed{ false };
        bool playerWorking{ false };

        // Timed Rotating Skill-Check QTE Wheel
        bool skillCheckActive{ false };
        f32  skillCheckAngle{ 0.0f };    // 0..1 revolution
        f32  skillCheckZoneStart{ 0.56f };
        f32  skillCheckZoneEnd{ 0.74f };
        f32  skillCheckGreatEnd{ 0.62f };
        f32  skillCheckCooldown{ 2.4f };

        f32 interactRadius{ 3.5f };
        std::string lightEntityName;
    };

    enum class WeaponKind : u8
    {
        Pickaxe = 0,
        AssaultRifle,
        Shotgun,
        RecurveBow
    };

    struct WeaponLoadoutComponent
    {
        WeaponKind activeWeapon{ WeaponKind::RecurveBow };
        f32 fireCooldown{ 0.0f };
        f32 muzzleFlashTimer{ 0.0f };
        i32 rifleAmmo{ 90 };
        i32 shotgunAmmo{ 18 };

        // Tactical Grid Building Mode (Wall / Floor / Ramp / Roof)
        bool buildMode{ false };
        u8   buildPieceKind{ 0 }; // 0=Wall, 1=Floor, 2=Ramp, 3=Roof
        f32  buildYawDeg{ 0.0f };

        // Horror Volumetric Flashlight Toggle
        bool flashlightOn{ false };
    };

    struct NetworkIdentityComponent
    {
        u32  netId{ 0 };
        bool isLocalOwned{ true };
        bool replicateTransform{ true };
        bool replicateVitals{ true };
        Vec3 targetNetPos{ 0.0f };
        Quat targetNetRot{ Quat::identity() };
        bool hasNetTarget{ false };
    };

    struct WorldStreamCellComponent
    {
        i32  cellX{ 0 };
        i32  cellZ{ 0 };
        f32  lod0Dist{ 220.0f };
        f32  lod1Dist{ 520.0f };
        f32  cullDist{ 1100.0f };
        bool streamedIn{ true };
        u8   activeLod{ 0 };
    };

    // =========================================================================
    // Acheron 9.0: GPU Strand Hair, Ice-Axe Crag Climbing & Physics Rope Tethers
    // =========================================================================
    struct HairStrandComponent
    {
        bool enabled{ true };
        u32  strandCount{ 384 };
        u32  segmentsPerStrand{ 8 };
        f32  strandLength{ 0.44f };
        f32  baseWidth{ 0.011f };
        f32  damping{ 0.94f };
        f32  windScale{ 1.0f };
        Vec3 rootColor{ 0.14f, 0.07f, 0.04f };
        Vec3 tipColor{ 0.34f, 0.17f, 0.09f };
        std::string attachBoneName{ "Head" };
    };

    struct ClimbableSurfaceComponent
    {
        bool enabled{ true };
        Vec3 halfExtents{ 1.6f, 3.2f, 0.45f };
        Vec3 wallNormal{ 0.0f, 0.0f, -1.0f }; // Outward climb face normal (local or world)
        f32  climbSpeed{ 2.6f };
        bool requiresIceAxe{ false };
        std::string promptText{ "[E] Latch & Climb Crag Wall" };
    };

    struct RopeTetherComponent
    {
        bool enabled{ true };
        bool tethered{ false };
        std::string targetEntityName;  // Winch / counterweight / door pulled when tethered
        Vec3 anchorWorldPos{ 0.0f };   // Second endpoint when shot by a Rope Arrow
        f32  restLength{ 3.0f };
        f32  stiffness{ 38.0f };
        f32  pullProgress{ 0.0f };
        std::string promptText{ "Shoot with Bow [Q+LMB] to Tether Rope!" };
    };

    // =========================================================================
    // Acheron 11.0: Open-World AAA Simulation & Architecture Components
    // (2D Advected WindZones, Archimedes Ocean Buoyancy, Detachable Multi-Part
    //  Damage/Weak-Points & Live Morph Target Blendshape Driver)
    // =========================================================================
    struct WindZoneComponent
    {
        bool enabled{ true };
        bool isRadial{ false };
        f32  radius{ 14.0f };
        f32  strength{ 2.5f };
        Vec3 direction{ 1.0f, 0.0f, 0.35f };
        f32  turbulence{ 0.65f };
    };

    struct BuoyancyComponent
    {
        bool enabled{ true };
        f32  buoyancyForce{ 22.0f };
        f32  waterLinearDrag{ 2.4f };
        f32  waterAngularDrag{ 3.0f };
        f32  submergeOffset{ 0.0f };
        f32  waveTiltStrength{ 0.45f };
    };

    struct EntityPartSpec
    {
        std::string name{ "ArmorPlate" };
        std::string attachBoneName;
        Vec3 localOffset{ 0.0f };
        Vec3 halfExtents{ 0.35f, 0.35f, 0.35f };
        f32  hp{ 60.0f };
        f32  maxHp{ 60.0f };
        f32  damageMultiplier{ 1.0f };
        f32  armorMitigation{ 0.0f };
        bool isWeakPoint{ false };
        bool detachable{ true };
        bool detached{ false };
        std::string childEntityName;
        std::string detachLootTag;
    };

    struct EntityPartComponent
    {
        std::vector<EntityPartSpec> parts;

        [[nodiscard]] u32 activePartCount() const noexcept
        {
            u32 count = 0;
            for (const auto& p : parts)
            {
                if (!p.detached) ++count;
            }
            return count;
        }
    };

    struct MorphTargetComponent
    {
        bool enabled{ true };
        std::vector<f32> weights;
        bool dirty{ false };
    };

    // =========================================================================
    // Acheron 16.0: Gameplay Class Hierarchy (Acheron native tooling layer)
    // Actor / Component / GameMode — native C++ counterpart to AcheronScript
    // These classes bridge the ECS with reflected C++ gameplay classes,
    // giving developers visual node/script (.achs) vs pure C++ gameplay classes.
    // =========================================================================

    // Base component class — attachable to an entity, supports parent-child
    // attachment hierarchy (e.g. brazier parent + light-emitter child).
    struct ComponentBase
        {
            std::string name{ "Component" };
            bool enabled{ true };
            bool visibleInEditor{ true };
            // Parent component within the same entity (for attachment hierarchy).
            // When parent moves/rotates, child follows automatically.
            u32 parentComponentIndex{ kInvalidIndex };
            std::vector<u32> childComponentIndices;
            // Local offset relative to parent component / entity transform.
            Vec3 localPosition{ 0.0f, 0.0f, 0.0f };
            Quat localRotation{ Quat::identity() };
            Vec3 localScale{ 1.0f, 1.0f, 1.0f };
        };

        // Actor — a reflected gameplay object that owns one or more components.
        struct ActorComponent
        {
            std::string actorName{ "Actor" };
            std::string actorTag{ "Default" };
            bool isPlayerControlled{ false };
            bool spawnAtStart{ true };
            std::vector<u32> ownedComponentIndices;
            EntityId boundEntity{ kNullEntity };
        };

        // GameMode — world rules / match flow controller (singleton per scene).
        struct GameModeComponent
        {
            std::string gameModeName{ "DefaultGameMode" };
            bool matchActive{ false };
            f32 matchTime{ 0.0f };
            f32 timeLimit{ 0.0f };
            i32 targetScore{ 0 };
            i32 currentScore{ 0 };
            std::string defaultPlayerClass{ "Avatar" };
            bool autoSpawnPlayer{ true };
        };  // Acheron 16.0 component attachment system

    // Character — playable pawn base (already exists as Gameplay::Avatar).
    // This is a thin marker component to identify player-controlled avatars.
    struct CharacterComponent
    {
        f32 walkSpeed{ 6.2f };
        f32 sprintSpeed{ 11.0f };
        f32 jumpVelocity{ 7.8f };
        bool canJump{ true };
        bool canSprint{ true };
        bool canInteract{ true };
        bool isPossessed{ false };
    };

    // Input binding descriptor — maps input actions to gameplay callbacks.
    struct InputBindingComponent
    {
        struct Binding
        {
            std::string actionName;   // "Jump", "Fire", "Interact", ...
            std::string inputKey;     // "Space", "LMB", "Gamepad_A", ...
            bool pressed{ false };
            bool justPressed{ false };
            bool justReleased{ false };
        };
        std::vector<Binding> bindings;
    };

    // Acheron 23.0 — Parallax-Corrected Local Reflection Probe (box-projected octahedral cubemap atlas tile).
    struct ReflectionProbeComponent
    {
        Vec3 boxExtents{ 10.0f, 5.0f, 10.0f };  // Half-extents around entity world position for parallax correction
        f32  blendDistance{ 2.0f };             // Smooth falloff distance at box boundary (m)
        f32  intensity{ 1.0f };                 // Specular IBL multiplier
        u32  priority{ 0 };                     // Higher priority overrides overlapping probes
        bool enabled{ true };
    };
}

