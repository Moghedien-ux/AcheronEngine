#pragma once
// =====================================================================================
// T26.6: ways through air and water (internal to Navigation).
//
// A tile of the world as cubes of free space, the largest that fit (a sparse octree, as in Brewer: "3D Flight Navigation Using Sparse
// Voxel Octrees", Game AI Pro 3, 2017). What stands there is made wider by the radius of the flyer first, so a middle
// that stays in free cubes never brings its body to a wall. There is a layer of tiles for each size of flyer, for air and for water,
// and only tiles that somebody needs are made, on the jobs.
// =====================================================================================

#include "NavMesh.h"
#include <Acheron/World/Water.h>
#include <deque>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace acheron::world::nav
{
    constexpr u32 kAirSizes = 4, kAirLayers = kAirSizes * 2;
    struct AirLayer { f32 radius{ 0.5f }; u32 cells{ 64 }; bool water{ false }; };
    [[nodiscard]] AirLayer airLayer(u32 layer) noexcept;
    [[nodiscard]] u32 airLayerOf(f32 radius, bool water) noexcept;

    struct AirInput
    {
        TileInput in;
        u32 layer{ 0 };
        std::shared_ptr<const WaterField> water;
    };
    struct AirTile
    {
        static constexpr u32 kFree = 0xffffffffu, kBlocked = 0xfffffffeu;
        i32 tx{ 0 }, tz{ 0 };
        u32 layer{ 0 }, serial{ 0 };
        u64 hash{ 0 };
        i32 y0{ 0 };                   // number of the first root cube upwards
        std::vector<u32> roots;        // cubes as large as the tile: free, blocked, or the first of eight parts
        std::vector<u32> nodes;
        u32 below{ kFree }, above{ kFree };
        f64 buildMs{ 0 };
    };
    [[nodiscard]] AirTile buildAirTile(const AirInput& in);

    // A free cube. id: where it is and how large, the same for as long as it exists.
    struct AirCube { bool known{ true }, free{ false }; DVec3 lo{}; f32 size{ 0 }; u64 id{ 0 }; };

    class AirSpace
    {
    public:
        f32 tileSize{ 32.0f };
        std::unordered_map<u64, std::unique_ptr<AirTile>> tiles;  // by layer and tile

        [[nodiscard]] static u64 key(u32 layer, u32 tile) noexcept { return (static_cast<u64>(layer) << 32) | tile; }
        [[nodiscard]] u32 tileAt(const DVec3& p) const noexcept { return tileKey(static_cast<i32>(std::floor(p.x / tileSize)), static_cast<i32>(std::floor(p.z / tileSize))); }
        [[nodiscard]] AirCube at(u32 layer, const DVec3& p) const;
        [[nodiscard]] bool free(u32 layer, const DVec3& p) const { return at(layer, p).free; }
        // The straight way from a to b is free (and known).
        [[nodiscard]] bool clear(u32 layer, const DVec3& a, const DVec3& b) const;
        // The free place nearest to p, looked for upwards first (in water downwards).
        [[nodiscard]] bool nearestFree(u32 layer, const DVec3& p, f32 reach, DVec3& out) const;
        // The free cubes on the other side of one face of a cube. face: 0 low x, 1 high x, 2 low y, 3 high y, 4 low z, 5 high z.
        void beside(u32 layer, const AirCube& cube, u32 face, std::vector<AirCube>& out, std::vector<u32>& missing) const;
    };

    // A* over the cubes: each is entered at the place on the common face nearest to the straight line to the goal. Then the way is pulled straight.
    class AirSearch
    {
    public:
        void begin(const AirSpace& space, u32 layer, const DVec3& start, const DVec3& goal, u32 maxCubes);
        bool step(const AirSpace& space, u32& budget);  // true = finished
        [[nodiscard]] bool reached() const noexcept { return m_found; }
        void result(const AirSpace& space, std::vector<DVec3>& points) const;
        [[nodiscard]] const std::vector<u32>& missing() const noexcept { return m_missing; }  // tiles it came to that do not exist yet
        [[nodiscard]] u32 looked() const noexcept { return m_looked; }

    private:
        struct Node { u64 id{ 0 }; AirCube cube; Vec3 entry{}; u32 parent{ 0xffffffffu }; f32 g{ 0 }; bool closed{ false }; };
        u32 m_layer{ 0 }, m_maxCubes{ 0 }, m_best{ 0 }, m_looked{ 0 };
        f32 m_bestLeft{ 0 };
        DVec3 m_start{};
        Vec3 m_goal{};
        u64 m_goalId{ 0 };
        bool m_found{ false }, m_over{ true };
        std::vector<Node> m_nodes;
        std::unordered_map<u64, u32> m_byId;
        std::vector<std::pair<f32, u32>> m_heap;
        std::vector<AirCube> m_beside;
        std::vector<u32> m_missing;
    };
} // namespace acheron::world::nav
