#pragma once
// Internal to the world renderer: T11.3 procedural placement on the large terrain (Shaders/World/BiomePlace.hlsl).
//   * the GPU places the species of every 512 m tile around the camera, a few tiles per frame
//   * the CPU reads the places back, groups them into chunks of 64 neighbours and puts them into one pool of impostor
//     records, which the impostor culling, drawing and shadows use (T10.6)
//   * near the camera the same records become mesh instances, in slots that keep their index
#include "ImpostorSystem.h"
#include <Acheron/Content/TerrainTiles.h>
#include <Acheron/Render/WorldRenderer.h>
#include <array>
#include <atomic>
#include <functional>
#include <future>
#include <memory>

namespace acheron::render::detail
{
    class BiomeSystem : NonCopyable
    {
    public:
        static constexpr u32 kMaxSpecies = kBiomeGroups;
        static constexpr u32 kLayers     = 3;
        static constexpr u32 kTileLevel  = 2;          // terrain level: 512 m tiles, a sample every 2 m

        BiomeSystem(gfx::GfxDevice& device, content::AssetDatabase& assets);
        ~BiomeSystem();
        [[nodiscard]] bool ready() const;

        // Once per frame, primary view, after the terrain's update. `changed(centre from the terrain's corner, radius)`: new shadow casters.
        using ChangedFn = std::function<void(const Vec3& centre, f32 radius)>;
        void update(world::Scene& scene, const std::shared_ptr<content::TerrainStore>& store, const DVec3& corner, const DVec3& camera, bool enabled, bool blocking, const ChangedFn& changed);
        void addPlacementPass(gfx::RenderGraph& graph, const WorldViewCB& cb);   // same frame, primary view
        [[nodiscard]] bool active() const noexcept { return m_active; }

        // ---- one view ----
        struct Species                       // what the renderer needs for the mesh instances
        {
            u64 mesh{ 0 }, material{ 0 };
            u32 entity{ 0 };
            struct Part { u64 mesh{ 0 }, material{ 0 }; };
            std::array<Part, 3> more{};      // T16.8: the other meshes of the plant
            u32 parts{ 1 };
            bool tree{ false };              // bends like one
            Vec4 sphere{};                   // around all parts
            f32 maxScale{ 1.0f }, wind{ 0.0f }, cullDistance{ 0.0f }, detail{ 1.0f };
            bool castShadows{ true }, impostor{ true };
            bool inWater{ false };
            // placement
            u32 layer{ 0 };
            f32 spacing{ 1.0f }, density{ 1.0f }, minScale{ 1.0f }, align{ 0.0f }, sink{ 0.0f };
            f32 cosSlope{ 0.0f }, minHeight{ 0.0f }, maxHeight{ 0.0f }, minMoisture{ 0.0f }, maxMoisture{ 1.0f };
            f32 clusterSize{ 1.0f }, clustering{ 0.0f };
            Vec4 ground{};
            f32 trunk{ 0.0f };               // T16.2: radius of the solid trunk in mesh units, 0 = walk through
        };
        struct Slot { u64 tile{ 0 }; u32 record{ 0 }; std::array<u8, 4> lod{ 0xFF, 0xFF, 0xFF, 0xFF }; };   // tile 0 = free
        struct SpeciesView { std::vector<Slot> slots; std::vector<u32> free; };
        [[nodiscard]] const std::vector<Species>& species() const noexcept { return m_species; }

        // Adds the groups and the tiles to the view's impostors; the caller picks those in sight.
        void beginView(ImpostorFrame& f, const ImpostorSystem& impostors, const DVec3& renderOrigin) const;
        // Chooses the instances that are meshes in this view. `f` inactive: no impostors, meshes up to a fixed distance.
        std::array<SpeciesView, kMaxSpecies>& updateMeshes(u32 viewport, const DVec3& camera, const ImpostorFrame& f, bool meshShadows);
        // World matrix (relative to the render origin) and bounding sphere of a used slot.
        [[nodiscard]] Mat4 instance(const Species& s, const Slot& slot, const DVec3& renderOrigin, Vec4& sphere) const;

        // T16.2: the trunks around the camera, for physics (Scene::trunks).
        void publishTrunks(world::Scene& scene, const DVec3& camera);

        [[nodiscard]] const BiomeStats& stats() const noexcept { return m_stats; }

    private:
        static constexpr u32 kChunk         = 64;         // records per chunk; a chunk owns 64 places in the record buffer
        static constexpr u32 kCapacity      = 1u << 16;   // placed instances per tile
        static constexpr u32 kTilesLive     = 1, kTilesBlocking = 4;   // placed per frame

