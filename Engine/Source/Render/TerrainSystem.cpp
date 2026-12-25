#include "TerrainSystem.h"
#include <Acheron/Core/JobSystem.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Gfx/CommandList.h>
#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Gfx/PipelineCache.h>
#include <Acheron/Gfx/UploadManager.h>
#include <Acheron/World/LargeTerrain.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>

namespace acheron::render::detail
{
    using namespace gfx;
    using namespace content;
    using namespace world;

    namespace
    {
        constexpr f32 kPixelsPerQuad   = 4.0f;    // a level is replaced where its quads would get smaller than this
        constexpr f32 kMaxBaseRange    = 130.0f;  // m: what the pool can hold (level 0 reach); reached at about 1040 px focal length
        constexpr f32 kMorphStart      = 0.7f;    // share of a level's range where vertices start to slide
        constexpr f32 kShadingReach    = 2.0f;    // normals and layers use a level this much further than its geometry
        constexpr f32 kPrefetch        = 1.2f;    // tiles load this much earlier than they are used
        constexpr f32 kRefineSeconds   = 0.75f;   // a level that was held back by missing tiles returns over this time
        constexpr u32 kUploadsPerFrame = 3;
        constexpr u32 kMaxLoading      = 24;
        constexpr u32 kListCapacity    = 65535;   // patches per list: the DispatchMesh limit
        constexpr u32 kShadowTilePairs = 16384;
        constexpr u32 kDrawArgsStride  = 20;
        constexpr f32 kFar             = 1.0e9f;
    }

    TerrainSystem::TerrainSystem(GfxDevice& device, AssetDatabase& assets) : m_device(device), m_assets(assets)
    {
        PipelineCache& pc = device.pipelines();
        m_args = pc.createCompute({ "Terrain.Args", { "World/Terrain.hlsl", "TerrainArgsCS", "cs_6_6" } });
        m_cull = pc.createCompute({ "Terrain.Cull", { "World/Terrain.hlsl", "TerrainCullCS", "cs_6_6" } });
        if (device.caps().meshShaderTier != D3D12_MESH_SHADER_TIER_NOT_SUPPORTED)
        {
            m_shadowTiles   = pc.createCompute({ "Terrain.ShadowTiles", { "World/Terrain.hlsl", "TerrainShadowTileCS", "cs_6_6" } });
            m_shadowPatches = pc.createCompute({ "Terrain.ShadowPatches", { "World/Terrain.hlsl", "TerrainShadowPatchCS", "cs_6_6" } });
            GraphicsPipelineDesc d{};
            d.name                   = "Terrain.Draw";
            d.ms                     = { "World/Terrain.hlsl", "TerrainMS", "ms_6_6" };
            d.ps                     = { "World/Terrain.hlsl", "TerrainPS", "ps_6_6" };
            d.renderTargetCount      = 1;
            d.renderTargetFormats[0] = DXGI_FORMAT_R32G32_UINT;
            d.depthFormat            = DXGI_FORMAT_D32_FLOAT;
            m_draw = pc.createGraphics(d);
            GraphicsPipelineDesc s{};
            s.name        = "Terrain.Shadow";
            s.ms          = { "World/Terrain.hlsl", "TerrainShadowMS", "ms_6_6" };
            s.cullMode    = D3D12_CULL_MODE_NONE;
            s.depthClip   = false;
            s.depthFormat = DXGI_FORMAT_D32_FLOAT;
            m_shadowDraw = pc.createGraphics(s);
        }
        GraphicsPipelineDesc c{};
        c.name                 = "Terrain.Cascade";
        c.vs                   = { "World/Terrain.hlsl", "TerrainCascadeVS", "vs_6_6" };
        c.cullMode             = D3D12_CULL_MODE_NONE;
        c.depthFormat          = DXGI_FORMAT_D32_FLOAT;
        c.slopeScaledDepthBias = -1.5f;
        c.depthClip            = false;
        m_cascade = pc.createGraphics(c);

        GraphicsPipelineDesc f{};
        f.name                   = "Terrain.Forward";
        f.vs                     = { "World/Forward.hlsl", "TerrainForwardVS", "vs_6_6" };
        f.ps                     = { "World/Forward.hlsl", "TerrainForwardPS", "ps_6_6" };
        f.renderTargetCount      = 3;
        f.renderTargetFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
        f.renderTargetFormats[1] = DXGI_FORMAT_R32_UINT;
        f.renderTargetFormats[2] = DXGI_FORMAT_R16G16_FLOAT;
        f.depthFormat            = DXGI_FORMAT_D32_FLOAT;
        m_forward = pc.createGraphics(f);
        f.name                   = "Terrain.ForwardSss";
        f.ps                     = { "World/Forward.hlsl", "TerrainForwardPS", "ps_6_6", { "FORWARD_SSS=1" } };
        f.renderTargetCount      = 6;
        for (u32 i = 3; i < 6; ++i) f.renderTargetFormats[i] = i == 3 ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R8G8B8A8_UNORM;
        m_forwardSss = pc.createGraphics(f);
        m_vt = std::make_unique<TerrainVt>(device, m_assets);
    }

    TerrainSystem::~TerrainSystem()
    {
        reset();
        for (gfx::TextureHandle t : { m_heights, m_normals, m_splat, m_bounds }) if (t.isValid()) m_device.destroy(t);
        for (BufferHandle b : m_readback) if (b.isValid()) m_device.destroy(b);
        for (PipelineHandle p : { m_args, m_cull, m_draw, m_shadowTiles, m_shadowPatches, m_shadowDraw, m_cascade, m_forward, m_forwardSss })
            if (p.isValid()) m_device.pipelines().destroy(p);
    }

    bool TerrainSystem::ready(bool meshShaders) const
    {
        const auto ok = [&](PipelineHandle h) { return h.isValid() && m_device.pipelines().get(h) != nullptr; };
        if (!ok(m_args) || !ok(m_cull) || !ok(m_cascade)) return false;
        return meshShaders ? ok(m_draw) && ok(m_shadowTiles) && ok(m_shadowPatches) && ok(m_shadowDraw) : ok(m_forward) && ok(m_forwardSss);
    }

    void TerrainSystem::reset()
    {
        for (auto& [key, l] : m_loading) if (l.future.valid()) l.future.wait();  // the jobs hold the store
        for (RayTile& r : m_rays)
        {
            if (r.next.valid()) r.next.wait();
            r = { .mesh = r.mesh };
        }
        m_loading.clear();
        m_lookup.clear();
        for (u32 i = 0; i < kSlots; ++i)
            if (m_slots[i].tile) m_cooling.emplace_back(i, m_frame);
        m_slots.fill({});
        for (auto& [id, v] : m_views)
        {
            if (v.bits.isValid()) m_device.destroy(v.bits);
        }
        m_views.clear();
        m_vt->reset();
        m_store.reset();
        m_coarse.clear();
        m_coarseRevision = ~0ull;
        m_changeCursor = 0;
    }

    u32 TerrainSystem::find(u32 level, u32 x, u32 z) const
    {
        const auto it = m_lookup.find(terrainTileKey(level, x, z));
        return it == m_lookup.end() ? kInvalidIndex : it->second;
    }

    f32 TerrainSystem::baseRange(f32 focalPx) const { return std::clamp(kTerrainSpacing * focalPx / kPixelsPerQuad, 40.0f, kMaxBaseRange); }

