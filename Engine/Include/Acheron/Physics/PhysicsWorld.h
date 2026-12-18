#pragma once

#include <Acheron/Core/EventBus.h>
#include <Acheron/Core/Types.h>
#include <Acheron/ECS/Components.h>
#include <Acheron/ECS/Registry.h>
#include <Acheron/Math/Math.h>
#include <vector>

namespace acheron
{
    class Scene;
    class AssetManager;

    struct RaycastHit
    {
        bool hit{ false };
        ecs::EntityId entity{ ecs::kNullEntity };
        f32 distance{ 1e9f };
        Vec3 point{ 0.0f };
        Vec3 normal{ 0.0f, 1.0f, 0.0f };
    };

    struct PartRaycastHit
    {
        bool hit{ false };
        ecs::EntityId entity{ ecs::kNullEntity };
        usize partIndex{ 0 };
        std::string partName;
        f32 distance{ 1e9f };
        f32 damageMultiplier{ 1.0f };
        bool isWeakPoint{ false };
        Vec3 point{ 0.0f };
        Vec3 normal{ 0.0f, 1.0f, 0.0f };
    };

    struct PhysicsStats
    {
        u32 activeBodies{ 0 };
        u32 sleepingBodies{ 0 };
        u32 contactCount{ 0 };
        u32 substepsLastFrame{ 0 };
    };

    class PhysicsWorld final : NonCopyable
    {
    public:
        explicit PhysicsWorld(EventBus& eventBus);

        void step(Scene& scene, f32 deltaTime);
        void resetAccumulator() noexcept { m_accumulator = 0.0f; }

        static void recalculateInertia(ecs::RigidBodyComponent& rb, const ecs::ColliderComponent& col, const Vec3& scale);

        [[nodiscard]] static RaycastHit raycast(
            const Scene& scene,
            const AssetManager& assets,
            const Ray& ray,
            ecs::EntityId ignoreEntity = ecs::kNullEntity);

        [[nodiscard]] static PartRaycastHit raycastEntityParts(
            const Scene& scene,
            const Ray& ray,
            f32 maxDistance = 120.0f,
            ecs::EntityId ignoreEntity = ecs::kNullEntity);

        [[nodiscard]] static RaycastHit sphereCast(
            const Scene& scene,
            const AssetManager& assets,
            const Vec3& origin,
            const Vec3& direction,
            f32 radius,
            f32 maxDistance,
            ecs::EntityId ignoreEntity = ecs::kNullEntity);

        [[nodiscard]] static std::vector<ecs::EntityId> overlapSphere(
            const Scene& scene,
            const Vec3& center,
            f32 radius,
            ecs::EntityId ignoreEntity = ecs::kNullEntity);

        [[nodiscard]] const PhysicsStats& stats() const noexcept { return m_stats; }

    private:
        struct Contact
        {
            ecs::EntityId a{ ecs::kNullEntity };
            ecs::EntityId b{ ecs::kNullEntity }; // kNullEntity means infinite ground plane
            Vec3 point{ 0.0f };
            Vec3 normal{ 0.0f, 1.0f, 0.0f }; // Points from A to B (or ground up for ground)
            f32 penetration{ 0.0f };
            f32 restitution{ 0.3f };
            f32 friction{ 0.5f };
        };

        void stepFixed(Scene& scene, f32 dt);
        void generateContacts(Scene& scene, std::vector<Contact>& contacts);
        void solveContacts(Scene& scene, std::vector<Contact>& contacts, f32 dt);

        EventBus& m_eventBus;
        f32 m_accumulator{ 0.0f };
        PhysicsStats m_stats{};

        static constexpr f32 kFixedDt = 1.0f / 120.0f;
        static constexpr u32 kMaxSubsteps = 6;
        static constexpr u32 kSolverIterations = 8;
    };
}
