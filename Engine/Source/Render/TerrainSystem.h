#pragma once
// Internal to the world renderer: T11.1 large terrain (Shaders/World/Terrain*.hlsl*).
//   * keeps the tiles around the cameras in a pool of texture array slices, coarse levels first
//   * per view: how far each level reaches (never past a missing tile), GPU culling, the visibility-buffer draw
//   * shadow casters for the virtual shadow map pages and the cascades
#include "TerrainVt.h"
#include "WorldViewConstants.h"
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Content/TerrainTiles.h>
#include <Acheron/Gfx/RenderGraph.h>
#include <Acheron/Render/WorldRenderer.h>
#include <Acheron/World/Scene.h>
#include <array>
#include <atomic>
#include <functional>
#include <future>
#include <unordered_map>
#include <vector>

namespace acheron::render::detail
{
    struct GpuTerrainView    // == TerrainView (Terrain.hlsli)
    {
        Vec3 corner; u32 levels;
        u32 material, entityId, slotSrv, pageSrv;
        u32 heightSrv, normalSrv, splatSrv, boundsSrv;
        Vec4 range[content::kTerrainMaxLevels];
        f32 shadowDrop; u32 deformSrv, holes; f32 pad;
    };
    static_assert(sizeof(GpuTerrainView) == 192);
    struct GpuTerrainSlot
    {
        i32 tile[2]; u32 level, parent;
        u32 children; f32 minY, maxY; u32 used;
    };
    static_assert(sizeof(GpuTerrainSlot) == 32);

    struct TerrainFrame          // one viewport, one frame
    {
        bool active{ false };
        u32 viewSrv{ kInvalidIndex }, slotSrv{ kInvalidIndex };
        u32 candidateSrv{ kInvalidIndex }, candidates{ 0 };          // slots of the camera view
        u32 allSrv{ kInvalidIndex }, allCount{ 0 };                  // the same without the frustum (cascades)
        u32 viewport{ 0 };
    };

    class TerrainSystem : NonCopyable
    {
    public:
        TerrainSystem(gfx::GfxDevice& device, content::AssetDatabase& assets);
        ~TerrainSystem();

        [[nodiscard]] bool ready(bool meshShaders) const;

        // Once per frame, primary view: loads and evicts tiles for the cameras of the last frame and this one.
        // `blocking` loads everything in reach at once. `changed(centre relative to the terrain's corner, radius, level)` reports new caster geometry.
        using ChangedFn = std::function<void(const DVec3& centre, f32 radius, u32 level)>;
        void update(world::Scene& scene, const DVec3& camera, f32 focalPx, bool enabled, bool blocking, bool holes, const ChangedFn& changed);
        // Which terrain update() works for; null without one. Its low corner in absolute world space.
        [[nodiscard]] content::TerrainStore* store() const noexcept { return m_store.get(); }
        [[nodiscard]] const std::shared_ptr<content::TerrainStore>& sharedStore() const noexcept { return m_store; }
        [[nodiscard]] const DVec3& corner() const noexcept { return m_corner; }
        [[nodiscard]] bool castShadows() const noexcept { return m_castShadows; }

        TerrainFrame beginView(u32 viewportId, const DVec3& camera, const DVec3& renderOrigin, f32 focalPx, const Vec4 planes[6], bool cut, f32 dt, u32 deformSrv = kInvalidIndex);

        // T11.2: the ground's virtual texture; null without a terrain or while it is off. Call after update().
        bool waterBanks{};
        void updateVt(world::Scene& scene, const DVec3& camera, f32 dt, bool enabled, bool blocking, u32 poolPages, bool rivers, bool antiTiling = true);
        [[nodiscard]] TerrainVt* vt() const noexcept { return m_vtOn ? m_vt.get() : nullptr; }
        [[nodiscard]] TerrainVt::Nodes& vtNodes() noexcept { return m_vtNodes; }  // this frame's, set by the primary view

        // The list of patches a view draws, for every pass of that view.
        struct Patches { gfx::RGBuffer list, args; };
        struct DrawOutputs { gfx::RGTexture vis, depth; gfx::RGBuffer bits; };
        // phase 0: no occlusion culling, 1: visible last frame, 2: newly visible (needs `hzb`).
        DrawOutputs addDrawPasses(gfx::RenderGraph& graph, const WorldViewCB& cb, const TerrainFrame& f, std::span<const u8> cull, u32 phase,
                                  gfx::RGTexture vis, gfx::RGTexture depth, gfx::RGTexture hzb, gfx::RGBuffer bits, u32 width, u32 height, bool primary, std::span<const gfx::RGTexture> alsoRead = {});

        // Ray tracing: a coarse mesh of the ground around the camera, one instance per 256 m tile.
        struct RayMesh { u64 mesh; Vec3 position; };   // relative to the render origin
        void updateRays(const DVec3& camera, bool blocking);
        [[nodiscard]] std::vector<RayMesh> rayMeshes(const DVec3& renderOrigin) const;
        [[nodiscard]] u32 material() const noexcept { return m_material; }
        [[nodiscard]] u32 entityId() const noexcept { return m_entityId; }

