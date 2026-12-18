#pragma once

#include <Acheron/AI/Navigation.h>
#include <Acheron/Assets/AssetManager.h>
#include <Acheron/Core/Types.h>
#include <Acheron/ECS/Components.h>
#include <Acheron/ECS/Registry.h>
#include <Acheron/Gameplay/GameplayFramework.h>
#include <Acheron/Math/Math.h>
#include <Acheron/World/Landscape.h>
#include <Acheron/World/DayNightCycle.h>
#include <Acheron/World/WeatherSystem.h>
#include <Acheron/World/WorldStreamDriver.h>
#include <Acheron/World/WorldCellLoader.h>
#include <Acheron/World/WorldScatter.h>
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
        SolarOrrery,
        GlacialTomb,
        EclipseRitual,
        StormRoyale,
        SiberianAbyss,
        SakuraOverlook
    };

    struct StormZoneState
    {
        bool active{ false };
        Vec3 center{ 0.0f, 0.0f, 0.0f };
        f32  currentRadius{ 34.0f };
        f32  targetRadius{ 8.0f };
        f32  shrinkSpeed{ 0.85f };
        f32  damagePerSecond{ 5.5f };
        u32  phase{ 1 };
        Vec3 wallColor{ 0.58f, 0.16f, 0.94f };
        f32  wallHeight{ 44.0f };
        f32  baseY{ -4.0f };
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

        // Acheron 7.0 Volumetric Fog, Dynamic Weather, Snow Trails & Interactive Grass
        f32 volumetricFogDensity{ 0.016f };
        f32 volumetricHeightFalloff{ 0.14f };
        f32 volumetricAnisotropy{ 0.68f };
        f32 volumetricMaxDistance{ 85.0f };
        f32 snowCoverage{ 0.0f };
        f32 weatherWetness{ 0.0f };
        f32 pomStrength{ 0.65f };
        f32 snowTrailStrength{ 1.0f };
        f32 snowTrailDepth{ 0.22f };
        bool snowTrailEnabled{ true };
        bool enableGpuGrass{ true };

        f32 cloudCoverage{ 0.56f };
        f32 cloudSpeed{ 1.0f };
        f32 cloudType{ 0.52f };               // 0 = low stratus, 0.5 = sculpted cumulus, 1 = towering anvil
        f32 cloudAltitude{ 1500.0f };         // Cloud slab base altitude (m)
        f32 cloudThickness{ 1200.0f };        // Cloud vertical thickness (m)
        f32 cloudShadowStrength{ 0.58f };     // Ground & water cloud shadow attenuation (0..1)
        f32 aerialPerspectiveStrength{ 0.72f }; // Atmospheric distance scattering mix
        Vec2 windDirectionXZ{ 0.86f, 0.51f }; // Global prevailing 2D wind direction
        f32 windStrength{ 1.0f };
        f32 waterLevel{ -1.6f };
        f32 oceanWaveAmplitude{ 0.24f };
        f32 oceanWaveChoppiness{ 0.65f };
        f32 oceanFoamStrength{ 0.78f };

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

    struct WindImpulse
    {
        Vec3 position{ 0.0f };
        f32  radius{ 8.0f };
        f32  strength{ 4.0f };
        f32  ttl{ 0.45f };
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
        void resolveComponentTransforms();  // Resolve component parent-child attachment hierarchy
        void updateBehaviors(f32 deltaTime, f32 elapsedTime, AssetManager& assets);
        void updateAnimations(f32 deltaTime, const AssetManager& assets, bool advanceMotionTracks);
        void updateNavAgents(f32 deltaTime, GameplayContext* ctx = nullptr);
        void updateTriggersAndInteractables(GameplayContext& ctx, f32 deltaTime);
        void updateMultiGenreSystems(GameplayContext& ctx, f32 deltaTime);
        bool shatterDestructible(ecs::EntityId target, const Vec3& hitDir, AssetManager& assets, GameplayContext* ctx = nullptr);
        bool applyPartDamage(ecs::EntityId target, usize partIndex, f32 baseDamage, const Vec3& hitDir, AssetManager& assets, GameplayContext* ctx = nullptr);
        void addWindImpulse(const Vec3& pos, f32 radius, f32 strength, f32 duration = 0.45f);
        void updateWindImpulses(f32 dt);
        [[nodiscard]] const std::vector<WindImpulse>& windImpulses() const noexcept { return m_windImpulses; }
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

        // Acheron 12.0 world simulation: day/night + dynamic weather
        void setTimeOfDay(f32 hours) noexcept { m_driveDayNight = true; m_dayNight.setTimeOfDay(hours); updateEnvironment(0.0f); }
        void setWeather(WeatherType type, f32 transitionSeconds = 6.0f) noexcept { m_driveWeather = true; m_weather.setTarget(type, transitionSeconds); }
        void setDayNightAuto(bool enabled) noexcept { m_driveDayNight = enabled; }
        [[nodiscard]] bool isDayNightAuto() const noexcept { return m_driveDayNight; }
        void setDayNightCycleSpeed(f32 speed) noexcept { m_dayNightSpeed = std::clamp(speed, 0.0f, 20.0f); }
        [[nodiscard]] f32 dayNightCycleSpeed() const noexcept { return m_dayNightSpeed; }
        void updateEnvironment(f32 dt) noexcept;
        [[nodiscard]] const DayNightCycle& dayNight() const noexcept { return m_dayNight; }
        [[nodiscard]] const WeatherSystem& weather() const noexcept { return m_weather; }

        // World partition streaming (hierarchical cells around the focus/avatar).
        [[nodiscard]] WorldStreamDriver& worldStream() noexcept { return m_worldStream; }
        [[nodiscard]] const WorldStreamDriver& worldStream() const noexcept { return m_worldStream; }

        // Resident cooked cell set (world streaming -> cooked assets).
        [[nodiscard]] WorldCellLoader& cellLoader() noexcept { return m_cellLoader; }
        [[nodiscard]] CookedAssetStore& cookedStore() noexcept { return m_cookedStore; }

        [[nodiscard]] StormZoneState& stormZone() noexcept { return m_stormZone; }
        [[nodiscard]] const StormZoneState& stormZone() const noexcept { return m_stormZone; }

        [[nodiscard]] std::vector<WorldScatterRule>& worldScatterRules() noexcept { return m_worldScatterRules; }
        [[nodiscard]] const std::vector<WorldScatterRule>& worldScatterRules() const noexcept { return m_worldScatterRules; }

        [[nodiscard]] f32 terrorPulse() const noexcept { return m_terrorPulse; }
        void setTerrorPulse(f32 p) noexcept { m_terrorPulse = std::clamp(p, 0.0f, 1.0f); }
        [[nodiscard]] f32 nearestHunterDistance() const noexcept { return m_nearestHunterDist; }
        void setNearestHunterDistance(f32 d) noexcept { m_nearestHunterDist = d; }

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
        DayNightCycle m_dayNight{};
        WeatherSystem m_weather{};
        WorldStreamDriver m_worldStream{};
        WorldCellLoader m_cellLoader{};
        CookedAssetStore m_cookedStore{};
        bool m_worldConfigured{ false };
        bool m_driveDayNight{ false };
        bool m_driveWeather{ false };
        f32  m_dayNightSpeed{ 1.0f };

        std::string m_directiveClassName{ "FreeRoamDirective" };
        std::shared_ptr<RealmDirective> m_directive;
        LandscapeData m_landscape{};
        NavGrid m_navGrid{};
        StormZoneState m_stormZone{};
        std::vector<WorldScatterRule> m_worldScatterRules;
        std::vector<WindImpulse> m_windImpulses;
        f32 m_terrorPulse{ 0.0f };
        f32 m_nearestHunterDist{ 999.0f };
    };
}
