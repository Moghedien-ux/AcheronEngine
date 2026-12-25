#pragma once
// The colliders and bodies of a scene as the physics keeps them between two steps (T25.1). SimPhysics owns one and hangs it onto the scene,
// where rays and sweeps find it. Docs/Gameplay/Phase25.md.
#include "Collide.h"
#include <Acheron/Core/JobSystem.h>
#include <Acheron/Physics/PhysicsRules.h>
#include <Acheron/Physics/SimPhysics.h>
#include <Acheron/World/Water.h>
#include <atomic>
#include <unordered_map>
#include <unordered_set>

namespace acheron::physics
{
    struct Sym3  // symmetric matrix
    {
        f32 xx{ 0 }, yy{ 0 }, zz{ 0 }, xy{ 0 }, xz{ 0 }, yz{ 0 };
        [[nodiscard]] Vec3 operator*(const Vec3& v) const noexcept { return { xx * v.x + xy * v.y + xz * v.z, xy * v.x + yy * v.y + yz * v.z, xz * v.x + yz * v.y + zz * v.z }; }
        Sym3& operator+=(const Sym3& o) noexcept { xx += o.xx; yy += o.yy; zz += o.zz; xy += o.xy; xz += o.xz; yz += o.yz; return *this; }
        [[nodiscard]] Sym3 inverse() const noexcept;
        [[nodiscard]] Sym3 turned(const Vec3 (&axes)[3]) const noexcept;    // from the space of these axes into the world
        [[nodiscard]] Sym3 unturned(const Vec3 (&axes)[3]) const noexcept;  // and back
    };

    inline constexpr u32 kNone = ~0u;

    // Where an entity is in the world now. TransformComponent::world is from the end of the last frame.
    void worldPlace(const world::Scene& scene, ecs::EntityId e, DVec3& position, Quat& rotation, Vec3& scale);
    [[nodiscard]] DVec3 snapAnchor(const DVec3& p);

    // What hull and mesh of a shape live in.
    struct ShapeHold { std::shared_ptr<const ConvexHull> hull; std::shared_ptr<const CollisionMesh> mesh; };
    // `moves`: a mesh becomes its hull. A hull or mesh that is not there (yet) is a box.
    void makeShape(const world::Scene& scene, ecs::EntityId e, const world::ColliderComponent& c, const DVec3& position, const Quat& rotation, const Vec3& scale,
                   const DVec3& anchor, bool moves, Shape& out, ShapeHold& hold);

    struct Slot  // a collider
    {
        enum class In : u8 { None, Still, Moving };
        ecs::EntityId entity{ ecs::kNullEntity };  // null: free
        u32 seen{ 0 }, stamp{ 0 };
        In in{ In::None };
        bool trigger{ false }, controller{ false }, moved{ false };
        u32 layer{ 0 };
        u32 body{ kNone }, next{ kNone };          // the next one of the body
        f32 friction{ 0.5f }, restitution{ 0.2f }, density{ 650.0f };
        DVec3 position{};
        Quat rotation{};
        Vec3 scale{ 1, 1, 1 };
        Vec3 velocity{}, turning{};                // of one that is moved by somebody else, around `position`
        world::ColliderComponent made{};           // what the shape was made from
        u64 meshRevision{ 0 };
        bool hullOnly{ false };
        ecs::EntityId whole{ ecs::kNullEntity };   // T25.9: what it is a piece of
        bool fresh{ false };                       // and it came off a moment ago
        Shape shape;
        ShapeHold hold;
        AABB bounds{};                             // shape.bounds and a little more, as in the tree
    };

    struct Body  // an entity with a RigidBodyComponent
    {
        ecs::EntityId entity{ ecs::kNullEntity };
        world::RigidBodyComponent* rb{ nullptr };  // of this frame
        world::TransformComponent* tr{ nullptr };
        u32 seen{ 0 }, first{ kNone }, slots{ 0 };
        u32 mover{ 0 };                            // of this step
        bool dynamic{ false }, child{ false }, remass{ true }, held{ false };  // held: by a joint
        DVec3 parentPosition{};
        Quat parentRotation{};
        Vec3 parentScale{ 1, 1, 1 };
        DVec3 position{};       // of the entity
        Quat rotation{};
        Vec3 middle{};          // of mass, from there, not turned
        f32 mass{ 1.0f }, invMass{ 0.0f }, thin{ 0.1f };
        Sym3 invInertia{};      // in the space of the body
        f32 madeMass{ -1.0f };
        bool madeFrozen{ false };
        Vec3 madeOffset{};
    };