    f32 TerrainSystem::tileDistance(const DVec3& local, u32 level, u32 x, u32 z) const
    {
        const f64 size = static_cast<f64>(kTerrainQuads * kTerrainSpacing) * (1u << level);
        const f64 dx = (std::max)({ x * size - local.x, local.x - (x + 1) * size, 0.0 }), dz = (std::max)({ z * size - local.z, local.z - (z + 1) * size, 0.0 });
        f64 dy = 0.0;
        const auto range = [&](i32 lo, i32 hi) { dy = (std::max)({ lo * static_cast<f64>(kTerrainHeightStep) - local.y, local.y - hi * static_cast<f64>(kTerrainHeightStep), 0.0 }); };
        if (const u32 s = find(level, x, z); s != kInvalidIndex) range(m_slots[s].minY, m_slots[s].maxY);
        else for (u32 up = 1; level + up < m_store->levels(); ++up)  // the nearest ancestor: a tile is never nearer than its parent
            if (const u32 p = find(level + up, x >> up, z >> up); p != kInvalidIndex)
            {
                const i32* q = m_slots[p].quadrant[((z >> (up - 1)) & 1) * 2 + ((x >> (up - 1)) & 1)];
                range(q[0], q[1]);
                break;
            }
        return static_cast<f32>(std::sqrt(dx * dx + dy * dy + dz * dz));
    }

    // Worker: everything the GPU needs of a tile.
    std::shared_ptr<TerrainSystem::Ready> TerrainSystem::prepare(TerrainTilePtr tile, bool holes)
    {
        auto r = std::make_shared<Ready>();
        constexpr i32 side = static_cast<i32>(kTerrainSide);
        r->heights.resize(usize{ kTerrainSide } * kTerrainSide);
        for (usize i = 0; i < r->heights.size(); ++i) r->heights[i] = static_cast<f32>(tile->heights[i]) * kTerrainHeightStep;
        r->normals.resize(r->heights.size() * 2);
        const f32 up = 2.0f * kTerrainSpacing * static_cast<f32>(1u << tile->level);
        for (i32 z = 0; z < side; ++z)
        {
            const f32* row = &r->heights[static_cast<usize>(z) * side];
            const f32* before = z > 0 ? row - side : row;
            const f32* after = z + 1 < side ? row + side : row;
            const f32 sz = z > 0 && z + 1 < side ? 1.0f : 2.0f;  // the outermost ring is only there for the filter
            for (i32 x = 0; x < side; ++x)
            {
                const i32 a = (std::max)(x - 1, 0), b = (std::min)(x + 1, side - 1);
                const f32 nx = (row[a] - row[b]) * (b - a == 2 ? 1.0f : 2.0f), nz = (before[x] - after[x]) * sz;
                const f32 inv = 32767.0f / std::sqrt(nx * nx + up * up + nz * nz);
                r->normals[static_cast<usize>(z * side + x) * 2]     = static_cast<i16>(std::lround(nx * inv));
                r->normals[static_cast<usize>(z * side + x) * 2 + 1] = static_cast<i16>(std::lround(nz * inv));
            }
        }
        // T26.10: samples inside of a hole say so and how deep: 16384 m lower for each third of a quad to its edge (TerrainHeld, Terrain.hlsli).
        if (holes && !tile->holes.empty())
        {
            const f32 thirds = 3.0f * kTerrainHoleStep / (kTerrainSpacing * static_cast<f32>(1u << tile->level));
            for (usize i = 0; i < r->heights.size(); ++i)
                if (tile->holes[i] > 0) r->heights[i] = std::clamp(r->heights[i], -8000.0f, 8000.0f) - 16384.0f * (1.0f + (std::min)(std::floor(tile->holes[i] * thirds), 2.0f));
        }
        r->bounds.resize(tile->bounds.size());
        for (usize i = 0; i < r->bounds.size(); ++i) r->bounds[i] = static_cast<f32>(tile->bounds[i]) * kTerrainHeightStep;
        r->tile = std::move(tile);
        return r;
    }

    void TerrainSystem::evict(u32 slot)
    {
        Slot& s = m_slots[slot];
        m_lookup.erase(terrainTileKey(s.level, s.x, s.z));
        if (const u32 p = find(s.level + 1, s.x / 2, s.z / 2); p != kInvalidIndex) m_slots[p].children &= ~(1u << ((s.z & 1) * 2 + (s.x & 1)));
        s = {};
        m_cooling.emplace_back(slot, m_frame);
        ++m_stats.evicted;
    }

    bool TerrainSystem::place(const std::shared_ptr<Ready>& r, const ChangedFn& changed)
    {
        const TerrainTile& t = *r->tile;
        const u32 parent = find(t.level + 1, t.x / 2, t.z / 2);
        if (t.level + 1 < m_store->levels() && parent == kInvalidIndex) return false;
        if (m_free.empty()) return false;
        const u32 slot = m_free.back();
        m_free.pop_back();

        const auto upload = [&](gfx::TextureHandle tex, const void* data, u64 texel, u64 side) {
            const SubresourceData sub{ data, texel * side, texel * side * side };
            m_device.uploads().uploadTexture(tex, { &sub, 1 }, slot, true);
        };
        upload(m_heights, r->heights.data(), 4, kTerrainSide);
        upload(m_normals, r->normals.data(), 4, kTerrainSide);
        upload(m_splat, t.splat.data(), 4, kTerrainSplatSide);
        upload(m_bounds, r->bounds.data(), 8, kTerrainPatches);

        Slot& s = m_slots[slot];
        s = {};
        s.tile  = r->tile;
        s.level = t.level;
        s.x     = t.x;
        s.z     = t.z;
        s.minY  = INT32_MAX;
        s.maxY  = INT32_MIN;
        for (auto& q : s.quadrant) { q[0] = INT32_MAX; q[1] = INT32_MIN; }
        for (u32 pz = 0; pz < kTerrainPatches; ++pz)
            for (u32 px = 0; px < kTerrainPatches; ++px)
            {
                const i32* b = &t.bounds[(usize{ pz } * kTerrainPatches + px) * 2];
                i32* q = s.quadrant[(pz >= kTerrainPatches / 2 ? 2 : 0) + (px >= kTerrainPatches / 2 ? 1 : 0)];
                q[0] = (std::min)(q[0], b[0]);
                q[1] = (std::max)(q[1], b[1]);
            }
        for (const auto& q : s.quadrant) { s.minY = (std::min)(s.minY, q[0]); s.maxY = (std::max)(s.maxY, q[1]); }
        s.wantedFrame = m_frame;
        for (u32 c = 0; c < 4 && t.level > 0; ++c)
            if (find(t.level - 1, t.x * 2 + (c & 1), t.z * 2 + (c >> 1)) != kInvalidIndex) s.children |= 1u << c;
        if (parent != kInvalidIndex) m_slots[parent].children |= 1u << ((t.z & 1) * 2 + (t.x & 1));
        m_lookup[terrainTileKey(t.level, t.x, t.z)] = slot;
        ++m_stats.uploads;
        ++m_stats.uploadsTotal;

        const f64 size = static_cast<f64>(kTerrainQuads * kTerrainSpacing) * (1u << t.level), half = 0.5 * size;
        m_vt->tileArrived(t.level, t.x, t.z);
        const f64 lo = s.minY * static_cast<f64>(kTerrainHeightStep), hi = s.maxY * static_cast<f64>(kTerrainHeightStep);
        changed({ t.x * size + half, 0.5 * (lo + hi), t.z * size + half }, static_cast<f32>(std::sqrt(2.0 * half * half + 0.25 * (hi - lo) * (hi - lo))), t.level);
        return true;
    }

