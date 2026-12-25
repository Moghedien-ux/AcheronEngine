#pragma once
// Internal to the world renderer: T10.6 octahedral impostors (Shaders/World/Impostor*.hlsl*).
//   * bakes and loads the atlases of the (mesh, material) pairs that ask for one
//   * keeps one 32-byte record per foliage instance on the GPU; meshes exist only up to the swap distance
//   * GPU culling, the visibility-buffer draw and the sun shadow casters
#include "WorldViewConstants.h"
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Gfx/RenderGraph.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <unordered_map>
#include <vector>

namespace acheron::render::detail
{
    struct GpuImpostorInfo   // == ImpostorInfo (Impostor.hlsli)
    {
        Vec3 center; f32 radius;
        Vec3 boxCenter; u32 frames;
        Vec3 boxHalf; u32 flags;
        u32 colorSrv, normalSrv, depthSrv; f32 metallic;
        f32 tile, maxLod, pad[2];
    };
    static_assert(sizeof(GpuImpostorInfo) == 80);
    struct GpuImpostorGroup
    {
        Vec3 origin; u32 info;
        u32 material, entityId, flags; f32 wind;
        f32 detail, maxDistance, pad[2];
    };
    static_assert(sizeof(GpuImpostorGroup) == 48);
    struct GpuImpostorRecord
    {
        Vec3 center; f32 radius;
        u32 rotation[2], group, pad;
    };
    static_assert(sizeof(GpuImpostorRecord) == 32);
    struct GpuImpostorChunk
    {
        Vec3 center; f32 radius;
        u32 first, count, group; f32 minRadius;
    };
    static_assert(sizeof(GpuImpostorChunk) == 32);

    inline constexpr u32 kBiomeGroups = 32u;            // T11.3: groups 0 .. 31 belong to the biome species
    void packRotation(const Quat& q, u32 out[2]);
    inline constexpr u32 kInstanceImpostor = 8192u;     // Instance.flags bit13, detail in bits 24..31
    inline constexpr f32 kImpostorFadeStart = 0.85f;    // share of the swap distance where the cross-fade starts
    [[nodiscard]] u32 packImpostorDetail(f32 detail);   // the instance flag bits
    [[nodiscard]] f32 impostorDetail(u32 flagBits);     // the value the GPU decodes from them

    // One foliage component's impostor data: the mesh instances near the camera live in slots that keep
    // their index while the camera moves, so per-instance GPU state (occlusion bits) stays attached.
    struct FoliageSet
    {
        u64 key{ 0 };                    // changes with the instances, the mesh or the material
        std::vector<Vec4> spheres;       // relative to the component's instance origin
        u32 group{ 0 };
    };
    struct FoliageSlots                  // per viewport
    {
        u64 key{ 0 };
        std::vector<u32> slotOf;         // per instance, kInvalidIndex = none
        std::vector<u32> instanceOf;     // per slot, kInvalidIndex = free
        std::vector<u32> freeSlots;
        std::vector<u8> lod;             // per slot
    };

    struct ImpostorFrame                 // one viewport, one frame
    {
        bool active{ false };
        f32 swapScale{ 0.0f };           // swap distance per metre of sphere radius
        f32 focalPx{ 1.0f };
        std::vector<GpuImpostorGroup> groups;
        std::vector<GpuImpostorInfo> infos;
        std::unordered_map<const content::ImpostorAsset*, u32> infoIndex;
        std::vector<GpuImpostorRecord> dynamicRecords;
        std::vector<GpuImpostorChunk> dynamicChunks;
        u32 staticRecords{ 0 }, staticChunks{ 0 };
        u32 dynamicChunkSrv{ kInvalidIndex };
        u32 srv[4]{ kInvalidIndex, kInvalidIndex, kInvalidIndex, kInvalidIndex };  // WorldViewCB::impostorSrv
        // T11.3: records and chunks in the biome's pool. Tiles in sight (first chunk, count), and all of them with their bounds.
        u32 biomeRecordSrv{ kInvalidIndex }, biomeChunkSrv{ kInvalidIndex }, biomeRecords{ 0 };
        std::vector<std::pair<u32, u32>> biomeVisible;
        std::vector<GpuImpostorChunk> biomeTiles;
        u32 biomeTileSrv{ kInvalidIndex };
        bool cards{ true };  // T16.8: false = every one finds its own depth (slow)
        [[nodiscard]] u32 records() const { return staticRecords + static_cast<u32>(dynamicRecords.size()) + biomeRecords; }
        [[nodiscard]] u32 listCapacity() const { return staticRecords + static_cast<u32>(dynamicRecords.size()) + (std::min)(biomeRecords, 1u << 18); }  // per distance bucket
    };