    struct TouchPoint
    {
        Vec3 ra{}, rb{};        // from the middles of mass
        f32 gap{ 0 };
        f32 mass{ 0 }, massT{ 0 }, massU{ 0 };
        f32 push{ 0 }, rubT{ 0 }, rubU{ 0 };  // impulses: along the normal, across it
        f32 most{ 0 };          // the largest push of this step
        f32 speed{ 0 };         // before anything was solved; below 0: they come closer
    };

    struct Touch  // one manifold
    {
        u64 key{ 0 };           // slots, the lower first; terrain is kNone
        u32 a{ 0 }, b{ 0 };     // solver bodies; 0 stands still
        Vec3 normal{}, t{}, u{};
        f32 friction{ 0.5f }, restitution{ 0.2f };
        u32 count{ 0 };
        f32 roll{ 0 }, rollMass{ 0 };  // round things: m that the push stands off the middle, as on soft ground
        Vec3 rolled{};
        bool stiff{ false };    // against something that does not move
        TouchPoint points[4];
    };

    struct JointState
    {
        u32 seen{ 0 };
        world::JointComponent* joint{ nullptr };
        ecs::EntityId entity{ ecs::kNullEntity };
        u32 a{ kNone }, b{ kNone };       // bodies
        Vec3 pointA{}, pointB{};          // in the space of the body, not scaled; b none: relative to the anchor
        DVec3 worldB{};
        Quat turnA{}, turnB{};            // the frame of the joint: x is the axis
        f32 last{ 0 };                    // angle of the last step
        Vec3 push{}, turn{};              // impulses
        f32 low{ 0 }, high{ 0 }, motor{ 0 }, spring{ 0 };
        Vec3 brake{};
        world::JointComponent before{};   // as it was in the last frame: a change wakes the bodies
    };

    struct Cast { ecs::EntityId ignore{ ecs::kNullEntity }; bool ignoreParts{ false }; u32 layers{ 0xFFFF }; };

    class World
    {
    public:
        // Takes over what changed in the scene since the last call.
        void sync(world::Scene& scene, f32 dt);
        void step(world::Scene& scene, f32 dt, const Vec3& gravity, JobSystem* jobs, std::vector<CollisionEvent>& events, std::vector<ecs::EntityId>& broken, SimPhysicsStats& stats);

        // Every collider that can meet `box` (relative to `anchor`), triggers and own ones too if `all`.
        template <typename Fn>
        void around(const AABB& box, Fn&& fn) const  // fn(slot index)
        {
            for (const Trees& t : m_still) t.tree.query(box, [&](u32 i) { if (alive(t, i)) fn(t.slots[i]); });
            m_moving.tree.query(box, [&](u32 i) { if (alive(m_moving, i)) fn(m_moving.slots[i]); });
        }
        template <typename Fn>
        void along(const Vec3& from, const Vec3& way, f32& reach, f32 fat, Fn&& fn) const  // fn(slot index, reach)
        {
            for (const Trees& t : m_still) t.tree.ray(from, way, reach, fat, [&](u32 i, f32& r) { if (alive(t, i)) fn(t.slots[i], r); });
            m_moving.tree.ray(from, way, reach, fat, [&](u32 i, f32& r) { if (alive(m_moving, i)) fn(m_moving.slots[i], r); });
        }
        void wake(u32 body);
        [[nodiscard]] const Body* body(ecs::EntityId e) const noexcept { const u32 b = bodyOf(e); return b != kNone && bodies[b].entity == e ? &bodies[b] : nullptr; }
        [[nodiscard]] u32 joints() const noexcept { return static_cast<u32>(m_jointOrder.size()); }