    void TerrainSystem::updateCoarse()
    {
        const u64 revision = m_store->revision();
        if (m_coarseRevision == revision && !m_coarse.empty()) return;
        std::vector<i32> h;
        m_store->readHeights(m_store->levels() - 2, 0, 0, kCoarseSide, kCoarseSide, h);
        m_coarse.resize(h.size());
        for (usize i = 0; i < h.size(); ++i) m_coarse[i] = static_cast<f32>(h[i]) * kTerrainHeightStep;
        m_coarseRevision = revision;
        m_coarseKey      = content::hashBytes(m_coarse.data(), m_coarse.size() * sizeof(f32), m_store->key());
    }

    void TerrainSystem::update(Scene& scene, const DVec3& camera, f32 focalPx, bool enabled, bool blocking, bool holes, const ChangedFn& changed)
    {
        const auto begin = std::chrono::steady_clock::now();
        ++m_frame;
        m_stats.uploads = 0;
        m_stats.active  = false;

        // ---- which terrain ----
        std::shared_ptr<TerrainStore> store;
        DVec3 corner{};
        if (enabled) scene.registry().each<LargeTerrainComponent, TransformComponent>([&](ecs::EntityId e, const LargeTerrainComponent& tc, const TransformComponent& t) {
            if (store || !tc.store) return;
            store         = tc.store;
            corner        = largeTerrainCorner(tc, t);
            m_entityId    = e.index + 1;
            m_castShadows = tc.castShadows;
            const MaterialAsset* m = m_assets.material(tc.terrainMaterialId);
            m_material = m ? m->tableIndex : 0;
        });
        if (store != m_store)
        {
            const bool had = m_store != nullptr;
            const f32 size = had ? m_store->worldSize() : 0.0f;
            reset();
            if (had) changed({ size * 0.5, 0.0, size * 0.5 }, size, kTerrainMaxLevels - 1);
            m_store = store;
            m_stats = {};
            if (m_store) m_store->setCacheBudget(384);
        }
        if (!m_store) return;
        if (corner.x != m_corner.x || corner.y != m_corner.y || corner.z != m_corner.z)
        {
            const f64 size = m_store->worldSize();
            const DVec3 moved = m_corner - corner;
            m_corner = corner;
            for (const DVec3& at : { DVec3{ size * 0.5, 0.0, size * 0.5 }, DVec3{ size * 0.5, 0.0, size * 0.5 } + moved }) changed(at, static_cast<f32>(size), kTerrainMaxLevels - 1);
            for (auto& [id, v] : m_views) v.valid = false;
        }
        if (!m_heights.isValid())
        {
            const auto make = [&](u32 side, DXGI_FORMAT format, const char* name) {
                TextureDesc td{};
                td.width       = side;
                td.height      = side;
                td.depthOrArraySize = kSlots;
                td.format      = format;
                td.usage       = TextureUsage::ShaderResource;
                td.name        = name;
                return m_device.createTexture(td);
            };
            m_heights = make(kTerrainSide, DXGI_FORMAT_R32_FLOAT, "Terrain.Heights");
            m_normals = make(kTerrainSide, DXGI_FORMAT_R16G16_SNORM, "Terrain.Normals");
            m_splat   = make(kTerrainSplatSide, DXGI_FORMAT_R8G8B8A8_UNORM, "Terrain.Layers");
            m_bounds  = make(kTerrainPatches, DXGI_FORMAT_R32G32_FLOAT, "Terrain.Bounds");
            for (u32 i = 0; i < kSlots; ++i) m_free.push_back(kSlots - 1 - i);
        }
        m_stats.active = true;
        m_stats.levels = m_store->levels();
        if (m_coarse.empty() || (m_store->revision() != m_coarseRevision && m_frame % 32 == 0)) updateCoarse();

        // Slots no frame in flight can still read.
        std::erase_if(m_cooling, [&](const auto& c) {
            if (m_frame - c.second <= kMaxFramesInFlight + 1 && !(blocking && m_free.empty())) return false;
            m_free.push_back(c.first);
            return true;
        });

        // ---- sculpted tiles: the new version of all of them in one frame, or the levels would not fit ----
        std::vector<u64> edited;
        u64 cursor = m_changeCursor;
        m_store->changesSince(cursor, edited);
        if (holes != m_holes)
        {
            m_holes = holes;
            for (const Slot& s : m_slots)
                if (s.tile && !s.tile->holes.empty())
                    if (const u64 key = terrainTileKey(s.level, s.x, s.z); std::ranges::find(edited, key) == edited.end()) edited.push_back(key);
        }
        if (!edited.empty())
        {
            for (const u64 key : edited)
                if (const auto it = m_loading.find(key); it != m_loading.end())
                {
                    it->second.future.wait();
                    m_loading.erase(it);  // it may hold the old samples
                }
            for (const u64 key : edited)
                if ((key >> 40) == kRayLevel)
                    for (RayTile& r : m_rays)
                        r.stale |= std::abs(r.x - static_cast<i32>(key & 0xFFFFFu)) <= 1 && std::abs(r.z - static_cast<i32>((key >> 20) & 0xFFFFFu)) <= 1;
            std::erase_if(edited, [&](u64 key) { return !m_lookup.contains(key); });
            if (edited.size() <= m_free.size())
            {
                std::sort(edited.begin(), edited.end(), std::greater<>());  // coarse levels first
                std::vector<std::shared_ptr<Ready>> ready(edited.size());
                const auto load = [&](usize b, usize e) {
                    for (usize i = b; i < e; ++i)
                        ready[i] = prepare(m_store->tile(static_cast<u32>(edited[i] >> 40), static_cast<u32>(edited[i]) & 0xFFFFFu, static_cast<u32>(edited[i] >> 20) & 0xFFFFFu), m_holes);
                };
                if (JobSystem* jobs = m_device.jobSystem()) jobs->parallelFor(edited.size(), 1, load); else load(0, edited.size());
                for (usize i = 0; i < edited.size(); ++i)
                {
                    const u32 old = m_lookup[edited[i]];
                    const u64 wanted = m_slots[old].wantedFrame;
                    m_slots[old] = {};
                    m_cooling.emplace_back(old, m_frame);
                    m_lookup.erase(edited[i]);
                    (void)place(ready[i], changed);
                    m_slots[m_lookup[edited[i]]].wantedFrame = wanted;
                    const TerrainTile& t = *ready[i]->tile;
                    const f64 size = static_cast<f64>(kTerrainQuads * kTerrainSpacing) * (1u << t.level);
                    m_vt->invalidate(t.x * size, t.z * size, (t.x + 1) * size, (t.z + 1) * size, t.level);
                }
                m_changeCursor = cursor;
            }
        }
        else m_changeCursor = cursor;

        // ---- tiles in reach of any camera ----
        m_cameras.swap(m_nextCameras);
        m_nextCameras.clear();
        m_cameras.insert(m_cameras.begin(), Camera{ camera, focalPx });
        struct Request { u32 level, x, z; f32 distance; };
        std::vector<Request> requests;
        const u32 levels = m_store->levels();
        const auto gather = [&] {
            requests.clear();
            for (const Camera& c : m_cameras)
            {
                const DVec3 local = c.position - m_corner;
                const f32 base = baseRange(c.focalPx);
                for (u32 l = levels; l-- > 0;)
                {
                    const f32 reach = l + 1 == levels ? kFar : base * static_cast<f32>(1u << l) * kShadingReach * kPrefetch;
                    const f64 size = static_cast<f64>(kTerrainQuads * kTerrainSpacing) * (1u << l);
                    const i32 n = static_cast<i32>(m_store->tilesPerSide(l));
                    const auto index = [&](f64 v) { return static_cast<i32>(std::clamp(std::floor(v / size), -1.0, static_cast<f64>(n))); };
                    for (i32 z = (std::max)(index(local.z - reach), 0); z <= (std::min)(index(local.z + reach), n - 1); ++z)
                        for (i32 x = (std::max)(index(local.x - reach), 0); x <= (std::min)(index(local.x + reach), n - 1); ++x)
                        {
                            const f32 d = tileDistance(local, l, static_cast<u32>(x), static_cast<u32>(z));
                            if (d >= reach) continue;
                            if (const u32 s = find(l, static_cast<u32>(x), static_cast<u32>(z)); s != kInvalidIndex) m_slots[s].wantedFrame = m_frame;
                            else requests.push_back({ l, static_cast<u32>(x), static_cast<u32>(z), d });
                        }
                }
            }
            const auto key = [](const Request& r) { return terrainTileKey(r.level, r.x, r.z); };  // two cameras can ask for the same tile
            std::sort(requests.begin(), requests.end(), [&](const Request& a, const Request& b) { return key(a) != key(b) ? key(a) < key(b) : a.distance < b.distance; });
            requests.erase(std::unique(requests.begin(), requests.end(), [&](const Request& a, const Request& b) { return key(a) == key(b); }), requests.end());
            std::sort(requests.begin(), requests.end(), [](const Request& a, const Request& b) { return a.level != b.level ? a.level > b.level : a.distance < b.distance; });
        };
        const auto makeRoom = [&](usize want) {
            while (m_free.size() + m_cooling.size() < want)
            {
                u32 best = kInvalidIndex;
                for (u32 i = 0; i < kSlots; ++i)
                    if (m_slots[i].tile && m_slots[i].children == 0 && m_slots[i].wantedFrame != m_frame && (best == kInvalidIndex || m_slots[i].wantedFrame < m_slots[best].wantedFrame)) best = i;
                if (best == kInvalidIndex) return;
                evict(best);
            }
        };
        gather();
        makeRoom(24);
        blocking |= m_lookup.empty();  // a scene opens with its ground

        if (blocking)
        {
            for (auto& [key, l] : m_loading) l.future.wait();
            m_loading.clear();
            for (u32 round = 0; round < levels + 2 && !requests.empty(); ++round)
            {
                // One level at a time: a level's heights tell which tiles of the next one are in reach.
                const u32 level = requests.front().level;
                std::erase_if(requests, [&](const Request& r) { return r.level != level; });
                std::vector<std::shared_ptr<Ready>> ready(requests.size());
                const auto load = [&](usize b, usize e) { for (usize i = b; i < e; ++i) ready[i] = prepare(m_store->tile(requests[i].level, requests[i].x, requests[i].z), m_holes); };
                if (JobSystem* jobs = m_device.jobSystem()) jobs->parallelFor(requests.size(), 1, load); else load(0, requests.size());
                bool placed = false;
                for (const auto& r : ready)
                    if (find(r->tile->level, r->tile->x, r->tile->z) == kInvalidIndex) placed |= place(r, changed);
                if (!placed) break;
                gather();
            }
        }
        else
        {
            std::vector<std::pair<u64, std::shared_ptr<Ready>>> done;
            for (auto& [key, l] : m_loading)
                if (l.future.wait_for(std::chrono::seconds(0)) == std::future_status::ready) done.emplace_back(key, nullptr);
            std::sort(done.begin(), done.end(), [](const auto& a, const auto& b) { return a.first > b.first; });  // coarse levels first
            for (auto& [key, unused] : done)
            {
                if (m_stats.uploads >= kUploadsPerFrame + edited.size()) break;
                const auto it = m_loading.find(key);
                const std::shared_ptr<Ready> r = it->second.future.get();
                m_loading.erase(it);
                if (find(r->tile->level, r->tile->x, r->tile->z) == kInvalidIndex) (void)place(r, changed);  // not placed (no parent, no slot): asked for again
            }
            for (const Request& r : requests)
            {
                if (m_loading.size() >= kMaxLoading) break;
                const u64 key = terrainTileKey(r.level, r.x, r.z);
                if (m_loading.contains(key) || find(r.level, r.x, r.z) != kInvalidIndex) continue;
                const auto work = [s = m_store, r, holes = m_holes] { return prepare(s->tile(r.level, r.x, r.z), holes); };
                JobSystem* jobs = m_device.jobSystem();
                Loading l;
                if (jobs) l.future = jobs->enqueue(work);
                else { std::promise<std::shared_ptr<Ready>> p; p.set_value(work()); l.future = p.get_future(); }
                m_loading.emplace(key, std::move(l));
            }
        }
        m_stats.wanted = static_cast<u32>(requests.size() + std::count_if(m_slots.begin(), m_slots.end(), [&](const Slot& s) { return s.tile && s.wantedFrame == m_frame; }));
        m_stats.resident = static_cast<u32>(m_lookup.size());
        m_stats.loading  = static_cast<u32>(m_loading.size());
        m_stats.updateMs = std::chrono::duration<f32, std::milli>(std::chrono::steady_clock::now() - begin).count();

        const u32 slot = m_device.frameSlot();
        if (m_readbackPending[slot])
        {
            const u32* c = reinterpret_cast<const u32*>(m_device.get(m_readback[slot]).mapped);
            m_stats.patchesLate   = c[5];
            m_stats.patches       = c[1] + c[5];
            m_stats.shadowPatches = c[9] + c[13];
            m_readbackPending[slot] = false;
        }
    }

