#pragma once
// =====================================================================================
// T23.4 — bodies with weight: a character that is struck gives way and comes back to its animation, one that falls lies as the
// ground lets it, and stands up again. Docs/Gameplay/Phase23.md (section T23.4).
//   * The body: the capsules of the rig (T23.3), joined where the bones are. How far a joint bends comes from the skeleton's own clips.
//   * The solver: position-based rigid bodies in small steps (Mueller, Macklin, Chentanez, Jeschke, Kim: "Detailed Rigid Body
//     Simulation with Extended Position Based Dynamics", 2020), one character at a time, characters side by side.
//   * It runs after the pose is made and before dynamic bones and attachments, and costs nothing while nobody is struck or down.
// =====================================================================================

#include <Acheron/Anim/ClipEdit.h>
#include <Acheron/Content/Rig.h>
#include <Acheron/World/Components.h>
#include <Acheron/World/Fur.h>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace acheron { class JobSystem; }

namespace acheron::physics { struct HeldShape; }

namespace acheron::anim
{
    struct Pose;
    inline constexpr usize kMostRagdollBodies = 32;

    struct RagdollBody
    {
        i32 bone{ -1 }, parent{ -1 };            // the parent is a body before this one
        // In the space of the bone, m
        Vec3 center{};
        Quat frame{ Quat::identity() };          // turns the body's own axes (y runs along the capsule) into those of the bone
        f32 halfLength{ 0.0f }, radius{ 0.05f }, mass{ 1.0f };
        Vec3 inertia{ 1, 1, 1 };                 // about its own axes
        // The joint is where the bone begins. The turn of the bone in the parent's bone, seen from `middle`, is a vector in `axes`
        // (its direction is the axis, its length the angle); each part of it stays within `range`.
        Vec3 anchor{};                           // in the space of the parent's bone
        Quat middle{ Quat::identity() }, axes{ Quat::identity() };
        Vec3 range{ 0.4f, 0.4f, 0.4f };
    };

    struct RagdollModel
    {
        std::vector<RagdollBody> bodies;         // parents first; empty = this mesh has no body
        std::vector<i32> bodyOf;                 // by bone: the body that moves it, -1 = it stays with the animation
        std::vector<std::pair<u8, u8>> apart;    // those that must not go through each other
        Limbs limbs;
        f32 mass{ 0.0f };
        u64 rig{ 0 };                            // the revision it was made from
    };
    // `clips`: those that move this skeleton. `mass` 0 = as heavy as water of that size.
    [[nodiscard]] RagdollModel makeRagdoll(const content::SkeletonAsset& skel, std::span<const world::BodyCapsule> bodies,
                                           std::span<const content::AnimClipAsset* const> clips, const content::RigAsset* rig, f32 mass = 0.0f);

    struct BonePlace { Vec3 at{}; Quat turn{ Quat::identity() }; };

    struct RagdollObstacle
    {
        enum class Kind : u8 { Box, Ball, Capsule, Shape } kind{ Kind::Box };
        Vec3 center{}, axes[3]{ { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } }, half{};
        f32 radius{ 0.0f }, halfHeight{ 0.0f };  // a capsule stands along axes[1]
        Vec3 velocity{};
        bool soft{ false };                      // somebody's legs: they push, but not with the weight of a wall
        bool moves{ false };                     // physics moves it: it gets the push back
        Vec3 push{}, pushAt{};                   // N s, and the middle of where, weighted
        f32 pushed{ 0.0f };
        std::shared_ptr<const physics::HeldShape> shape;  // T25.1: a hull or a mesh, as seen from `center`; `radius` is how far it goes
    };
    struct RagdollGround { f32 height{ -1e9f }; Vec3 normal{ 0, 1, 0 }; };  // below the middle of a body

    class RagdollSim
    {
    public:
        struct Settings
        {
            Vec3 gravity{ 0, -9.81f, 0 };
            f32 tension{ 0.0f };                 // Hz: how fast muscles pull each joint to its target
            f32 damping{ 1.5f };                 // 1/s, in the joints, besides that of the tension
            f32 drag{ 0.0f };                    // 1/s, against the space it runs in
            f32 friction{ 0.8f };
            bool contacts{ true };
        };
        // Bodies by bone places in whatever space the simulation runs in; `scale` = its metres per metre of the skeleton.
        void begin(const RagdollModel& model, f32 scale, std::span<const BonePlace> bones, std::span<const Vec3> velocity = {}, std::span<const Vec3> spin = {});
        void holdStill(u32 body, bool on);       // it goes exactly where goal() says
        void goal(u32 body, const BonePlace& bone);
        // The animation went on: the bones go with it, and what blows did to them stays (times `keep`). `turned`: how the character turned.
        void follow(std::span<const BonePlace> bones, const Quat& turned, f32 keep);
        [[nodiscard]] f32 away() const;          // the widest angle between a joint and its target, rad
        void target(u32 body, const Quat& inParent);  // what the tension pulls to: the bone in the parent's bone
        void push(u32 body, const Vec3& impulse, const Vec3& at);  // N s
        void step(f32 dt, const Settings& settings, std::span<RagdollObstacle> obstacles, std::span<const RagdollGround> ground);
        void move(const Vec3& by);               // the origin was moved

