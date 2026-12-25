#pragma once
// =====================================================================================
// T24.1: the walkable ground of a world as rectangles in tiles (internal to Navigation).
//
//  * buildNavTile() turns what stands in one tile into polygons. Any thread, no Scene.
//  * NavMesh keeps the tiles, joins neighbours at their borders and answers questions
//    about places: which polygon, how high, the nearest ground, walking along it.
//
// A tile sees a strip of its neighbours, so walls behind a border count and two tiles
// built apart from each other agree about their common edge.
// =====================================================================================

#include <Acheron/Content/TerrainTiles.h>
#include <Acheron/Math/Math.h>
#include <Acheron/Physics/CollisionShapes.h>
#include <Acheron/World/Navigation.h>
#include <memory>
#include <unordered_map>
#include <vector>

namespace acheron::world::nav
{
    // A polygon anywhere: tile in the upper half, number in the lower. 0 = none.
    using PolyRef = u64;
    [[nodiscard]] constexpr u32 tileKey(i32 tx, i32 tz) noexcept { return (static_cast<u32>(tx + 32768) << 16) | (static_cast<u32>(tz + 32768) & 0xffffu); }
    [[nodiscard]] constexpr i32 tileX(u32 key) noexcept { return static_cast<i32>(key >> 16) - 32768; }
    [[nodiscard]] constexpr i32 tileZ(u32 key) noexcept { return static_cast<i32>(key & 0xffffu) - 32768; }
    [[nodiscard]] constexpr PolyRef polyRef(u32 tile, u32 poly) noexcept { return (static_cast<u64>(tile) << 32) | poly; }
    [[nodiscard]] constexpr u32 refTile(PolyRef r) noexcept { return static_cast<u32>(r >> 32); }
    [[nodiscard]] constexpr u32 refPoly(PolyRef r) noexcept { return static_cast<u32>(r); }

    // ---- what a tile is made from ----------------------------------------------------
    struct NavShape  // a collider, relative to the tile's corner
    {
        u32 shape{ 0 };  // ColliderShape
        Vec3 center{};
        Quat rotation{};
        Vec3 half{};
        f32 radius{ 0 }, height{ 0 };
        // T25.1: hull and mesh; `center` is where their 0, 0, 0 is, `half` their scale
        std::shared_ptr<const physics::ConvexHull> hull;
        std::shared_ptr<const physics::CollisionMesh> mesh;
    };
    struct NavArea  // a box in which walking costs more, or is not allowed
    {
        Vec3 center{};
        Quat rotation{};
        Vec3 half{};
        f32 cost{ 1.0f };
        bool blocked{ false };
    };
    struct TileInput
    {
        i32 tx{ 0 }, tz{ 0 };
        DVec3 origin{};
        u64 hash{ 0 };
        u32 serial{ 0 };
        u32 cells{ 0 };
        f32 cellSize{ 0.2f };
        f32 agentRadius{ 0.4f }, agentHeight{ 1.8f }, maxClimb{ 0.45f }, minNormalY{ 0.7f };
        // A landscape: its own samples around the tile. Sample (0, 0) is at groundX/Z.
        std::vector<f32> ground;
        u32 groundWidth{ 0 }, groundDepth{ 0 };
        f32 groundX{ 0 }, groundZ{ 0 }, groundStep{ 1 };
        // A large terrain: read here, on the job's thread.
        std::shared_ptr<content::TerrainStore> store;
        DVec3 storeCorner{};
        std::vector<NavShape> shapes;
        std::vector<NavArea> areas;
        bool air{ false };  // T26.6: for flying: all below a landscape is solid, and nothing may be left out

        [[nodiscard]] u32 border() const noexcept { return static_cast<u32>(std::ceil(agentRadius / cellSize)) + 2; }
    };

    // ---- a built tile ------------------------------------------------------------------
    // A rectangle along the axes that lies on a plane. Sides: 0 low x, 1 high x, 2 low z, 3 high z.
    struct Poly
    {
        f32 x0{ 0 }, x1{ 0 }, z0{ 0 }, z1{ 0 };
        f32 y{ 0 }, slopeX{ 0 }, slopeZ{ 0 };  // height at (x0, z0) and its change per metre
        f32 cost{ 1.0f };
        u32 firstLink{ 0 };
        u16 linkCount{ 0 };
        u8 onBorder{ 0 };  // bit per side that lies on the tile's border