        std::vector<Slot> slots;
        std::vector<Body> bodies;
        DVec3 anchor{};
        const world::Scene* scene{ nullptr };
        bool live{ false };        // false: nothing it knows is to be trusted
        u32 colliders{ 0 };
        std::vector<u32> triggers;
        world::WaterField water;   // T25.2
        struct PartCounts { u32 wheels{ 0 }, wings{ 0 }, floating{ 0 }, cells{ 0 }; };
        [[nodiscard]] PartCounts parts() const noexcept { return { static_cast<u32>(m_wheels.size()), static_cast<u32>(m_wings.size()), static_cast<u32>(m_floating.size()), static_cast<u32>(m_cells.size()) }; }

    private:
        struct Trees { BoxTree tree; std::vector<AABB> boxes; std::vector<u32> slots, stamps; };
        [[nodiscard]] bool alive(const Trees& t, u32 i) const noexcept { return slots[t.slots[i]].stamp == t.stamps[i]; }

        struct Mover  // a body as the solver sees it
        {
            Vec3 v{}, w{}, d{}, t{};  // speeds; moved and turned since the start of the step
            Vec3 x{};                 // middle of mass at the start, relative to the anchor
            Quat q{};
            f32 invMass{ 0 };
            Sym3 inv{};
            u32 body{ kNone };
        };

        void place(Slot& s);                       // shape and bounds from position, rotation, scale
        void settle(Body& b);                      // mass, middle, inertia from its colliders
        void stillInsert(std::vector<u32>& fresh);
        void drop(u32 slot);
        void disturb(const AABB& box);
        [[nodiscard]] u32 bodyOf(ecs::EntityId e) const noexcept { return e.index < m_bodyOf.size() ? m_bodyOf[e.index] : kNone; }
        void syncJoints(world::Scene& scene);
        void rebuildMoving();
        void findTouches(world::Scene& scene, f32 dt, JobSystem* jobs, SimPhysicsStats& stats);
        void touchPair(u64 key, f32 dt, std::vector<Touch>& out) const;
        void touchTerrain(const world::Scene& scene, u32 slot, f32 dt, std::vector<Touch>& out) const;
        void prepare(Touch& t) const;
        void solve(f32 dt, const Vec3& gravity, JobSystem* jobs);
        void solveJoints(f32 h, bool first);  // speeds
        void placeJoints();                   // and places
        void warmJoints();
        struct End { u32 mover{ 0 }; Vec3 point{}, lever{}; Quat turn{}; };  // of a joint, now
        [[nodiscard]] End endOf(u32 body, const Vec3& point) const;
        void stopFast(const world::Scene& scene);

        // ---- T25.2: parts of vehicles, and water (Vehicles.cpp). Made anew for every step ----
        struct Wheel
        {
            world::WheelComponent* c{ nullptr };
            world::TransformComponent* tr{ nullptr };
            ecs::EntityId entity{};
            u32 body{ 0 }, mover{ 0 }, other{ 0 }, slot{ kNone }, pair{ kNone };  // other: the mover it stands on
            Quat parentTurn{};
            Vec3 parentScale{ 1, 1, 1 };
            Vec3 hub{}, up{}, fwd{}, axle{};   // hub: from the middle of mass
            f32 x{ 0 }, z{ 0 };                // of the hub, in the body
            bool touches{ false }, control{ false }, locked{ false };
            Vec3 at{}, otherAt{}, normal{}, belt{};  // where it touches; belt: speed of a ground that is moved
            f32 lift{ 0 }, now{ 0 }, before{ 0 }, weight{ 0 }, stiff{ 0 }, damp{ 0 }, inertia{ 1 }, grip{ 1 };
            f32 torque{ 0 }, brake{ 0 }, lock{ 0 }, hold{ 0 }, limit{ 1e30f };       // Nm; hold: of the engine; limit: rad/s
            f32 side{ 0 }, carried{ 0 }, slid{ 0 };
        };
        struct Drive { world::VehicleComponent* v{ nullptr }; u32 mover{ 0 }; u32 first{ 0 }, last{ 0 }; Vec3 up{ 0, 1, 0 }; f32 curve{ 0 }; bool steady{ false }; };  // wheels first .. last; curve: 1/m it is steered for
        struct Wing { world::WingComponent* c{ nullptr }; u32 mover{ 0 }; Vec3 at{}, up{}, fwd{}, sum{}; f32 stiff{ 0 }, more{ 0 }, area{ 0 }, density{ 1 }, slope{ 0 }, induced{ 0 }; };
        struct Pusher { u32 mover{ 0 }; Vec3 at{}, dir{}; f32 force{ 0 }, top{ 0 }; };
        struct CellShape { Vec3 axes[3]; Vec3 faces{}; f32 tall{ 0 }; };
        struct Cell { Vec3 at{}, flow{}; f32 volume{ 0 }, level{ 0 }, rise{ 0 }, wet{ 0 }, stiff{ 0 }; u32 shape{ 0 }; };
        struct Floating { u32 mover{ 0 }, first{ 0 }, last{ 0 }; f32 mass{ 1 }, g{ 9.81f }, drag{ 1 }, under{ 0 }; };
        std::vector<Wheel> m_wheels;
        std::vector<Drive> m_drives;
        std::vector<Wing> m_wings;
        std::vector<Pusher> m_pushers;
        std::vector<Cell> m_cells;
        std::vector<CellShape> m_cellShapes;
        std::vector<Floating> m_floating;
        struct Afloat { u32 mover{ 0 }, first{ 0 }, nx{ 2 }, nz{ 2 }; AABB box{}; };  // its points in m_waterAt
        std::vector<Afloat> m_floats;
        std::vector<DVec3> m_waterAt;
        std::vector<world::WaterPoint> m_waterIs;
        bool m_backwards{ false };
        std::vector<u32> m_restless;               // movers that must not fall asleep