    struct ImpostorStats { u32 baked{ 0 }, loaded{ 0 }, waiting{ 0 }; f32 lastBakeMs{ 0.0f }; };

    class ImpostorSystem : NonCopyable
    {
    public:
        ImpostorSystem(gfx::GfxDevice& device, content::AssetDatabase& assets);
        ~ImpostorSystem();

        [[nodiscard]] bool ready() const;

        // Once per frame, primary view, after buildFrameTables(): loads the impostors the scene asks for from the
        // derived data cache, or bakes at most one (editor only; `bake` false = only what a pak brought).
        void updateAssets(world::Scene& scene, const content::AssetDatabase::GpuTables& tables, bool bake);
        // Rebuilds the foliage records when the scene's foliage changed. Groups are added in the same order every frame.
        void updateFoliage(world::Scene& scene);

        // The impostor to use for this pair; null while there is none.
        [[nodiscard]] const content::ImpostorAsset* find(u64 meshId, u64 materialId) const { return m_assets.impostor(meshId, materialId); }
        [[nodiscard]] FoliageSet* foliage(u64 entityKey);

        ImpostorFrame beginView(world::Scene& scene, const DVec3& renderOrigin, f32 focalPx) const;
        // An object with its own record this frame. Returns false when it cannot be shown as an impostor (non-uniform scale).
        bool addObject(ImpostorFrame& f, const content::ImpostorAsset& a, const Mat4& world, const Vec4& sphere, u32 material, u32 entityId, f32 detail, bool only) const;
        // T11.3: fills one of the first groups. False while the pair has no impostor.
        bool setGroup(ImpostorFrame& f, u32 index, u64 meshId, u64 materialId, u64 shownAs, const Vec3& origin, u32 entityId, f32 wind, f32 detail, f32 maxDistance, bool castShadows) const;
        void upload(ImpostorFrame& f) const;

        struct DrawOutputs { gfx::RGTexture vis, depth; gfx::RGBuffer stats; };
        // Culls every record and draws the survivors over the visibility buffer. `cull` = CullCB bytes (frustum planes).
        DrawOutputs addDrawPasses(gfx::RenderGraph& graph, const WorldViewCB& cb, const ImpostorFrame& f, std::span<const u8> cull,
                                  gfx::RGTexture vis, gfx::RGTexture depth, gfx::RGTexture hzb, gfx::RGBuffer stats, u32 width, u32 height);

        struct ShadowPass { gfx::RGBuffer pairs, args; };
        ShadowPass addShadowCullPass(gfx::RenderGraph& graph, const WorldViewCB& cb, const ImpostorFrame& f, gfx::RGBuffer dirty, gfx::RGBuffer& counters,
                                     gfx::RGBuffer table, u32 maxDirty, bool layer);  // `counters` becomes the version after this pass
        void drawShadows(gfx::RGContext& ctx, const ShadowPass& s, gfx::RGBuffer table, u32 half);  // pool bound as depth target, view constants set

        [[nodiscard]] const ImpostorStats& stats() const noexcept { return m_stats; }

    private:
        using Wanted = content::ImpostorRequest;
        struct Source
        {
            u64 signature{ 0 };      // cheap: material values, mesh revision
            u64 sourceHash{ 0 };     // what the bake would read (0 = not computed)
            u32 stableFrames{ 0 };
            bool failed{ false };    // tried with this signature
            bool pinned{ false };
        };
        bool texturesReady(const content::MaterialAsset& m, bool pin) const;
        std::vector<u8> bake(const Wanted& w, u64 sourceHash, const content::AssetDatabase::GpuTables& tables);

        gfx::GfxDevice& m_device;
        content::AssetDatabase& m_assets;
        gfx::PipelineHandle m_args, m_cull, m_draw, m_drawCards, m_shadowCull, m_shadowDraw, m_bakeDraw, m_bakeDown;
        std::unordered_map<u64, Source> m_sources;
        std::unordered_map<u64, FoliageSet> m_foliage;
        std::vector<u64> m_foliageOrder;
        u64 m_foliageKey{ 0 };
        gfx::BufferHandle m_records, m_chunks;
        u32 m_recordCount{ 0 }, m_chunkCount{ 0 };
        ImpostorStats m_stats{};
    };
}
