#pragma once

#include <Acheron/Core/Json.h>
#include <Acheron/ECS/Registry.h>
#include <Acheron/World/Air.h>
#include <Acheron/World/Components.h>
#include <Acheron/World/Vibration.h>
#include <Acheron/World/WeatherKind.h>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace acheron { class JobSystem; }
namespace acheron::content { struct MeshAsset; }
namespace acheron::physics { class World; }

namespace acheron::world
{
    // ---------------------------------------------------------------------------------
    // Scene — an entity world with a transform hierarchy, behaviours and persistence.
    //
    //   * Entities are plain ids in a sparse-set ECS; every entity has Id (stable 64-bit
    //     UUID), Name, Hierarchy and Transform components.
    //   * All other components are reflected (reflect::TypeBuilder): the editor inspector,
    //     JSON scene files, prefabs/duplication and undo snapshots all go through it.
    //   * updateTransforms() resolves the hierarchy top-down into world matrices.
    // ---------------------------------------------------------------------------------
    class Scene : NonCopyable
    {
    public:
        Scene();

        EntityId createEntity(std::string name = "Entity", EntityId parent = ecs::kNullEntity, u64 uuid = 0);
        void destroyEntity(EntityId e);  // recursive
        void destroyRoots(std::span<const EntityId> roots);  // many topmost ones at once (T25.4)
        void clear();

        // keepWorld: preserve the world-space placement while re-parenting.
        void setParent(EntityId child, EntityId parent, bool keepWorld = true);
        void placeChild(EntityId child, usize index);  // among those with the same parent (T25.3)
        [[nodiscard]] bool isAncestor(EntityId ancestor, EntityId e) const;
        [[nodiscard]] EntityId parentOf(EntityId e) const;
        [[nodiscard]] const std::vector<EntityId>& childrenOf(EntityId e) const;
        [[nodiscard]] std::vector<EntityId> roots() const;

        [[nodiscard]] bool isValid(EntityId e) const noexcept { return m_registry.isAlive(e); }
        [[nodiscard]] EntityId findByUuid(u64 uuid) const;  // T21.1: one hash lookup
        [[nodiscard]] EntityId find(const reflect::EntityRef& ref) const { return ref.isValid() ? findByUuid(ref.uuid) : ecs::kNullEntity; }
        [[nodiscard]] EntityId findByName(std::string_view name) const;
        [[nodiscard]] std::string& name(EntityId e) { return m_registry.get<NameComponent>(e).name; }
        [[nodiscard]] u64 uuid(EntityId e) const { return m_registry.get<IdComponent>(e).uuid; }
        [[nodiscard]] TransformComponent& transform(EntityId e) { return m_registry.get<TransformComponent>(e); }

        // T15.1: with `jobs` the trees of the roots are updated side by side.
        void updateTransforms(JobSystem* jobs = nullptr);
        void updateTree(EntityId e);  // T21.1: only e and what is below it; its parent is up to date
        void setWorldTransform(EntityId e, const Mat4& world);

        // Behaviour simulation (Play mode).
        void beginPlay();
        void tick(f32 dt);
        [[nodiscard]] f64 playTime() const noexcept { return m_playTime; }
        void setPlayTime(f64 t) noexcept { m_playTime = t; }  // T21.7: a saved game goes on
        [[nodiscard]] f32 timeScale() const noexcept { return m_timeScale; }
        [[nodiscard]] WeatherNow& weatherNow() noexcept { return m_weatherNow; }  // T26.1: written by the renderer
        [[nodiscard]] const WeatherNow& weatherNow() const noexcept { return m_weatherNow; }
        void setTimeScale(f32 s) noexcept { m_timeScale = s < 0.05f ? 0.05f : (s > 4.0f ? 4.0f : s); }

        // T25.8: in a game on several computers the player at this one; -1 = all players are here.
        [[nodiscard]] i32 localPlayer() const noexcept { return m_localPlayer; }
        void setLocalPlayer(i32 player) noexcept { m_localPlayer = player; }