        void stirParts(world::Scene& scene, f32 dt);
        void prepareParts(world::Scene& scene, f32 dt, const Vec3& gravity, JobSystem* jobs);
        void prepareWater(f32 g, JobSystem* jobs);
        void engine(world::VehicleComponent& v, usize first, usize last, f32 dt);
        void solveParts(f32 h, f32 past);
        void showParts(f32 dt);
        [[nodiscard]] bool wheelGround(const world::Scene& scene, Wheel& w, const Body& own, u32 layers) const;
        [[nodiscard]] u32 ownerOf(const world::Scene& scene, ecs::EntityId e) const;  // the moving body an entity belongs to
        [[nodiscard]] const world::VehicleComponent* vehicleAt(u32 body) const;

        std::vector<u32> m_slotOf, m_bodyOf;       // by entity index
        std::vector<u32> m_freeSlots, m_freeBodies;
        std::vector<Trees> m_still;
        Trees m_moving;
        std::vector<u32> m_fresh;                  // slots that have to go into a still tree
        std::vector<AABB> m_disturbed;
        u32 m_sync{ 0 }, m_stamp{ 0 };
        u64 m_rules{ 0 };
        bool m_movingDirty{ false };
        Vec3 m_gravity{};
        bool m_terrain{ false };

        std::vector<Mover> m_movers;
        std::vector<u32> m_moverOf;                // by slot, 0: stands still
        std::vector<Touch> m_touches, m_before;
        std::unordered_map<u64, std::vector<Touch>> m_asleep;  // touches of bodies that sleep, by key
        std::unordered_map<u64, JointState> m_joints;
        std::vector<JointState*> m_jointOrder;
        std::unordered_set<u64> m_apart;           // pairs of bodies that a joint holds and that do not touch
        std::vector<std::vector<u32>> m_colours;
        struct Part { std::vector<u64> pairs; std::vector<Touch> touches; u32 looked{ 0 }; };
        std::vector<Part> m_parts;
        std::vector<u32> m_asking, m_woken, m_back;
        std::vector<u8> m_asked;
        std::vector<u64> m_pairs;
        f32 m_lastH{ 1.0f / 240.0f };
        std::vector<u32> m_island;
    };

    // A row of the solver that gives way like a damped spring (soft constraints: Catto, GDC 2011; "Solver2D", box2d.org 2024).
    struct Soft
    {
        f32 bias{ 0 }, mass{ 1 }, impulse{ 0 };
        static Soft of(f32 hertz, f32 damping, f32 h) noexcept
        {
            if (hertz <= 0.0f) return {};
            const f32 omega = kTwoPi * hertz, a1 = 2.0f * damping + h * omega, a2 = h * omega * a1, a3 = 1.0f / (1.0f + a2);
            return { omega / a1, a2 * a3, a3 };
        }
    };
}