    void TerrainSystem::updateVt(Scene& scene, const DVec3& camera, f32 dt, bool enabled, bool blocking, u32 poolPages, bool rivers, bool antiTiling)
    {
        waterBanks = rivers;
        const bool on = enabled && m_store && !m_lookup.empty() && find(m_store->levels() - 1, 0, 0) != kInvalidIndex && m_vt->ready();
        if (m_vtOn && !on) m_vt->reset();
        m_vtOn = on;
        if (!on) return;
        const TerrainVt::Ground ground{ m_corner, m_store->worldSize(), m_store->levels(), [this](u32 l, u32 x, u32 z) { return find(l, x, z) != kInvalidIndex; } };
        m_vt->update(scene, ground, camera, dt, blocking, poolPages, rivers, antiTiling);
    }

    // Worker: 4 m quads that never rise above the drawn surface, or rays leaving that surface would start under the mesh.
    namespace
    {
        // T26.10: a quad of the ray mesh (corners a b / c d) in quads of level 0 when a hole reaches into it. Its border stays on the edges of
        // the large quad, so that it meets its neighbours.
        bool quadWithHole(TerrainStore& store, MeshData& m, i32 tx, i32 tz, u32 qx, u32 qz, u32 a, u32 b, u32 c, u32 d, f32 cell)
        {
            const f64 tile = static_cast<f64>(cell) * 64.0, left = tx * tile + qx * static_cast<f64>(cell), low = tz * tile + qz * static_cast<f64>(cell);
            const u32 n = static_cast<u32>(cell / kTerrainSpacing);
            bool any = false;
            for (u32 j = 0; j < n && !any; ++j)
                for (u32 i = 0; i < n && !any; ++i) any = store.hole(left + (i + 0.5) * kTerrainSpacing, low + (j + 0.5) * kTerrainSpacing);
            if (!any) return false;
            const u32 first = static_cast<u32>(m.vertices.size());
            const Vertex va = m.vertices[a], vb = m.vertices[b], vc = m.vertices[c], vd = m.vertices[d];
            const auto mix = [](const auto& p, const auto& q, f32 k) { return p * (1.0f - k) + q * k; };
            for (u32 j = 0; j <= n; ++j)
                for (u32 i = 0; i <= n; ++i)
                {
                    const f32 u = static_cast<f32>(i) / static_cast<f32>(n), v = static_cast<f32>(j) / static_cast<f32>(n);
                    Vertex o = va;
                    o.position = mix(mix(va.position, vb.position, u), mix(vc.position, vd.position, u), v);
                    o.normal   = mix(mix(va.normal, vb.normal, u), mix(vc.normal, vd.normal, u), v).normalized();
                    for (i32 k = 0; k < 4; ++k) (&o.tangent.x)[k] = std::lerp(std::lerp((&va.tangent.x)[k], (&vb.tangent.x)[k], u), std::lerp((&vc.tangent.x)[k], (&vd.tangent.x)[k], u), v);
                    if (i > 0 && j > 0 && i < n && j < n) o.position.y = store.height(left + i * static_cast<f64>(kTerrainSpacing), low + j * static_cast<f64>(kTerrainSpacing)) - 0.05f;
                    m.vertices.push_back(o);
                }
            for (u32 j = 0; j < n; ++j)
                for (u32 i = 0; i < n; ++i)
                {
                    const f64 px = left + i * static_cast<f64>(kTerrainSpacing), pz = low + j * static_cast<f64>(kTerrainSpacing);
                    const u32 e = first + j * (n + 1) + i, f = e + 1, g = e + n + 1, h = g + 1;
                    if (!store.hole(px + kTerrainSpacing * (2.0 / 3.0), pz + kTerrainSpacing / 3.0)) for (const u32 k : { e, h, f }) m.indices.push_back(k);
                    if (!store.hole(px + kTerrainSpacing / 3.0, pz + kTerrainSpacing * (2.0 / 3.0))) for (const u32 k : { e, g, h }) m.indices.push_back(k);
                }
            return true;
        }
    }