        [[nodiscard]] f32 heightAt(f32 x, f32 z) const noexcept { return y + slopeX * (x - x0) + slopeZ * (z - z0); }
    };
    struct Link  // the way out of a polygon, relative to the tile's corner
    {
        Vec3 left{}, right{};  // seen when walking through
        u32 from{ 0 }, to{ 0 };
        u8 side{ 0 };          // the side of `from` it lies on
        u8 corners{ 3 };       // 1: the left end is a corner of the ground, 2: the right one. Only there a shortest way turns
    };
    struct BorderSeg
    {
        f32 lo{ 0 }, hi{ 0 }, yLo{ 0 }, yHi{ 0 };
        u32 poly{ 0 };
        bool cornerLo{ true }, cornerHi{ true };
    };
    struct Tile
    {
        i32 tx{ 0 }, tz{ 0 };
        DVec3 origin{};
        u64 hash{ 0 };
        u32 serial{ 0 };
        f64 buildMs{ 0 };
        std::vector<Poly> polys;
        std::vector<Link> links;         // inside the tile, by `from`
        std::vector<BorderSeg> border[4];
        std::vector<Link> across[4];     // to the neighbour on that side, by `from`; `to` is a polygon there
    };
    [[nodiscard]] Tile buildNavTile(const TileInput& in);

    // T26.6: what is solid in each column of a tile and the strip around it.
    struct SolidColumns
    {
        u32 side{ 0 };
        i32 border{ 0 };
        std::vector<u32> first;                    // of a column, side * side + 1
        std::vector<std::pair<f32, f32>> spans;    // bottom, top
    };
    void rasterSolids(const TileInput& in, SolidColumns& out);

    // ---- all tiles -------------------------------------------------------------------
    class NavMesh
    {
    public:
        explicit NavMesh(const NavSettings& settings) : m_settings(settings) {}

        void clear() { m_tiles.clear(); polys = links = 0; }
        [[nodiscard]] usize size() const noexcept { return m_tiles.size(); }
        [[nodiscard]] const Tile* tile(u32 key) const
        {
            const auto it = m_tiles.find(key);
            return it == m_tiles.end() ? nullptr : it->second.get();
        }
        [[nodiscard]] const Poly* poly(PolyRef ref, const Tile** in = nullptr) const
        {
            const Tile* t = tile(refTile(ref));
            if (in) *in = t;
            return t && refPoly(ref) < t->polys.size() ? &t->polys[refPoly(ref)] : nullptr;
        }
        template <class Fn> void each(Fn&& fn) const { for (const auto& [key, t] : m_tiles) fn(key, *t); }

        void install(Tile&& t);  // and joins it with its neighbours
        void remove(u32 key);

        [[nodiscard]] u32 keyAt(const DVec3& p) const noexcept
        {
            return tileKey(static_cast<i32>(std::floor(p.x / m_settings.tileSize)), static_cast<i32>(std::floor(p.z / m_settings.tileSize)));
        }
        // The ground of a tile's own polygon under (or a little above) p.
        [[nodiscard]] PolyRef polyAt(const DVec3& p, f32 up, f32 down) const;
        // The nearest ground within `reach` metres to the side; `on` is the place on it.
        [[nodiscard]] PolyRef nearest(const DVec3& p, f32 reach, f32 up, f32 down, DVec3& on) const;
        [[nodiscard]] DVec3 closestOn(PolyRef ref, const DVec3& p) const;
        [[nodiscard]] bool stillOn(PolyRef ref, const DVec3& p, f32 up, f32 down) const;

        // Walks from p (on `ref`) by `way` over the polygons. At an edge it slides along or stops there.
        // True = it met an edge. p and ref end where it stands.
        bool walk(DVec3& p, PolyRef& ref, const DVec3& way, bool slide) const;

        // Every way out of a polygon: fn(PolyRef to, const Link&, const Tile&).
        template <class Fn> void waysOut(PolyRef ref, Fn&& fn) const
        {
            const Tile* t = nullptr;
            const Poly* p = poly(ref, &t);
            if (!p) return;
            for (u32 i = 0; i < p->linkCount; ++i) { const Link& l = t->links[p->firstLink + i]; fn(polyRef(refTile(ref), l.to), l, *t); }
            for (u32 side = 0; side < 4; ++side)
                if (p->onBorder & (1u << side))
                    for (auto it = firstAcross(*t, side, refPoly(ref)); it != t->across[side].end() && it->from == refPoly(ref); ++it)
                        fn(polyRef(neighbour(*t, side), it->to), *it, *t);
        }

        u32 polys{ 0 }, links{ 0 };  // of all tiles

    private:
        [[nodiscard]] static u32 neighbour(const Tile& t, u32 side) noexcept
        {
            return tileKey(t.tx + (side == 1 ? 1 : side == 0 ? -1 : 0), t.tz + (side == 3 ? 1 : side == 2 ? -1 : 0));
        }
        [[nodiscard]] static std::vector<Link>::const_iterator firstAcross(const Tile& t, u32 side, u32 poly);
        void join(Tile& t, u32 side);

        const NavSettings& m_settings;
        std::unordered_map<u32, std::unique_ptr<Tile>> m_tiles;
    };
} // namespace acheron::world::nav