        struct Placed { u32 at; f32 height; u32 look, normal; };       // == Placed (BiomePlace.hlsl)
        struct Range { u32 firstChunk{ 0 }, chunks{ 0 }, instances{ 0 }; };
        struct TileData
        {
            std::vector<GpuImpostorRecord> records;       // chunk * 64 + k, centres from the terrain's corner
            std::vector<GpuImpostorChunk> chunks;         // `first` from the tile's first record
            std::array<Range, kMaxSpecies> species{};
            u32 gpuChunks{ 0 };                           // the first ones: species with impostors
            u32 instances{ 0 };
            Vec4 bounds{};                                // of the chunks with impostors
            Vec4 all{};
            bool fine{ false };                           // heights of level 0
            f32 cpuMs{ 0.0f };
        };
        using TileDataPtr = std::shared_ptr<const TileData>;
        struct Tile
        {
            TileDataPtr data;
            u64 serial{ 0 };                              // new places
            u64 key{ 0 };
            u32 poolFirst{ kInvalidIndex }, poolCount{ 0 };
            bool stale{ false };
            std::future<TileDataPtr> refined;
            u64 refinedFor{ 0 };
        };
        struct Inputs { std::vector<f32> heights; std::vector<u32> weights; f32 cpuMs{ 0.0f }; };
        struct Work                                       // a tile on its way
        {
            u32 x{ 0 }, z{ 0 };
            u64 key{ 0 };
            std::future<std::shared_ptr<Inputs>> inputs;
            std::shared_ptr<Inputs> ready;
            std::future<TileDataPtr> data;
            bool onGpu{ false };
            f32 cpuMs{ 0.0f };
        };
        struct Dispatch { u64 tile; u32 slot; };
        struct GpuBlocker { Vec2 a, b; f32 halfA, halfB; Vec2 pad; };
        struct Blocker { GpuBlocker shape; };             // from the terrain's corner
        struct Meshes
        {
            std::array<SpeciesView, kMaxSpecies> species;
            std::unordered_map<u64, std::vector<u32>> slotOf;   // tile serial -> per record, kInvalidIndex = none
            u64 key{ 0 }, frame{ 0 };
        };

        static TileDataPtr organise(const std::vector<Placed>& placed, const std::vector<Species>& species, content::TerrainStore& store, u32 x, u32 z, bool fine);
        static void finishBounds(TileData& d, const std::vector<Species>& species);
        void reset();
        void createStamp();
        void collectSpecies(world::Scene& scene);
        void collectBlockers(world::Scene& scene);
        [[nodiscard]] u32 allocate(u32 chunks);
        void release(u32 first, u32 count);
        void put(Tile& t);                                // into the pool
        void grow(u32 chunks);

        gfx::GfxDevice& m_device;
        content::AssetDatabase& m_assets;
        gfx::PipelineHandle m_place, m_clear;
        gfx::BufferHandle m_stamp, m_out, m_counters;
        f32 m_stampSpacing{ 0.05f };                      // smallest distance between two points of the stamp, in stamp sides
        std::array<gfx::BufferHandle, gfx::kMaxFramesInFlight> m_readback{};
        std::array<std::vector<Dispatch>, gfx::kMaxFramesInFlight> m_reading;
        u32 m_outTiles{ 0 };

        std::shared_ptr<content::TerrainStore> m_store;
        DVec3 m_corner{};
        std::vector<Species> m_species;
        std::vector<Blocker> m_blockers;
        std::vector<Vec4> m_knots, m_curve;
        u64 m_key{ 0 };
        std::unordered_map<u64, std::pair<u64, f32>> m_trunkOf;   // mesh -> revision, trunk radius
        u64 m_changeCursor{ 0 }, m_frame{ 0 }, m_nextSerial{ 1 };
        bool m_active{ false };
        std::unordered_map<u64, Tile> m_tiles;            // terrain tile key
        std::unordered_map<u64, const Tile*> m_bySerial;
        std::unordered_map<u64, Work> m_work;
        std::vector<Dispatch> m_dispatch;                 // this frame
        gfx::BufferHandle m_records, m_chunks;
        u32 m_poolChunks{ 0 };
        std::vector<std::pair<u32, u32>> m_freeRanges;    // first, count; sorted
        struct Cooling { u32 first, count; u64 frame; };
        std::vector<Cooling> m_cooling;
        std::unordered_map<u32, Meshes> m_views;
        BiomeStats m_stats{};
    };
}