    std::shared_ptr<MeshData> TerrainSystem::buildRayMesh(TerrainStore& store, i32 tx, i32 tz, bool holes)
    {
        constexpr i32 kStep = static_cast<i32>(kTerrainQuads / kRayQuads), kVerts = static_cast<i32>(kRayQuads) + 1;
        constexpr i32 kFine = static_cast<i32>(kTerrainQuads) + 2 * kStep + 1;  // one quad more on every side: the meshes meet exactly
        constexpr i32 kGrid = kVerts + 2;
        std::vector<i32> fine;
        store.readHeights(kRayLevel, tx * static_cast<i32>(kTerrainQuads) - kStep, tz * static_cast<i32>(kTerrainQuads) - kStep, kFine, kFine, fine);
        const auto h = [&](i32 x, i32 z) { return static_cast<f32>(fine[static_cast<usize>(z) * kFine + x]) * kTerrainHeightStep; };
        std::vector<f32> drop(static_cast<usize>(kGrid) * kGrid, 0.0f);
        for (i32 qz = 0; qz + 1 < kGrid; ++qz)
            for (i32 qx = 0; qx + 1 < kGrid; ++qx)
            {
                const f32 a = h(qx * kStep, qz * kStep), b = h((qx + 1) * kStep, qz * kStep), c = h(qx * kStep, (qz + 1) * kStep), d = h((qx + 1) * kStep, (qz + 1) * kStep);
                f32 above[2]{};
                for (i32 j = 0; j <= kStep; ++j)
                    for (i32 i = 0; i <= kStep; ++i)
                    {
                        const f32 u = static_cast<f32>(i) / kStep, v = static_cast<f32>(j) / kStep, y = h(qx * kStep + i, qz * kStep + j);
                        if (u >= v) above[0] = (std::max)(above[0], a + (b - a) * u + (d - b) * v - y);  // triangle a, b, d
                        if (v >= u) above[1] = (std::max)(above[1], a + (c - a) * v + (d - c) * u - y);  // triangle a, d, c
                    }
                const auto raise = [&](i32 x, i32 z, f32 e) { f32& o = drop[static_cast<usize>(z) * kGrid + x]; o = (std::max)(o, e); };
                raise(qx, qz, (std::max)(above[0], above[1]));
                raise(qx + 1, qz + 1, (std::max)(above[0], above[1]));
                raise(qx + 1, qz, above[0]);
                raise(qx, qz + 1, above[1]);
            }

        const TerrainTilePtr tile = store.tile(kRayLevel, static_cast<u32>(tx), static_cast<u32>(tz));
        auto out = std::make_shared<MeshData>();
        out->rayOnly = true;
        out->vertices.resize(static_cast<usize>(kVerts) * kVerts);
        const f32 cell = kTerrainSpacing * static_cast<f32>(kStep << kRayLevel);
        for (i32 z = 0; z < kVerts; ++z)
            for (i32 x = 0; x < kVerts; ++x)
            {
                Vertex& v = out->vertices[static_cast<usize>(z) * kVerts + x];
                const i32 fx = (x + 1) * kStep, fz = (z + 1) * kStep;
                v.position = Vec3(x * cell, h(fx, fz) - drop[static_cast<usize>(z + 1) * kGrid + x + 1] - 0.05f, z * cell);
                v.normal   = Vec3(h(fx - kStep, fz) - h(fx + kStep, fz), 2.0f * cell, h(fx, fz - kStep) - h(fx, fz + kStep)).normalized();
                const u32 s = tile->splat[static_cast<usize>(z * kStep / 2 + 1) * kTerrainSplatSide + static_cast<usize>(x * kStep / 2 + 1)];
                v.tangent  = Vec4(static_cast<f32>(s & 255u), static_cast<f32>((s >> 8) & 255u), static_cast<f32>((s >> 16) & 255u), static_cast<f32>(s >> 24)) * (1.0f / 255.0f);  // layer weights (kInstanceTerrain)
                v.uv       = {};
            }
        const bool carve = holes && !tile->holes.empty();  // distances to the next hole: most quads need no closer look
        out->indices.reserve(static_cast<usize>(kRayQuads) * kRayQuads * 6);
        for (u32 z = 0; z < kRayQuads; ++z)
            for (u32 x = 0; x < kRayQuads; ++x)
            {
                const u32 a = z * kVerts + x, b = a + 1, c = a + kVerts, d = c + 1;
                if (carve && tile->holes[usize{ z * kStep + kStep / 2 + 1 } * kTerrainSide + x * kStep + kStep / 2 + 1] > -static_cast<i32>(0.75f * cell / kTerrainHoleStep) && quadWithHole(store, *out, tx, tz, x, z, a, b, c, d, cell)) continue;
                for (const u32 i : { a, d, b, a, c, d }) out->indices.push_back(i);
            }
        return out;
    }