        // Vertex-shader lists: `firstView` = first plane set, one draw per view.
        Patches addListPass(gfx::RenderGraph& graph, const WorldViewCB& cb, const TerrainFrame& f, std::span<const u8> cull, u32 firstView, u32 views, const char* name);
        void drawCascade(gfx::RGContext& ctx, const Patches& p, u32 cascade);    // view constants set by the caller
        void drawForward(gfx::RGContext& ctx, const Patches& p, bool sss);

        struct ShadowPass { gfx::RGBuffer list, args; [[nodiscard]] bool valid() const { return args.isValid(); } };
        ShadowPass addShadowCullPass(gfx::RenderGraph& graph, const WorldViewCB& cb, gfx::RGBuffer dirty, gfx::RGBuffer counters, gfx::RGBuffer table, u32 maxDirty);
        void drawShadows(gfx::RGContext& ctx, const ShadowPass& s, gfx::RGBuffer table, u32 half);  // 0 pages, 1 static layer; pool bound, view constants set

        [[nodiscard]] const TerrainRenderStats& stats() const noexcept { return m_stats; }

        // A low-resolution copy of the whole terrain (kCoarseSide^2, m above the corner) for the sun horizon and sky visibility maps.
        static constexpr u32 kCoarseSide = 513;
        [[nodiscard]] const std::vector<f32>& coarseHeights() const noexcept { return m_coarse; }
        [[nodiscard]] u64 coarseKey() const noexcept { return m_coarseKey; }

    private:
        static constexpr u32 kSlots = 256;
        struct Slot
        {
            content::TerrainTilePtr tile;           // its samples stay in memory for bounds and re-uploads
            u32 level{ 0 }, x{ 0 }, z{ 0 };
            i32 minY{ 0 }, maxY{ 0 };
            i32 quadrant[4][2]{};                   // height ranges
            u64 wantedFrame{ 0 };
            u32 children{ 0 };
        };
        struct Ready { content::TerrainTilePtr tile; std::vector<f32> heights; std::vector<i16> normals; std::vector<f32> bounds; };
        struct Loading { std::future<std::shared_ptr<Ready>> future; };
        struct ViewState { gfx::BufferHandle bits; f32 reach[content::kTerrainMaxLevels]{}; bool valid{ false }; };
        struct Camera { DVec3 position; f32 focalPx; };

        static constexpr i32 kRaySide = 5;            // tiles, centred on the camera's
        static constexpr u32 kRayLevel = 1;           // a tile of this level per mesh
        static constexpr u32 kRayQuads = 64;          // 4 m quads
        struct RayTile
        {
            u64 mesh{ 0 };
            i32 x{ -1 }, z{ -1 };                     // what the mesh shows
            u64 usableFrame{ 0 };                     // a new mesh enters the mesh table one frame later
            bool stale{ false };
            i32 nextX{ -1 }, nextZ{ -1 };
            std::future<std::shared_ptr<content::MeshData>> next;
        };
        static std::shared_ptr<content::MeshData> buildRayMesh(content::TerrainStore& store, i32 x, i32 z, bool holes);

        static std::shared_ptr<Ready> prepare(content::TerrainTilePtr tile, bool holes);
        void reset();
        [[nodiscard]] u32 find(u32 level, u32 x, u32 z) const;
        [[nodiscard]] f32 baseRange(f32 focalPx) const;                                          // reach of level 0 (m)
        [[nodiscard]] f32 tileDistance(const DVec3& local, u32 level, u32 x, u32 z) const;       // 0 inside its box
        bool place(const std::shared_ptr<Ready>& r, const ChangedFn& changed);
        void evict(u32 slot);
        void updateCoarse();
        void addReadback(gfx::RenderGraph& graph, gfx::RGBuffer args, u64 offset, u64 bytes);

        gfx::GfxDevice& m_device;
        content::AssetDatabase& m_assets;
        gfx::PipelineHandle m_args, m_cull, m_draw, m_shadowTiles, m_shadowPatches, m_shadowDraw, m_cascade, m_forward, m_forwardSss;
        gfx::TextureHandle m_heights, m_normals, m_splat, m_bounds;

        std::shared_ptr<content::TerrainStore> m_store;
        DVec3 m_corner{};
        u32 m_material{ 0 }, m_entityId{ 0 };
        bool m_castShadows{ true };
        std::array<Slot, kSlots> m_slots;
        std::unordered_map<u64, u32> m_lookup;                       // tile key -> slot
        std::vector<u32> m_free;
        std::vector<std::pair<u32, u64>> m_cooling;                  // slot, frame of its last use
        std::unordered_map<u64, Loading> m_loading;
        std::vector<Camera> m_cameras, m_nextCameras;
        std::unordered_map<u32, ViewState> m_views;
        u64 m_frame{ 0 }, m_changeCursor{ 0 };
        bool m_holes{ true };  // T26.10: in the picture
        std::array<RayTile, kRaySide * kRaySide> m_rays;
        std::vector<f32> m_coarse;
        u64 m_coarseKey{ 0 }, m_coarseRevision{ ~0ull };
        std::array<gfx::BufferHandle, gfx::kMaxFramesInFlight> m_readback{};
        std::array<bool, gfx::kMaxFramesInFlight> m_readbackPending{};
        TerrainRenderStats m_stats{};
        std::unique_ptr<TerrainVt> m_vt;
        bool m_vtOn{ false };
        TerrainVt::Nodes m_vtNodes{};
    };
}
