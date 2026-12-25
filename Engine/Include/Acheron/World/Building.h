#pragma once
// What levels are built of (T25.3): curves and things along them, block-out shapes, and rays against everything that is
// visible. Docs/Gameplay/Phase25.md, section T25.3.
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/World/Scene.h>
#include <memory>
#include <span>
#include <unordered_map>
#include <vector>

namespace acheron::physics { struct CollisionMesh; }

namespace acheron::world
{
    // ---- rays -------------------------------------------------------------------------------------------
    struct SurfaceHit
    {
        EntityId entity{ ecs::kNullEntity };
        DVec3 point{};
        Vec3 normal{ 0, 1, 0 };
        f32 distance{ 0.0f };
    };

    // The surfaces of a scene as they are drawn: meshes that do not bend, and terrains. No collider is needed. It is a list made
    // once; make a new one after the scene changed. `without`: entities it leaves out, with all below them.
    class SurfaceRays
    {
    public:
        explicit SurfaceRays(const Scene& scene, std::span<const EntityId> without = {});
        SurfaceRays(const Scene& scene, const DVec3& low, const DVec3& high, std::span<const EntityId> without = {});  // only what reaches into the box
        [[nodiscard]] bool cast(const DVec3& from, const Vec3& direction, f32 reach, SurfaceHit& hit) const;  // `direction` has length 1
        // The ground below or above a place: the land, and where there is none the surface closest in height.
        [[nodiscard]] bool ground(const DVec3& at, SurfaceHit& hit) const;

    private:
        void collect(const Scene& scene, const DVec3* low, const DVec3* high, std::span<const EntityId> without);
        struct Item { EntityId entity; std::shared_ptr<const physics::CollisionMesh> mesh; Mat4 world, inverse; DVec3 position; AABB bounds; };
        std::vector<Item> m_items;
        const Scene* m_scene{ nullptr };
    };

    // ---- curves -----------------------------------------------------------------------------------------
    // A smooth way through the points of a Spline (its children with a Spline Point), in the space of its entity.
    struct SplineCurve
    {
        struct Knot { Vec3 place, in, out; f32 width{ 1.0f }, roll{ 0.0f }; };  // `in`, `out`: ways per part of the curve
        struct Point { Vec3 position, forward{ 0, 0, 1 }, up{ 0, 1, 0 }, right{ 1, 0, 0 }; f32 width{ 1.0f }; };

        std::vector<Knot> knots;
        std::vector<f32> sums;     // length up to each of kSteps pieces of each part
        f32 length{ 0.0f };
        bool closed{ false };

        static constexpr u32 kSteps = 16;
        [[nodiscard]] u32 parts() const noexcept { return knots.size() < 2 ? 0u : static_cast<u32>(knots.size()) - (closed ? 0u : 1u); }
        [[nodiscard]] Point at(f32 distance) const;          // goes round when it is closed, else it stops at the ends
        [[nodiscard]] f32 nearest(const Vec3& place) const;  // the distance along it
        void finish(std::span<const u8> corners);            // after `place`, `width`, `roll` are set: 1 = a sharp corner
    };
    [[nodiscard]] SplineCurve splineOf(const Scene& scene, EntityId spline);
    // The entity itself or the closest one above it with a Spline.
    [[nodiscard]] EntityId splineAbove(const Scene& scene, EntityId e);
    // In the world. False: no spline with two points.
    [[nodiscard]] bool splinePointInWorld(const Scene& scene, EntityId spline, f32 distance, DVec3& place, Vec3& forward, Vec3& up);

    // Entities with a Follow Spline go on (play mode).
    void updateSplineFollowers(Scene& scene, f32 dt);

    // ---- meshes -----------------------------------------------------------------------------------------
    struct BlockOpening { f32 x{ 0.0f }, y{ 0.0f }, width{ 1.0f }, height{ 2.0f }; };  // x: its middle, y: its lower edge
    [[nodiscard]] content::MeshData blockMesh(const BlockComponent& block, std::span<const BlockOpening> openings);
    [[nodiscard]] std::vector<BlockOpening> openingsOf(const Scene& scene, EntityId block);

    // `ground`: height of the ground below a place, in the space of the curve; empty: the curve itself carries it.
    using GroundBelow = std::function<bool(const Vec3& place, f32& height)>;
    [[nodiscard]] content::MeshData splineMesh(const SplineCurve& curve, const SplineMeshComponent& how, const content::MeshAsset* piece, const GroundBelow& ground);

    // Keeps the meshes of blocks and of things along splines up to date and hands them to the Mesh Renderers of their entities.
    // They are made again where the scene is loaded, never saved or packed.
    class BuildMeshes
    {
    public:
        void update(Scene& scene, content::AssetDatabase& assets, bool editing);  // editing: the ground may change below
        [[nodiscard]] u32 count() const noexcept { return m_used; }
        [[nodiscard]] u32 made() const noexcept { return m_made; }       // since the start
        [[nodiscard]] f64 milliseconds() const noexcept { return m_ms; } // of the last update

    private:
        struct Slot { u64 uuid{ 0 }, hash{ 0 }, data{ 0 }, mesh{ 0 }, seen{ 0 }; };
        struct Shape { u64 hash{ 0 }, mesh{ 0 }, seen{ 0 }; };
        std::vector<Slot> m_slots;
        std::vector<Shape> m_shapes;                 // T16.8: blocks of the same size, texture and openings share one mesh
        std::unordered_map<u64, u32> m_shapeOf;      // hash -> index
        std::unordered_map<u64, u32> m_of;
        u64 m_frame{ 0 }, m_groundRevision{ 0 };
        u32 m_used{ 0 }, m_made{ 0 };
        f64 m_ms{ 0.0 };
    };

    [[nodiscard]] std::string checkBuilding();  // self-test without a GPU; empty = fine
}
