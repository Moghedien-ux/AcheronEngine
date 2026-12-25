#pragma once
// =====================================================================================
// T11.1: the tile pyramid of a large terrain.
//   * Level 0 holds one sample every 0.5 m; every coarser level halves the resolution, up to one tile for
//     the whole world. A tile covers 256 x 256 quads of its level and stores one more sample on every side.
//   * Heights are integers (1/256 m), so tiles that share an edge agree on it bit for bit.
//   * Layer weights (grass, rock, dirt, snow) use half the height resolution.
//   * Every 8 x 8 quad patch stores a height range that also covers all finer levels below it.
//   * On disk: one file, every tile compressed on its own (gradient predictor + Rice codes), read through a
//     memory mapping. Sculpted tiles live in a second, small file next to the scene.
// =====================================================================================

#include <Acheron/Core/Types.h>
#include <atomic>
#include <filesystem>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace acheron { class JobSystem; }

namespace acheron::content
{
    inline constexpr u32 kTerrainQuads       = 256;                     // per tile side
    inline constexpr u32 kTerrainSide        = kTerrainQuads + 3;       // samples -1 .. 257
    inline constexpr u32 kTerrainSplatQuads  = kTerrainQuads / 2;
    inline constexpr u32 kTerrainSplatSide   = kTerrainSplatQuads + 3;  // samples -1 .. 129
    inline constexpr u32 kTerrainPatchQuads  = 8;
    inline constexpr u32 kTerrainPatches     = kTerrainQuads / kTerrainPatchQuads;  // per tile side
    inline constexpr u32 kTerrainMaxLevels   = 8;                       // 16 km at 0.5 m
    inline constexpr f32 kTerrainSpacing     = 0.5f;                    // m between level 0 samples
    inline constexpr f32 kTerrainHeightStep  = 1.0f / 256.0f;           // m

    // The generator hands over square regions of 8 x 8 level 0 tiles plus a margin the coarser levels need.
    inline constexpr u32 kTerrainRegionTiles       = 8;
    inline constexpr u32 kTerrainRegionMargin      = 16;
    inline constexpr u32 kTerrainRegionSide        = kTerrainRegionTiles * kTerrainQuads + 1 + 2 * kTerrainRegionMargin;
    inline constexpr u32 kTerrainSplatRegionMargin = 15;
    inline constexpr u32 kTerrainSplatRegionSide   = kTerrainRegionTiles * kTerrainSplatQuads + 1 + 2 * kTerrainSplatRegionMargin;

    inline constexpr i8 kTerrainNoHole = -127;
    inline constexpr f32 kTerrainHoleStep = 1.0f / 32.0f;  // m

    struct TerrainTile
    {
        u32 level{ 0 }, x{ 0 }, z{ 0 };
        std::vector<i32> heights;   // kTerrainSide^2, rows along x, in height steps
        std::vector<u32> splat;     // kTerrainSplatSide^2, RGBA8: grass, rock, dirt, snow
        std::vector<i32> bounds;    // kTerrainPatches^2 x (lowest, highest)
        // T26.10: distance to the edge of the nearest hole at every height sample, in 1/32 m, above 0 inside of one; at most 4 m. Empty: no hole.
        std::vector<i8> holes;

        [[nodiscard]] i32 height(i32 lx, i32 lz) const { return heights[static_cast<usize>(lz + 1) * kTerrainSide + static_cast<usize>(lx + 1)]; }
    };
    using TerrainTilePtr = std::shared_ptr<const TerrainTile>;

    [[nodiscard]] constexpr u64 terrainTileKey(u32 level, u32 x, u32 z) { return (u64{ level } << 40) | (u64{ z } << 20) | x; }

    [[nodiscard]] std::vector<u8> encodeTerrainTile(const TerrainTile& tile);
    [[nodiscard]] bool decodeTerrainTile(std::span<const u8> data, TerrainTile& tile);  // level, x and z are the caller's

    // Writes a world file region by region.
    class TerrainWriter : NonCopyable
    {
    public:
        // tilesPerSide: level 0 tiles, a power of two in 8 .. 128. `key` identifies the settings the world was made from.
        TerrainWriter(std::filesystem::path file, u32 tilesPerSide, u64 key, JobSystem* jobs);
        ~TerrainWriter();

        // heights: kTerrainRegionSide^2 height steps, splat: kTerrainSplatRegionSide^2 RGBA8. Any order, one at a time.
        void addRegion(u32 rx, u32 rz, const i32* heights, const u32* splat);
        [[nodiscard]] bool finish(std::string& error);  // coarser levels, index, rename to the final name

    private:
        void append(u32 level, u32 x, u32 z, const std::vector<u8>& blob);

        struct Impl;
        std::unique_ptr<Impl> m;
    };

    class TerrainStore : NonCopyable
    {
    public:
        // Null when the file is missing, damaged or was made from other settings. Key 0: any settings.
        [[nodiscard]] static std::shared_ptr<TerrainStore> open(const std::filesystem::path& file, u64 key);
        ~TerrainStore();