        // Persistence. AssetRefs are written as asset paths through `assets`.
        [[nodiscard]] JsonValue serializeEntity(EntityId e, const reflect::AssetResolver* assets) const;
        EntityId deserializeEntity(const JsonValue& json, EntityId parent, const reflect::AssetResolver* assets, bool freshUuids);
        [[nodiscard]] std::string serialize(const reflect::AssetResolver* assets) const;
        bool deserialize(const std::string& text, const reflect::AssetResolver* assets);
        // Document form ({format, version, entities}) so callers can add sections (materials, ...).
        [[nodiscard]] JsonValue::Object serializeDocument(const reflect::AssetResolver* assets, JobSystem* jobs = nullptr) const;  // jobs: on all threads (T21.7)
        bool deserializeDocument(const JsonValue& doc, const reflect::AssetResolver* assets);
        EntityId duplicate(EntityId e, const reflect::AssetResolver* assets);

        [[nodiscard]] ecs::Registry& registry() noexcept { return m_registry; }
        [[nodiscard]] const ecs::Registry& registry() const noexcept { return m_registry; }
        [[nodiscard]] usize entityCount() const noexcept { return m_registry.entityCount(); }

        // Monotonic counter bumped by any structural change (UIs can cache against it).
        [[nodiscard]] u64 revision() const noexcept { return m_revision; }
        void touch() noexcept { ++m_revision; }

        // T16.2: solid trunks of the biome's trees around the camera, upright cylinders. The renderer places the trees
        // and fills this (BiomeSystem); characters and rays (SimPhysics) meet them. Never saved.
        struct Trunk { DVec3 base; f32 radius, height; };
        [[nodiscard]] std::vector<Trunk>& trunks() noexcept { return m_trunks; }
        [[nodiscard]] const std::vector<Trunk>& trunks() const noexcept { return m_trunks; }

        [[nodiscard]] static u64 newUuid();

        // T25.1: where colliders find their meshes, and the colliders as the physics saw them last (SimPhysics sets it).
        void setMeshes(std::function<const content::MeshAsset*(u64)> source) { m_meshes = std::move(source); }
        [[nodiscard]] const content::MeshAsset* mesh(u64 id) const { return id && m_meshes ? m_meshes(id) : nullptr; }
        [[nodiscard]] AirNow& air() noexcept { return m_air; }  // T26.3: the wind and what pushes it, worked out by the renderer
        [[nodiscard]] const AirNow& air() const noexcept { return m_air; }
        [[nodiscard]] std::vector<Vibration>& vibrations() noexcept { return m_vibrations; }  // T26.13: that are felt now; Vibration.h
        [[nodiscard]] std::shared_ptr<physics::World>& physicsWorld() noexcept { return m_physics; }
        [[nodiscard]] const std::shared_ptr<physics::World>& physicsWorld() const noexcept { return m_physics; }

    private:
        EntityId deserializeTree(const JsonValue& json, EntityId parent, const reflect::AssetResolver* assets, bool freshUuids);
        void updateRecursive(EntityId e, const Mat4& parentWorld, const DVec3& parentPosition);
        void updateOne(EntityId e, const Mat4& parentWorld, const DVec3& parentPosition);
        struct TreePart { std::span<const EntityId> entities; Mat4 world; DVec3 position; };  // with the place of their parent
        std::vector<TreePart> m_treeParts;  // T15.1: scratch of updateTransforms

        std::function<const content::MeshAsset*(u64)> m_meshes;
        std::shared_ptr<physics::World> m_physics;
        AirNow m_air;
        std::vector<Vibration> m_vibrations;
        std::vector<Trunk> m_trunks;
        ecs::Registry m_registry;
        std::unordered_map<u64, EntityId> m_byUuid;
        std::unordered_map<u64, u64>* m_renamed{ nullptr };  // T21.1: old uuid -> new uuid while a tree is copied
        std::vector<EntityId> m_rootOrder;  // stable ordering of root entities for the outliner
        f64 m_playTime{ 0.0 };
        f32 m_timeScale{ 1.0f };
        i32 m_localPlayer{ -1 };
        u64 m_revision{ 1 };
        WeatherNow m_weatherNow;
    };
}
