#pragma once
// Internal to the terrain system: T11.2 runtime virtual texture of the ground (Shaders/World/TerrainVt.hlsl*).
//   * pages of 128 x 128 texels, baked on the GPU when a pixel asked for them, kept in a pool of array slices
//   * a window of 64 x 64 pages per level around the camera; the page table is rebuilt when something changed
//   * roads (RoadComponent) and still decals are part of the pages; changing one bakes its pages again
#include "WorldViewConstants.h"
#include <Acheron/Content/TerrainTiles.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Gfx/RenderGraph.h>
#include <Acheron/Render/WorldRenderer.h>
#include <Acheron/World/Scene.h>
#include <array>
#include <functional>
#include <unordered_map>
#include <vector>

namespace acheron::render::detail
{
    class TerrainVt : NonCopyable
    {
    public:
        // Catmull-Rom curve through the knots (x, z, half width), a point about every `step` metres; w = metres along it.
        static void roadCurve(const std::vector<Vec4>& knots, bool closed, f32 step, std::vector<Vec4>& points);
        static constexpr u32 kLevels = 16, kWindow = 64, kCells = kWindow * kWindow;
        static constexpr u32 kPageTexels = 128, kBorder = 8, kInner = 112;
        static constexpr f64 kPageSize = 0.5;                          // m, level 0

        TerrainVt(gfx::GfxDevice& device, content::AssetDatabase& assets);
        ~TerrainVt();
        [[nodiscard]] bool ready() const;

        struct Ground                                                  // the terrain under the pages
        {
            DVec3 corner{};
            f64 size{ 0.0 };                                           // m per side
            u32 tileLevels{ 0 };
            std::function<bool(u32 level, u32 x, u32 z)> resident;     // terrain tiles on the GPU
        };
        // Once per frame, primary view. `blocking`: no fading, many pages per frame.
        bool textured{ true };  // T16.8: false = the computed layers everywhere
        void update(world::Scene& scene, const Ground& ground, const DVec3& camera, f32 dt, bool blocking, u32 poolPages, bool rivers, bool antiTiling);
        void reset();                                                  // another terrain, or none
        void invalidate(f64 x0, f64 z0, f64 x1, f64 z1, u32 tileLevel = kInvalidIndex);  // m from the corner: bake again (only pages that read this tile level)
        void tileArrived(u32 level, u32 x, u32 z);                     // pages that made do with coarser samples

        struct Nodes { gfx::RGBuffer table, wanted; gfx::RGTexture albedo, surface; [[nodiscard]] bool active() const { return table.isValid(); } };
        // Primary view, before anything shades: page table, pages, empty request list.
        Nodes addPasses(gfx::RenderGraph& graph, const WorldViewCB& cb);
        void addReadback(gfx::RenderGraph& graph, gfx::RGBuffer wanted);
        [[nodiscard]] u32 viewSrv(const DVec3& renderOrigin);          // TerrainVtView

        // True while the entity's decal is part of the pages: shading leaves it out on the terrain.
        [[nodiscard]] bool holdsDecal(u32 entity) const;
        [[nodiscard]] const TerrainVtStats& stats() const noexcept { return m_stats; }

    private:
        struct Page
        {
            u32 level{ kInvalidIndex };                                // kInvalidIndex: free
            i32 x{ 0 }, z{ 0 };
            u64 wanted{ 0 };                                           // frame
            u64 baked{ 0 };                                            // frame
            f32 shown{ 1.0f };                                         // fade
            bool coarse{ false };                                      // baked before its terrain tile was there
            bool stale{ false };
        };
        struct Road { u32 entity{ 0 }; u64 hash{ 0 }; u32 type{ 0 }; f32 edge{ 0 }, opacity{ 1 }; std::vector<Vec4> points; f64 lo[2]{}, hi[2]{}; };  // xz from the corner, half width, m along
        struct Stamp                                                   // a decal
        {
            u64 hash{ 0 }, changed{ 0 }, seen{ 0 };
            i32 order{ 0 };
            bool baked{ false }, settled{ false };                      // in the pages to bake; in all of them
            DVec3 centre{};                                            // from the corner
            Vec4 rows[3]{};                                            // world -> box, from its centre
            Vec4 colour{}, emissive{}, params{};
            f64 radius{ 0.0 };
        };
        [[nodiscard]] static f64 pageSize(u32 level) { return kPageSize * static_cast<f64>(1u << level); }
        [[nodiscard]] i32 pagesPerSide(u32 level) const { return static_cast<i32>(1u << (m_levels - 1 - level)); }
        [[nodiscard]] static u32 cell(u32 level, i32 x, i32 z) { return level * kCells + static_cast<u32>(z & 63) * kWindow + static_cast<u32>(x & 63); }
        [[nodiscard]] bool inWindow(u32 level, i32 x, i32 z) const;
        [[nodiscard]] u32 pageAt(u32 level, i32 x, i32 z) const;       // slot
        void release(u32 slot);
        [[nodiscard]] u32 takeSlot();
        void createPool(u32 pages);
        void updateRoads(world::Scene& scene, bool rivers);
        void updateDecals(world::Scene& scene);
        void updateLayers(world::Scene& scene);
        void rebuildTable();

        gfx::GfxDevice& m_device;
        content::AssetDatabase& m_assets;
        struct Scan { u32 layer; u64 material; };
        std::vector<Scan> m_scans;                                     // T16.8: layers that come from textures
        u64 m_scanKey{ 0 }, m_nextScanKey{ 0 };
        u32 m_unpin{ 0 };                                              // frames until the pinned mips may go
        gfx::PipelineHandle m_scanPso, m_layerPso, m_layerMipPso, m_bakePso, m_clearPso;
        gfx::TextureHandle m_layerColour, m_layerRelief, m_albedo, m_surface;
        gfx::BufferHandle m_table;
        std::array<gfx::BufferHandle, gfx::kMaxFramesInFlight> m_readback{};
        struct Window { std::array<i32, kLevels * 2> origin{}; u64 generation{ 0 }; bool pending{ false }; };
        std::array<Window, gfx::kMaxFramesInFlight> m_history{};       // where the windows were when a request list was written

        bool m_active{ false }, m_layersMade{ false }, m_tableDirty{ true }, m_blocking{ false }, m_antiTiling{ true };
        DVec3 m_corner{};
        f64 m_size{ 0.0 };
        u32 m_levels{ 0 }, m_tileLevels{ 0 };
        std::array<i32, kLevels * 2> m_origin{};                       // first page of each window
        std::vector<Page> m_pages;
        std::vector<u32> m_free;
        std::vector<u32> m_at;                                         // cell -> slot
        std::vector<u32> m_entries;                                    // the page table
        struct Bake { u32 slot; u32 tileLevel; };
        std::vector<Bake> m_bakes;                                     // this frame's
        std::vector<Road> m_roads;
        std::vector<Vec4> m_knots;                                     // scratch
        std::unordered_map<u32, Stamp> m_decals;
        u64 m_frame{ 0 }, m_generation{ 1 };
        f32 m_bias{ 0.0f };
        TerrainVtStats m_stats{};
    };
}