    void TerrainSystem::updateRays(const DVec3& camera, bool blocking)
    {
        if (!m_store) return;
        const DVec3 local = camera - m_corner;
        const f64 size = static_cast<f64>(kTerrainQuads * kTerrainSpacing) * (1u << kRayLevel);
        const i32 n = static_cast<i32>(m_store->tilesPerSide(kRayLevel));
        const i32 cx = static_cast<i32>(std::floor(std::clamp(local.x / size, -100.0, n + 100.0))), cz = static_cast<i32>(std::floor(std::clamp(local.z / size, -100.0, n + 100.0)));
        JobSystem* jobs = blocking ? nullptr : m_device.jobSystem();
        u32 updates = 0;
        for (i32 dz = -(kRaySide / 2); dz <= kRaySide / 2; ++dz)
            for (i32 dx = -(kRaySide / 2); dx <= kRaySide / 2; ++dx)
            {
                const i32 x = cx + dx, z = cz + dz;
                if (x < 0 || z < 0 || x >= n || z >= n) continue;
                RayTile& r = m_rays[static_cast<usize>((z % kRaySide) * kRaySide + x % kRaySide)];
                if (!r.next.valid())
                {
                    if (r.x == x && r.z == z && !r.stale) continue;
                    r.stale = false;
                    r.nextX = x;
                    r.nextZ = z;
                    if (jobs) r.next = jobs->enqueue([s = m_store, x, z, holes = m_holes] { return buildRayMesh(*s, x, z, holes); });
                    else
                    {
                        std::promise<std::shared_ptr<MeshData>> p;
                        p.set_value(buildRayMesh(*m_store, x, z, m_holes));
                        r.next = p.get_future();
                    }
                }
                if (!blocking && (updates >= 2 || r.next.wait_for(std::chrono::seconds(0)) != std::future_status::ready)) continue;
                const std::shared_ptr<MeshData> mesh = r.next.get();
                if (r.mesh) (void)m_assets.updateMesh(r.mesh, std::move(*mesh));
                else
                {
                    const usize i = static_cast<usize>(&r - m_rays.data());
                    r.mesh = m_assets.addMesh(std::format("generated://terrain/rays/{}", i), std::format("Terrain Rays {}", i), std::move(*mesh), false);
                    r.usableFrame = m_frame + 1;
                }
                r.x = r.nextX;
                r.z = r.nextZ;
                ++updates;
            }
    }

    std::vector<TerrainSystem::RayMesh> TerrainSystem::rayMeshes(const DVec3& renderOrigin) const
    {
        std::vector<RayMesh> out;
        if (!m_store) return out;
        const f64 size = static_cast<f64>(kTerrainQuads * kTerrainSpacing) * (1u << kRayLevel);
        for (const RayTile& r : m_rays)
            if (r.mesh && r.x >= 0 && m_frame >= r.usableFrame) out.push_back({ r.mesh, (m_corner - renderOrigin + DVec3{ r.x * size, 0.0, r.z * size }).toFloat() });
        return out;
    }

    TerrainFrame TerrainSystem::beginView(u32 viewportId, const DVec3& camera, const DVec3& renderOrigin, f32 focalPx, const Vec4 planes[6], bool cut, f32 dt, u32 deformSrv)
    {
        TerrainFrame f{};
        if (!m_store || m_lookup.empty()) return f;
        const u32 levels = m_store->levels();
        if (find(levels - 1, 0, 0) == kInvalidIndex) return f;  // the first tile is still on its way
        m_nextCameras.push_back({ camera, focalPx });
        f.active   = true;
        f.viewport = viewportId;

        const DVec3 local = camera - m_corner;
        const Vec3 corner = (m_corner - renderOrigin).toFloat();
        const f32 base = baseRange(focalPx);
        ViewState& vs = m_views[viewportId];
        if (!vs.bits.isValid())
        {
            BufferDesc bd{};
            bd.size  = kSlots * kTerrainPatches * kTerrainPatches / 8;
            bd.usage = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess;
            bd.name  = "Terrain.VisibilityBits";
            vs.bits = m_device.createBuffer(bd);
        }

        GpuTerrainView v{};
        f32 geometry[kTerrainMaxLevels]{};
        for (u32 l = levels; l-- > 0;)
        {
            const f32 range = base * static_cast<f32>(1u << l), full = range * kShadingReach;
            if (l + 1 == levels)
            {
                vs.reach[l] = geometry[l] = kFar;
                v.range[l] = Vec4(kFar, kFar, 0.0f, kFar);
                continue;
            }
            // No further than the nearest tile that is missing.
            f32 target = full;
            const f64 size = static_cast<f64>(kTerrainQuads * kTerrainSpacing) * (1u << l);
            const i32 n = static_cast<i32>(m_store->tilesPerSide(l));
            const auto index = [&](f64 p) { return static_cast<i32>(std::clamp(std::floor(p / size), -1.0, static_cast<f64>(n))); };
            for (i32 z = (std::max)(index(local.z - full), 0); z <= (std::min)(index(local.z + full), n - 1); ++z)
                for (i32 x = (std::max)(index(local.x - full), 0); x <= (std::min)(index(local.x + full), n - 1); ++x)
                    if (find(l, static_cast<u32>(x), static_cast<u32>(z)) == kInvalidIndex) target = (std::min)(target, tileDistance(local, l, static_cast<u32>(x), static_cast<u32>(z)) * 0.999f);
            f32& reach = vs.reach[l];
            reach = cut || !vs.valid ? target : (std::min)(target, reach + full * dt / kRefineSeconds);
            f32 g = (std::min)({ range, reach, geometry[l + 1] * 0.55f });
            if (g < 40.0f * static_cast<f32>(1u << l)) g = 0.0f;  // too short to slide a whole patch
            geometry[l] = g;
            const f32 start = g * kMorphStart, end = g * 0.999f;
            v.range[l] = Vec4(g, start, g > 0.0f ? 1.0f / (end - start) : 0.0f, reach);
            if (viewportId == 0 && vs.valid && !cut) m_stats.shortest = (std::min)(m_stats.shortest, reach / full);
        }
        if (viewportId == 0) m_stats.reach = geometry[0];
        vs.valid = true;

        std::array<GpuTerrainSlot, kSlots> slots{};
        std::array<u32, kTerrainMaxLevels * 256> pages{};
        std::vector<u32> seen, all;
        for (u32 i = 0; i < kSlots; ++i)
        {
            const Slot& s = m_slots[i];
            if (!s.tile) { slots[i].level = 255u; continue; }
            GpuTerrainSlot& g = slots[i];
            g.tile[0]  = static_cast<i32>(s.x);
            g.tile[1]  = static_cast<i32>(s.z);
            g.level    = s.level;
            g.parent   = find(s.level + 1, s.x / 2, s.z / 2);
            g.children = s.children;
            g.minY     = static_cast<f32>(s.minY) * kTerrainHeightStep;
            g.maxY     = static_cast<f32>(s.maxY) * kTerrainHeightStep;
            g.used     = m_holes && !s.tile->holes.empty() ? 3u : 1u;  // T26.10: bit 1: has holes
            pages[s.level * 256 + (s.z & 15) * 16 + (s.x & 15)] = i | (s.x << 8) | (s.z << 16) | 0x80000000u;

            const f64 size = static_cast<f64>(kTerrainQuads * kTerrainSpacing) * (1u << s.level);
            const f64 dx = (std::max)({ s.x * size - local.x, local.x - (s.x + 1) * size, 0.0 }), dz = (std::max)({ s.z * size - local.z, local.z - (s.z + 1) * size, 0.0 });
            if (std::sqrt(dx * dx + dz * dz) >= geometry[s.level]) continue;
            all.push_back(i);
            f32 lo = g.minY, hi = g.maxY;
            if (g.parent != kInvalidIndex)
            {
                const i32* q = m_slots[g.parent].quadrant[(s.z & 1) * 2 + (s.x & 1)];
                lo = (std::min)(lo, static_cast<f32>(q[0]) * kTerrainHeightStep);
                hi = (std::max)(hi, static_cast<f32>(q[1]) * kTerrainHeightStep);
            }
            const f32 half = static_cast<f32>(size * 0.5);
            const Vec3 c = corner + Vec3(static_cast<f32>(s.x * size) + half, 0.5f * (lo + hi), static_cast<f32>(s.z * size) + half), e{ half, 0.5f * (hi - lo) + 0.1f, half };
            bool inside = true;
            for (u32 p = 0; p < 6 && inside; ++p)
                inside = planes[p].x * c.x + planes[p].y * c.y + planes[p].z * c.z + planes[p].w >= -(std::abs(planes[p].x) * e.x + std::abs(planes[p].y) * e.y + std::abs(planes[p].z) * e.z);
            if (inside) seen.push_back(i);
        }
        // Near tiles first: early-Z.
        const auto nearer = [&](u32 a, u32 b) { return m_slots[a].level < m_slots[b].level; };
        std::stable_sort(seen.begin(), seen.end(), nearer);

        v.corner     = corner;
        v.levels     = levels;
        v.material   = m_material;
        v.entityId   = m_entityId;
        v.slotSrv    = f.slotSrv = m_device.uploadFrameStructured(slots.data(), kSlots);
        v.pageSrv    = m_device.uploadFrameStructured(pages.data(), static_cast<u32>(pages.size()));
        v.heightSrv  = m_device.get(m_heights).srv;
        v.normalSrv  = m_device.get(m_normals).srv;
        v.splatSrv   = m_device.get(m_splat).srv;
        v.boundsSrv  = m_device.get(m_bounds).srv;
        v.shadowDrop = 0.12f;
        v.deformSrv  = deformSrv;
        v.holes      = m_holes && m_store->anyHoles() ? 1u : 0u;
        f.viewSrv      = m_device.uploadFrameStructured(&v, 1);
        f.candidates   = static_cast<u32>(seen.size());
        f.candidateSrv = m_device.uploadFrameStructured(seen.data(), f.candidates);
        f.allCount     = static_cast<u32>(all.size());
        f.allSrv       = m_device.uploadFrameStructured(all.data(), f.allCount);
        return f;
    }