        [[nodiscard]] BonePlace bone(u32 body) const;
        [[nodiscard]] Vec3 middle(u32 body) const { return m_parts[body].x; }
        [[nodiscard]] Vec3 velocity(u32 body) const { return m_parts[body].v; }
        [[nodiscard]] f32 reach(u32 body) const;  // from its middle
        [[nodiscard]] f32 lowest() const;
        [[nodiscard]] f32 fastest() const;       // of any point, m/s
        [[nodiscard]] f32 widestJoint(u32* which = nullptr) const;  // how far joints are open, m
        [[nodiscard]] f32 overbent(u32* which = nullptr) const;     // how far one is beyond its range, rad
        [[nodiscard]] f32 deepest(std::span<const RagdollObstacle> obstacles, std::span<const RagdollGround> ground) const;
        [[nodiscard]] usize count() const noexcept { return m_parts.size(); }
        [[nodiscard]] const RagdollModel* model() const noexcept { return m_model; }

    private:
        struct Part
        {
            Vec3 x{}, v{}, w{}, x0{};
            Quat q{ Quat::identity() }, q0{ Quat::identity() };
            f32 invMass{ 0.0f }, mass{ 1.0f }, half{ 0.0f }, radius{ 0.0f };
            Vec3 invInertia{}, inertia{};
            Vec3 toParentJoint{}, inParent{};    // the joint, from the middle of this one and of the parent, own axes
            Vec3 range{};                        // the model's, or as far as the animation goes
            Quat target{ Quat::identity() };
            Vec3 goalX{}, fromX{};
            Quat goalQ{ Quat::identity() }, fromQ{ Quat::identity() };
            f32 load{ 1.0f };                    // what hangs on the joint is that much harder to turn than the two parts it joins
            bool held{ false };
        };
        struct Contact { u32 part; Vec3 r, normal, surface; f32 impulse; f32 before; i32 obstacle; };
        void applyAt(Part& p, const Vec3& r, const Vec3& push, f32 sign);
        [[nodiscard]] static Vec3 turnBy(const Part& p, const Vec3& v);  // inverse inertia times v
        [[nodiscard]] static f32 lightness(const Part& p, const Vec3& r, const Vec3& n);
        static void spinBy(Part& p, const Vec3& d);
        static bool turnApart(Part* parent, Part& child, const Vec3& turn);
        [[nodiscard]] Quat relative(usize i) const;
        void join(usize i, std::span<const BonePlace> bones);
        template <typename F> static void touch(const Part& p, const RagdollObstacle& o, F&& fn);  // fn(point on the capsule's axis, normal, depth)

        const RagdollModel* m_model{ nullptr };
        std::vector<Part> m_parts;
        std::vector<Contact> m_contacts;
        std::vector<std::pair<u32, u32>> m_near;  // part, obstacle
        std::vector<std::pair<u8, u8>> m_pairs;   // of parts that could meet in this step
    };

    // ---- characters ---------------------------------------------------------------------------------------------------
    // `at`: where the blow lands, world. N s: 10 a slap, 40 a hard blow, 150 throws somebody back. False = there is no Ragdoll component,
    // no body, or it is switched off. Who is already down is pushed, too.
    bool pushBody(world::Scene& scene, ecs::EntityId character, const Vec3& impulse, const DVec3& at);
    bool fallDown(world::Scene& scene, ecs::EntityId character, const Vec3& impulse = {});  // impulse: into the chest
    bool standUp(world::Scene& scene, ecs::EntityId character);
    [[nodiscard]] bool isDown(const world::Scene& scene, ecs::EntityId character);  // until it stands again

    struct RagdollEvent { ecs::EntityId character{ ecs::kNullEntity }; bool stands{ false }; };  // else: it came to rest
    [[nodiscard]] const std::vector<RagdollEvent>& ragdollEvents() noexcept;  // of the last update
    [[nodiscard]] const RagdollSim& ragdollSim(const RagdollRuntime& runtime) noexcept;

    // Once a frame by updateSceneAnimations, when the poses of the frame are done.
    void updateSceneRagdolls(world::Scene& scene, const content::AssetDatabase& assets, f32 dt, bool inPlayMode, JobSystem* jobs);
    // Writes a pose to all meshes of the character with this skeleton (AnimSystem.cpp).
    void writePose(world::Scene& scene, const content::AssetDatabase& assets, std::span<const ecs::EntityId> meshes, const content::SkeletonAsset& skel, const Pose& pose);
    [[nodiscard]] const Pose* evaluatedPose(const world::SkinnedMeshComponent& mesh);  // of this frame, before hooks after it

    // The Rig tab tries a body without a component and outside of the game; the character comes back when it is over.
    enum class RagdollTrial : u8 { None, Push, Fall, StandUp };
    void tryRagdoll(ecs::EntityId character, RagdollTrial what);
    [[nodiscard]] const RagdollModel* ragdollModel(const world::Scene& scene, const content::AssetDatabase& assets, ecs::EntityId character, ecs::EntityId* mesh = nullptr);

    [[nodiscard]] bool ragdollBusy(const world::RagdollComponent& body) noexcept;  // it was struck, falls, lies or stands up
    void setRagdollsEnabled(bool enabled) noexcept;  // --no-ragdoll
    [[nodiscard]] bool ragdollsEnabled() noexcept;
    struct RagdollStats { u32 struck{ 0 }, falling{ 0 }, resting{ 0 }, rising{ 0 }; f32 lastCpuMs{ 0.0f }; u64 blows{ 0 }, falls{ 0 }, stood{ 0 }, frames{ 0 }; f64 cpuMs{ 0.0 }; };  // blows and after: since the start; frames, cpuMs: those with one that moves
    [[nodiscard]] const RagdollStats& lastRagdollStats() noexcept;

    [[nodiscard]] std::string checkRagdolls(content::AssetDatabase& assets, JobSystem& jobs);  // self-test; empty = passed
}