        [[nodiscard]] u32 levels() const noexcept { return m_levels; }
        [[nodiscard]] u32 tilesPerSide(u32 level) const noexcept { return m_tiles >> level; }
        [[nodiscard]] i32 quadsPerSide(u32 level) const noexcept { return static_cast<i32>((m_tiles >> level) * kTerrainQuads); }
        [[nodiscard]] f32 worldSize() const noexcept { return static_cast<f32>(m_tiles * kTerrainQuads) * kTerrainSpacing; }
        [[nodiscard]] u64 key() const noexcept { return m_key; }
        [[nodiscard]] u64 fileBytes() const noexcept { return m_fileSize; }
        [[nodiscard]] const std::filesystem::path& file() const noexcept { return m_path; }

        // Any thread. Reads and decodes unless the tile is cached; never null for a tile inside the world
        // (a damaged tile decodes to flat ground and is logged once).
        [[nodiscard]] TerrainTilePtr tile(u32 level, u32 x, u32 z);

        // Terrain space: x, z in metres from the world's low corner.
        [[nodiscard]] f32 height(f64 x, f64 z, u32 level = 0);                   // the drawn triangles
        [[nodiscard]] bool hole(f64 x, f64 z);                                   // T26.10: no ground here
        [[nodiscard]] bool holesIn(f64 x0, f64 z0, f64 x1, f64 z1);              // may there be one in this area? Ask this before many places
        [[nodiscard]] bool anyHoles() const noexcept { return m_holes.load(std::memory_order_relaxed); }
        // A ray that starts below the ground hits nothing, unless there are holes: then it comes from a cave and stops at the ground above.
        [[nodiscard]] bool raycast(const f64 origin[3], const f32 dir[3], f32 maxDistance, f32& t, bool closed = false);  // closed: as if there were no holes

        // Samples of a whole level, clamped to the world (for the coarse sky and shadow maps).
        void readHeights(u32 level, i32 x0, i32 z0, u32 width, u32 height, std::vector<i32>& out);

        // ---- sculpting -----------------------------------------------------------------
        // Calls `fn` with the level 0 samples x0 .. x0 + w - 1 (rows along x), stores what it leaves there and rebuilds the coarser
        // levels and the patch ranges above it. The area is clamped to the world.
        using HeightEdit = std::function<void(i32 x0, i32 z0, u32 w, u32 h, std::vector<i32>& samples)>;
        using SplatEdit  = std::function<void(i32 x0, i32 z0, u32 w, u32 h, std::vector<u32>& samples)>;  // in splat samples
        void editHeights(i32 x0, i32 z0, i32 x1, i32 z1, const HeightEdit& fn);
        void editSplat(i32 x0, i32 z0, i32 x1, i32 z1, const SplatEdit& fn);
        using HoleEdit = std::function<void(i32 x0, i32 z0, u32 w, u32 h, std::vector<i8>& samples)>;     // in height samples
        void editHoles(i32 x0, i32 z0, i32 x1, i32 z1, const HoleEdit& fn);

        [[nodiscard]] u64 revision() const noexcept { return m_revision; }        // counts edits
        void changesSince(u64& cursor, std::vector<u64>& keys);                   // tiles edited since `cursor`, which moves on
        [[nodiscard]] usize editedTiles() const;
        [[nodiscard]] bool unsavedEdits() const noexcept { return m_unsaved; }
        [[nodiscard]] bool saveEdits(const std::filesystem::path& file, std::string& error, bool copy = false);  // copy: the scene's own file is still due
        [[nodiscard]] bool loadEdits(const std::filesystem::path& file, std::string& error);

        void setCacheBudget(usize tiles) { m_cacheTiles = tiles; }

    private:
        struct Entry { u64 offset; u32 size; u32 pad; };
        struct Edited { std::vector<u8> blob; TerrainTilePtr tile; bool holes{ false }; };
        struct Work;  // tiles an edit changes
        TerrainStore() = default;

        [[nodiscard]] u32 indexOf(u32 level, u32 x, u32 z) const { return m_firstIndex[level] + z * tilesPerSide(level) + x; }
        TerrainTilePtr remember(u64 key, TerrainTilePtr tile);
        template <class T, class Tent> void rebuildAbove(Work& work, i32 x0, i32 z0, i32 x1, i32 z1, u32 quads, Tent tent);
        void commit(Work& work);
        void updateHoles();  // the caller holds the mutex

        std::filesystem::path m_path;
        void* m_file{ nullptr };
        void* m_mapping{ nullptr };
        const u8* m_data{ nullptr };
        u64 m_fileSize{ 0 };
        u64 m_key{ 0 };
        u32 m_tiles{ 0 }, m_levels{ 0 };
        u32 m_firstIndex[kTerrainMaxLevels + 1]{};
        const Entry* m_index{ nullptr };

        struct Cached { TerrainTilePtr tile; std::list<u64>::iterator order; };
        mutable std::mutex m_mutex;
        std::unordered_map<u64, Cached> m_cache;
        std::list<u64> m_order;             // most recently used first
        usize m_cacheTiles{ 256 };
        std::unordered_map<u64, Edited> m_edited;
        std::vector<u64> m_changes;
        u64 m_revision{ 0 };
        bool m_unsaved{ false };
        bool m_damageLogged{ false };
        std::atomic<bool> m_holes{ false };
    };

    // --selftest: codec round trip, tile edges and coarser levels of a small world, sculpting, edits file. "" = passed.
    [[nodiscard]] std::string checkTerrainTiles(JobSystem* jobs);
}