    TerrainSystem::DrawOutputs TerrainSystem::addDrawPasses(RenderGraph& graph, const WorldViewCB& cb, const TerrainFrame& f, std::span<const u8> cull, u32 phase,
                                                            RGTexture vis, RGTexture depth, RGTexture hzb, RGBuffer bits, u32 width, u32 height, bool primary, std::span<const RGTexture> alsoRead)
    {
        if (phase == 1) bits = graph.importBuffer(m_views[f.viewport].bits);
        struct CullData { RGTexture hzb; RGBuffer list, args, bits; };
        const CullData& c = graph.addPass<CullData>(phase == 2 ? "Terrain Culling (Phase 2)" : "Terrain Culling", RGQueue::Graphics,
            [&](RGBuilder& b, CullData& d) { b.computePass();
                if (hzb.isValid()) d.hzb = b.read(hzb);
                if (bits.isValid()) d.bits = b.write(bits, RGAccess::UnorderedAccess);
                d.list = b.write(b.createBuffer("Terrain.List", { u64{ kListCapacity + 1 } * 4, 0 }), RGAccess::UnorderedAccess);
                d.args = b.write(b.createBuffer("Terrain.Args", { 16, 0 }), RGAccess::UnorderedAccess);
            },
            [this, cb, planes = std::vector<u8>(cull.begin(), cull.end()), phase, srv = f.candidateSrv, count = f.candidates](const CullData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_args);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[3] = { ctx.uav(d.args), 1, 0 };
                cmd.setPushConstants(a, 3);
                cmd.dispatch(1);
                cmd.uavBarrier(ctx.buffer(d.args).resource.Get());
                cmd.setPipeline(m_cull);
                if (!cmd.hasValidPipeline() || count == 0) return;
                cmd.setPassConstants(cmd.uploadTransient(planes.data(), planes.size(), 256).gpu);
                const u32 p[12] = { srv, count, ctx.uav(d.list), 0, kListCapacity, ctx.uav(d.args), 4, phase, d.bits.isValid() ? ctx.uav(d.bits) : kInvalidIndex,
                                    d.hzb.isValid() ? ctx.srv(d.hzb) : kInvalidIndex, d.hzb.isValid() ? ctx.texture(d.hzb).desc.mipLevels : 1u, 0 };
                cmd.setPushConstants(p, 12);
                cmd.dispatch(kTerrainPatches * kTerrainPatches / 64, count);
            });

