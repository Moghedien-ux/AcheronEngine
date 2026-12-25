#pragma once
// =====================================================================================
// SimPhysics — rigid bodies with box, ball, capsule, hull and mesh colliders, layers, materials,
// joints and force zones (T25.1), the character controller, and questions to the scene: rays,
// shapes on a way, what is inside. Docs/Gameplay/Phase25.md.
// =====================================================================================

#include <Acheron/Platform/AppWindow.h>
#include <Acheron/World/Scene.h>
#include <memory>
#include <string>
#include <vector>

namespace acheron { class JobSystem; }

namespace acheron::physics
{
    class World;

    struct CollisionEvent
    {
        ecs::EntityId entityA{ ecs::kNullEntity };
        ecs::EntityId entityB{ ecs::kNullEntity };
        Vec3 point{ 0, 0, 0 };
        Vec3 normal{ 0, 1, 0 };
        f32 impactSpeed{ 0.0f };
    };

    // T21.5: something that moves came into a trigger volume (ColliderComponent::isTrigger) or left it. `other` may be gone by then.
    struct OverlapEvent
    {
        ecs::EntityId trigger{ ecs::kNullEntity }, other{ ecs::kNullEntity };
        bool entered{ true };
    };

    struct RayHit
    {
        bool hit{ false };
        ecs::EntityId entity{ ecs::kNullEntity };
        f32 distance{ 1e30f };
        Vec3 point{ 0, 0, 0 };
        Vec3 normal{ 0, 1, 0 };
    };

    // T25.1: what a question looks at.
    struct QueryFilter
    {
        ecs::EntityId ignore{ ecs::kNullEntity };
        bool ignoreParts{ false };  // and what hangs on it
        u16 layers{ 0xFFFF };       // bit i: colliders of layer i
        bool triggers{ false };     // trigger volumes too
        bool characters{ true };    // overlap only: character controllers without a collider
    };

    // A shape to ask with, upright unless it is turned.
    struct QueryShape
    {
        world::ColliderShape shape{ world::ColliderShape::Sphere };  // ball, box, capsule
        f32 radius{ 0.5f }, height{ 1.8f };
        Vec3 halfExtents{ 0.5f, 0.5f, 0.5f };
        Quat rotation{};
    };

    struct SimPhysicsStats
    {
        u32 rigidBodies{ 0 };
        u32 colliders{ 0 }, joints{ 0 };
        u32 activeBodies{ 0 };
        u32 contacts{ 0 };
        u32 broadphasePairs{ 0 };  // candidate pairs surviving the sweep-and-prune axis test
        u32 characterControllers{ 0 };
        u32 substeps{ 0 };
        u32 wheels{ 0 }, wings{ 0 }, floating{ 0 };  // T25.2
        f32 milliseconds{ 0.0f };  // of the whole step
    };

    class SimPhysics
    {
    public:
        SimPhysics();
        ~SimPhysics();
        SimPhysics(const SimPhysics&) = delete;
        SimPhysics& operator=(const SimPhysics&) = delete;

        void setJobs(JobSystem* jobs) noexcept { m_jobs = jobs; }  // T25.1: the result is the same without
        void reset();
        void step(world::Scene& scene, f32 dt, const platform::InputState* input = nullptr, const Vec3& cameraForward = { 0, 0, 1 });
        // T25.8: only this character, now, by `dt` seconds of its player; between two steps. givesWay: out of others it stands in.
        void moveCharacter(world::Scene& scene, ecs::EntityId e, f32 dt, const platform::InputState* input, const Vec3& forward, bool givesWay);

        [[nodiscard]] static bool raycast(const world::Scene& scene, const Vec3& origin, const Vec3& dir, f32 maxDistance,
                                          RayHit& outHit, ecs::EntityId ignore = ecs::kNullEntity, bool ignoreParts = false);  // not trigger volumes

        // T25.1
        [[nodiscard]] static f32 mass(const world::Scene& scene, ecs::EntityId body);  // kg, worked out if its component says 0
        [[nodiscard]] static bool raycast(const world::Scene& scene, const Vec3& origin, const Vec3& dir, f32 maxDistance, RayHit& outHit, const QueryFilter& filter);
        // The first collider on the way of a shape. Those it starts in do not count. Not the terrain.
        [[nodiscard]] static bool shapecast(const world::Scene& scene, const QueryShape& shape, const DVec3& from, const Vec3& dir, f32 maxDistance, RayHit& outHit, const QueryFilter& filter = {});
        // Every entity that is inside a shape, each once.
        static void overlap(const world::Scene& scene, const QueryShape& shape, const DVec3& at, std::vector<ecs::EntityId>& out, const QueryFilter& filter = {});
        // An impulse (Ns) on a body, at a point of the world or on its middle; it wakes up. False: nothing there that moves.
        static bool push(world::Scene& scene, ecs::EntityId body, const Vec3& impulse, const DVec3* at = nullptr);
        // Pushes bodies and characters away: `impulse` (Ns) in the middle, nothing at `radius`; `upward` 0 .. 1 lifts them. Nothing behind a wall. How many.
        static u32 explode(world::Scene& scene, const DVec3& centre, f32 radius, f32 impulse, f32 upward = 0.3f, ecs::EntityId ignore = ecs::kNullEntity);

        // T21.6: colliders that a capsule touches on its way from a0-b0 to a1-b1, each where it is touched first (`distance`: 0 .. 1 of
        // the way). Not trigger volumes, not characters, not `ignore` and what hangs on it.
        static void sweepCapsule(const world::Scene& scene, const DVec3& a0, const DVec3& b0, const DVec3& a1, const DVec3& b1, f32 radius,
                                 ecs::EntityId ignore, std::vector<RayHit>& out);

        [[nodiscard]] const std::vector<CollisionEvent>& collisions() const noexcept { return m_events; }
        [[nodiscard]] const std::vector<OverlapEvent>& overlaps() const noexcept { return m_overlaps; }  // of the last step
        [[nodiscard]] const std::vector<ecs::EntityId>& brokenJoints() const noexcept { return m_broken; }  // of the last step
        [[nodiscard]] const SimPhysicsStats& stats() const noexcept { return m_stats; }

        Vec3 gravity{ 0.0f, -9.81f, 0.0f };

    private:
        void applyZones(world::Scene& scene, f32 dt);
        void stepCharacters(world::Scene& scene, f32 dt, const platform::InputState* input, const Vec3& cameraForward, ecs::EntityId only = ecs::kNullEntity);
        void separateCharacters(world::Scene& scene);  // T21.6
        void findOverlaps(world::Scene& scene);

        std::shared_ptr<World> m_world;
        JobSystem* m_jobs{ nullptr };
        std::vector<ecs::EntityId> m_broken;
        std::vector<OverlapEvent> m_overlaps;
        std::vector<std::pair<u64, u64>> m_inside;  // trigger, other; sorted
        std::vector<CollisionEvent> m_events;
        SimPhysicsStats m_stats{};
    };

    [[nodiscard]] std::string checkPhysics(JobSystem& jobs);  // T25.1: self-test, empty when everything is right
}
