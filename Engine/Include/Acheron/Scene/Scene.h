#pragma once

#include <Acheron/AI/Navigation.h>
#include <Acheron/Assets/AssetManager.h>
#include <Acheron/Core/Types.h>
#include <Acheron/ECS/Components.h>
#include <Acheron/ECS/Registry.h>
#include <Acheron/Gameplay/GameplayFramework.h>
#include <Acheron/Math/Math.h>
#include <Acheron/World/Landscape.h>
#include <memory>
#include <string>
#include <vector>

namespace acheron
{
    enum class ScenePreset : u8
    {
        PbrShowcase = 0,
        ArenaRelicTrial,
        PhysicsDemolition,
        OutdoorTerrain,
        SolarOrrery
    };

    struct EnvironmentSettings
    {
        f32 sunAzimuthDeg{ 38.0f };
        f32 sunElevationDeg{ 42.0f };
        Vec3 sunColor{ 1.0f, 0.95f, 0.86f };
        f32 sunIntensity{ 3.6f };

        Vec3 skyZenith{ 0.08f, 0.24f, 0.58f };
        Vec3 skyHorizon{ 0.54f, 0.68f, 0.84f };
        Vec3 groundBounce{ 0.14f, 0.13f, 0.12f };
        f32 ambientIblStrength{ 0.65f };

        f32 fogStart{ 36.0f };
        f32 fogDensity{ 0.0065f };

        f32 cloudCoverage{ 0.56f };
        f32 cloudSpeed{ 1.0f };
        f32 windStrength{ 1.0f };
        f32 waterLevel{ -1.6f };

        bool shadowsEnabled{ true };
        f32 shadowStrength{ 0.88f };
        f32 shadowBias{ 0.0008f };
        f32 shadowNormalBias{ 0.035f };
        f32 shadowOrthoHalfSize{ 24.0f };

        Vec3 gravity{ 0.0f, -9.81f, 0.0f };
        bool groundPlaneEnabled{ true };
        f32 groundPlaneY{ 0.0f };

        [[nodiscard]] Vec3 sunDirection() const noexcept
        {
            const f32 az = sunAzimuthDeg * kDegToRad;
            const f32 el = sunElevationDeg * kDegToRad;
            return Vec3{
                std::cos(el) * std::sin(az),
                std::sin(el),
                std::cos(el) * std::cos(az)
            }.normalized();
        }
    };

    class Scene final : NonCopyable
    {
    public:
        explicit Scene(std::string name = "Untitled Scene");

        ecs::EntityId createEntity(const std::string& name = "Entity", ecs::EntityId parent = ecs::kNullEntity);
        void destroyEntity(ecs::EntityId entity);
        ecs::EntityId duplicateEntity(ecs::EntityId source);

        void setParent(ecs::EntityId child, ecs::EntityId newParent, bool keepWorldTransform = true);
        [[nodiscard]] bool isAncestorOf(ecs::EntityId potentialAncestor, ecs::EntityId node) const;

        void updateWorldTransforms();
        void updateBehaviors(f32 deltaTime, f32 elapsedTime, AssetManager& assets);
        void updateAnimations(f32 deltaTime, const AssetManager& assets, bool advanceMotionTracks);
        void updateNavAgents(f32 deltaTime);
        void clear();

        [[nodiscard]] f32 sampleGroundHeight(f32 worldX, f32 worldZ) const noexcept;
        [[nodiscard]] Vec3 sampleGroundNormal(f32 worldX, f32 worldZ) const noexcept;
        [[nodiscard]] LandscapeData& landscape() noexcept { return m_landscape; }
        [[nodiscard]] const LandscapeData& landscape() const noexcept { return m_landscape; }
        [[nodiscard]] NavGrid& navGrid() noexcept { return m_navGrid; }
        [[nodiscard]] const NavGrid& navGrid() const noexcept { return m_navGrid; }

        // Realm Directive (World / Match Rules C++ class)
        void setDirectiveClass(const std::string& className);
        [[nodiscard]] const std::string& directiveClassName() const noexcept { return m_directiveClassName; }
        [[nodiscard]] RealmDirective* directive() noexcept { return m_directive.get(); }
        [[nodiscard]] const RealmDirective* directive() const noexcept { return m_directive.get(); }

        // High-level entity spawners
        ecs::EntityId spawnPrimitive(
            AssetManager& assets,
            const std::string& name,
            const std::string& meshName,
            const std::string& materialName,
            const Vec3& pos,
            const Vec3& scale = Vec3::one(),
            ecs::BodyType bodyType = ecs::BodyType::Dynamic,
            f32 mass = 1.0f,
            ecs::ColliderShape collider = ecs::ColliderShape::Box);

        ecs::EntityId spawnCharacter(
            AssetManager& assets,
            const std::string& name,
            const Vec3& pos,
            const std::string& avatarClassName = "SentinelAvatar",
            const std::string& initialClip = "Idle");

        ecs::EntityId spawnGolem(
            AssetManager& assets,
            const std::string& name,
            const Vec3& pos,
            const std::vector<Vec3>& patrolWaypoints = {});

        ecs::EntityId spawnWorldProp(
            AssetManager& assets,
            const std::string& name,
            const std::string& meshName,
            const Vec3& pos,
            const Vec3& scale = Vec3::one(),
            f32 yawDeg = 0.0f,
            bool addStaticCollider = true,
            const Vec3& colliderHalfExtents = { 0.8f, 1.5f, 0.8f });

        ecs::EntityId spawnLight(
            const std::string& name,
            ecs::LightType type,
            const Vec3& pos,
            const Vec3& color,
            f32 intensity,
            f32 range = 16.0f);

        void loadPreset(ScenePreset preset, AssetManager& assets);

        [[nodiscard]] ecs::Registry& registry() noexcept { return m_registry; }
        [[nodiscard]] const ecs::Registry& registry() const noexcept { return m_registry; }

        [[nodiscard]] EnvironmentSettings& environment() noexcept { return m_environment; }
        [[nodiscard]] const EnvironmentSettings& environment() const noexcept { return m_environment; }

        [[nodiscard]] const std::string& name() const noexcept { return m_name; }
        void setName(std::string name) { m_name = std::move(name); }

        [[nodiscard]] std::vector<ecs::EntityId> rootEntities() const;
        [[nodiscard]] ecs::EntityId findPrimaryAvatar() const;
        [[nodiscard]] ecs::EntityId findEntityByName(std::string_view name) const;

    private:
        void updateTransformRecursive(ecs::EntityId e, const Mat4& parentWorld, const Quat& parentRot, const Vec3& parentScale);

        std::string m_name;
        ecs::Registry m_registry;
        EnvironmentSettings m_environment{};

        std::string m_directiveClassName{ "FreeRoamDirective" };
        std::shared_ptr<RealmDirective> m_directive;
        LandscapeData m_landscape{};
        NavGrid m_navGrid{};
    };
}