        BufferHandle readback{};
        if (primary)
        {
            const u32 slot = m_device.frameSlot();
            if (!m_readback[slot].isValid())
            {
                BufferDesc bd{};
                bd.size   = 64;
                bd.usage  = BufferUsage::None;
                bd.memory = MemoryType::Readback;
                bd.name   = "Terrain.StatsReadback";
                m_readback[slot] = m_device.createBuffer(bd);
                std::memset(m_device.get(m_readback[slot]).mapped, 0, 64);
            }
            readback = m_readback[slot];
            m_readbackPending[slot] = true;
        }
        struct DrawData { RGTexture vis, depth; RGBuffer list, args; };
        const DrawData& r = graph.addPass<DrawData>(phase == 2 ? "Terrain (Phase 2)" : "Terrain", RGQueue::Graphics,
            [&](RGBuilder& b, DrawData& d) {
                for (RGTexture t : alsoRead) b.read(t);
                d.vis   = b.write(vis, RGAccess::RenderTarget);
                d.depth = b.write(depth, RGAccess::DepthWrite);
                d.list  = b.read(c.list);
                d.args  = b.read(c.args, RGAccess::IndirectArgs);
            },
            [this, cb, width, height](const DrawData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                const D3D12_CPU_DESCRIPTOR_HANDLE rtv = ctx.rtv(d.vis);
                const D3D12_CPU_DESCRIPTOR_HANDLE dsv = ctx.dsv(d.depth);
                cmd.setRenderTargets({ &rtv, 1 }, &dsv);
                cmd.setViewportAndScissor(width, height);
                cmd.setPipeline(m_draw);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[2] = { ctx.srv(d.list), 0 };
                cmd.setPushConstants(a, 2);
                cmd.executeIndirect(ctx.device().dispatchMeshIndirectSignature(), 1, ctx.buffer(d.args), 0, nullptr, 0);
            });
        if (readback.isValid()) addReadback(graph, c.args, phase == 2 ? 16 : 0, 16);
        return { r.vis, r.depth, c.bits };
    }

    void TerrainSystem::addReadback(RenderGraph& graph, RGBuffer args, u64 offset, u64 bytes)
    {
        struct Data { RGBuffer src; };
        graph.addPass<Data>("Terrain Stats", RGQueue::Graphics,
            [&](RGBuilder& b, Data& d) {
                d.src = b.read(args, RGAccess::CopySource);
                b.sideEffect();
            },
            [this, dst = m_readback[m_device.frameSlot()], offset, bytes](const Data& d, RGContext& ctx) {
                ctx.cmd.flushBarriers();
                ctx.cmd.native()->CopyBufferRegion(m_device.get(dst).resource.Get(), offset, ctx.buffer(d.src).resource.Get(), 0, bytes);
            });
    }

    TerrainSystem::Patches TerrainSystem::addListPass(RenderGraph& graph, const WorldViewCB& cb, const TerrainFrame& f, std::span<const u8> cull, u32 firstView, u32 views, const char* name)
    {
        struct Data { RGBuffer list, args; };
        const Data& c = graph.addPass<Data>(name, RGQueue::Graphics,
            [&](RGBuilder& b, Data& d) { b.computePass();
                d.list = b.write(b.createBuffer("Terrain.DrawList", { u64{ kListCapacity } * views * 4, 0 }), RGAccess::UnorderedAccess);
                d.args = b.write(b.createBuffer("Terrain.DrawArgs", { u64{ kDrawArgsStride } * views, 0 }), RGAccess::UnorderedAccess);
            },
            [this, cb, planes = std::vector<u8>(cull.begin(), cull.end()), f, firstView, views](const Data& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_args);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[3] = { ctx.uav(d.args), views, 1 };
                cmd.setPushConstants(a, 3);
                cmd.dispatch(1);
                cmd.uavBarrier(ctx.buffer(d.args).resource.Get());
                cmd.setPipeline(m_cull);
                if (!cmd.hasValidPipeline()) return;
                cmd.setPassConstants(cmd.uploadTransient(planes.data(), planes.size(), 256).gpu);
                for (u32 v = 0; v < views; ++v)
                {
                    const u32 count = firstView + v == 0 ? f.candidates : f.allCount;
                    if (count == 0) continue;
                    const u32 p[12] = { firstView + v == 0 ? f.candidateSrv : f.allSrv, count, ctx.uav(d.list), v * kListCapacity, kListCapacity, ctx.uav(d.args), v * kDrawArgsStride + 8, 0,
                                        kInvalidIndex, kInvalidIndex, 1, (firstView + v) * 6 };
                    cmd.setPushConstants(p, 12);
                    cmd.dispatch(kTerrainPatches * kTerrainPatches / 64, count);
                }
            });
        return { c.list, c.args };
    }

    void TerrainSystem::drawCascade(RGContext& ctx, const Patches& p, u32 cascade)
    {
        CommandList& cmd = ctx.cmd;
        cmd.setPipeline(m_cascade);
        if (!cmd.hasValidPipeline()) return;
        const u32 a[2] = { ctx.srv(p.list), kListCapacity };
        cmd.setPushConstants(a, 2);
        cmd.setPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        cmd.executeIndirect(ctx.device().drawIndirectSignature(), 1, ctx.buffer(p.args), u64{ cascade } * kDrawArgsStride, nullptr, 0);
    }

    void TerrainSystem::drawForward(RGContext& ctx, const Patches& p, bool sss)
    {
        CommandList& cmd = ctx.cmd;
        cmd.setPipeline(sss ? m_forwardSss : m_forward);
        if (!cmd.hasValidPipeline()) return;
        const u32 a[1] = { ctx.srv(p.list) };
        cmd.setPushConstants(a, 1);
        cmd.setPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        cmd.executeIndirect(ctx.device().drawIndirectSignature(), 1, ctx.buffer(p.args), 0, nullptr, 0);
    }

    TerrainSystem::ShadowPass TerrainSystem::addShadowCullPass(RenderGraph& graph, const WorldViewCB& cb, RGBuffer dirty, RGBuffer counters, RGBuffer table, u32 maxDirty)
    {
        if (!m_castShadows) return {};
        struct Data { RGBuffer dirty, counters, pairs, dispatch, list, args; };
        const Data& t = graph.addPass<Data>("Terrain Shadow Tiles", RGQueue::Graphics,
            [&](RGBuilder& b, Data& d) { b.computePass();
                d.dirty    = b.read(dirty);
                d.counters = b.read(counters);
                b.read(table);
                d.pairs    = b.write(b.createBuffer("Terrain.ShadowPairs", { u64{ kShadowTilePairs } * 8, 0 }), RGAccess::UnorderedAccess);
                d.dispatch = b.write(b.createBuffer("Terrain.ShadowDispatch", { 12, 0 }), RGAccess::UnorderedAccess);
                d.args     = b.write(b.createBuffer("Terrain.ShadowArgs", { 32, 0 }), RGAccess::UnorderedAccess);
            },
            [this, cb, maxDirty](const Data& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_args);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[3] = { ctx.uav(d.args), 2, 0 }, g[3] = { ctx.uav(d.dispatch), 1, 2 };
                cmd.setPushConstants(a, 3);
                cmd.dispatch(1);
                cmd.setPushConstants(g, 3);
                cmd.dispatch(1);
                cmd.uavBarrier(ctx.buffer(d.dispatch).resource.Get());
                cmd.setPipeline(m_shadowTiles);
                if (!cmd.hasValidPipeline()) return;
                const u32 p[5] = { ctx.srv(d.dirty), ctx.srv(d.counters), ctx.uav(d.pairs), ctx.uav(d.dispatch), kShadowTilePairs };
                cmd.setPushConstants(p, 5);
                cmd.dispatch(maxDirty);
            });
        const Data& s = graph.addPass<Data>("Terrain Shadow Patches", RGQueue::Graphics,
            [&](RGBuilder& b, Data& d) { b.computePass();
                d.pairs    = b.read(t.pairs);
                d.dispatch = b.read(t.dispatch, RGAccess::IndirectArgs);
                d.list     = b.write(b.createBuffer("Terrain.ShadowList", { u64{ kListCapacity } * 2 * 8, 0 }), RGAccess::UnorderedAccess);
                d.args     = b.write(t.args, RGAccess::UnorderedAccess);
            },
            [this, cb](const Data& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_shadowPatches);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 p[4] = { ctx.srv(d.pairs), ctx.uav(d.list), ctx.uav(d.args), kListCapacity };
                cmd.setPushConstants(p, 4);
                cmd.executeIndirect(ctx.device().dispatchIndirectSignature(), 1, ctx.buffer(d.dispatch), 0, nullptr, 0);
            });
        if (m_readbackPending[m_device.frameSlot()]) addReadback(graph, s.args, 32, 32);
        return { s.list, s.args };
    }

    void TerrainSystem::drawShadows(RGContext& ctx, const ShadowPass& s, RGBuffer table, u32 half)
    {
        CommandList& cmd = ctx.cmd;
        cmd.setPipeline(m_shadowDraw);
        if (!cmd.hasValidPipeline()) return;
        const u32 a[3] = { ctx.srv(s.list), half * kListCapacity, ctx.srv(table) };
        cmd.setPushConstants(a, 3);
        cmd.executeIndirect(ctx.device().dispatchMeshIndirectSignature(), 1, ctx.buffer(s.args), u64{ half } * 16, nullptr, 0);
    }
}
