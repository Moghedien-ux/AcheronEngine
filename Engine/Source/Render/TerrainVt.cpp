#include "TerrainVt.h"
#include <Acheron/World/LargeTerrain.h>
#include <Acheron/Content/TextureCooker.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Gfx/CommandList.h>
#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Gfx/PipelineCache.h>
#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>

namespace acheron::render::detail
{
    using namespace gfx;
    using namespace world;

    namespace
    {
        constexpr u32 kLayerSide = 512, kLayers = 20, kLayerMips = 10;
        constexpr u32 kBakesPerFrame  = 20;     // pages
        constexpr u32 kBakesBlocking  = 128;
        constexpr u32 kPinnedLevels   = 4;      // the coarsest levels always stay: 85 pages
        constexpr f32 kFadeSeconds    = 0.30f;
        constexpr u32 kDecalStill     = 20;     // frames without a change before a decal moves into the pages
        constexpr u32 kMaxRoadPieces  = 8192, kMaxPageDecals = 32;

        struct GpuLevel { Vec2 corner; f32 invPage; u32 wrap; };
        struct GpuView          // == TerrainVtView (TerrainVt.hlsli)
        {
            u32 tableSrv, albedoSrv, surfaceSrv, levels;
            Vec2 lo, hi;
            f32 invTexel, lodBias, pad[2];
            GpuLevel level[TerrainVt::kLevels];
        };
        static_assert(sizeof(GpuView) == 48 + 16 * TerrainVt::kLevels);
        struct GpuJob           // == VtJob (TerrainVt.hlsl)
        {
            Vec2 base, local;
            f32 size, height;
            u32 slot, terrainLevel;
            u32 firstRoad, roads, firstDecal, decals;
            u32 pad[4];
        };
        static_assert(sizeof(GpuJob) == 64);
        struct GpuRoad          // == VtRoad
        {
            Vec2 a, b;
            f32 halfA, halfB, alongA, alongB;
            u32 type;
            f32 edge, opacity;
            u32 road;
        };
        static_assert(sizeof(GpuRoad) == 48);
        struct GpuPageDecal { Vec4 sphere, toLocal[3], colour, emissive, params; };  // == Decal (WorldShared.hlsli)
        static_assert(sizeof(GpuPageDecal) == 112);

        // Terrain level whose samples suit a page: about one pixel per sample where the page is used.
        constexpr u32 tileLevelFor(u32 level, u32 tileLevels) { return (std::min)(level > 6 ? level - 6 : 0u, tileLevels - 1); }

        f32 wrapped(f64 v) { return static_cast<f32>(v - 4096.0 * std::floor(v / 4096.0)); }
    }

    TerrainVt::TerrainVt(GfxDevice& device, content::AssetDatabase& assets) : m_device(device), m_assets(assets)
    {
        PipelineCache& pc = device.pipelines();
        m_scanPso     = pc.createCompute({ "TerrainVt.Scan", { "World/TerrainVtScan.hlsl", "VtScanCS", "cs_6_6" } });
        m_layerPso    = pc.createCompute({ "TerrainVt.Layers", { "World/TerrainVt.hlsl", "VtLayerCS", "cs_6_6" } });
        m_layerMipPso = pc.createCompute({ "TerrainVt.LayerMips", { "World/TerrainVt.hlsl", "VtLayerMipCS", "cs_6_6" } });
        m_bakePso     = pc.createCompute({ "TerrainVt.Bake", { "World/TerrainVt.hlsl", "VtBakeCS", "cs_6_6" } });
        m_clearPso    = pc.createCompute({ "TerrainVt.Clear", { "World/TerrainVt.hlsl", "VtClearCS", "cs_6_6" } });
    }

    TerrainVt::~TerrainVt()
    {
        for (gfx::TextureHandle t : { m_layerColour, m_layerRelief, m_albedo, m_surface }) if (t.isValid()) m_device.destroy(t);
        if (m_table.isValid()) m_device.destroy(m_table);
        for (BufferHandle b : m_readback) if (b.isValid()) m_device.destroy(b);
        for (PipelineHandle p : { m_scanPso, m_layerPso, m_layerMipPso, m_bakePso, m_clearPso }) if (p.isValid()) m_device.pipelines().destroy(p);
    }

    bool TerrainVt::ready() const
    {
        for (PipelineHandle p : { m_layerPso, m_layerMipPso, m_bakePso, m_clearPso })
            if (!p.isValid() || !m_device.pipelines().get(p)) return false;
        return true;
    }

    void TerrainVt::reset()
    {
        m_active = false;
        ++m_generation;
        for (u32 i = 0; i < m_pages.size(); ++i) if (m_pages[i].level != kInvalidIndex) release(i);
        m_bakes.clear();
        m_roads.clear();
        m_decals.clear();
        m_levels = 0;
        m_tableDirty = true;
        m_stats = {};
    }

    void TerrainVt::createPool(u32 pages)
    {
        reset();
        for (gfx::TextureHandle* t : { &m_albedo, &m_surface }) if (t->isValid()) { m_device.destroy(*t); *t = {}; }
        TextureDesc td{};
        td.width            = kPageTexels;
        td.height           = kPageTexels;
        td.depthOrArraySize = pages;
        td.mipLevels        = 2;
        td.usage            = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess;
        td.format           = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.name             = "TerrainVt.Albedo";
        m_albedo = m_device.createTexture(td);
        td.format = DXGI_FORMAT_R10G10B10A2_UNORM;
        td.name   = "TerrainVt.Surface";
        m_surface = m_device.createTexture(td);
        m_pages.assign(pages, {});
        m_free.clear();
        for (u32 i = 0; i < pages; ++i) m_free.push_back(pages - 1 - i);
        m_at.assign(usize{ kLevels } * kCells, kInvalidIndex);
        m_entries.assign(usize{ kLevels } * kCells, 0u);
        if (m_table.isValid()) return;

        td.width = td.height = kLayerSide;
        td.depthOrArraySize  = kLayers;
        td.mipLevels         = kLayerMips;
        td.format            = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.name              = "TerrainVt.LayerColour";
        m_layerColour = m_device.createTexture(td);
        td.name = "TerrainVt.LayerRelief";
        m_layerRelief = m_device.createTexture(td);
        BufferDesc bd{};
        bd.size   = m_entries.size() * 4;
        bd.stride = 4;
        bd.name   = "TerrainVt.PageTable";
        m_table = m_device.createBuffer(bd);
        for (BufferHandle& b : m_readback)
        {
            BufferDesc rd{};
            rd.size   = m_entries.size() / 8;
            rd.usage  = BufferUsage::None;
            rd.memory = MemoryType::Readback;
            rd.name   = "TerrainVt.WantedReadback";
            b = m_device.createBuffer(rd);
        }
    }

    bool TerrainVt::inWindow(u32 level, i32 x, i32 z) const
    {
        const i32 dx = x - m_origin[level * 2], dz = z - m_origin[level * 2 + 1], n = pagesPerSide(level);
        return dx >= 0 && dz >= 0 && dx < static_cast<i32>(kWindow) && dz < static_cast<i32>(kWindow) && x >= 0 && z >= 0 && x < n && z < n;
    }

    u32 TerrainVt::pageAt(u32 level, i32 x, i32 z) const
    {
        const u32 s = m_at[cell(level, x, z)];
        return s != kInvalidIndex && m_pages[s].x == x && m_pages[s].z == z ? s : kInvalidIndex;
    }

    void TerrainVt::release(u32 slot)
    {
        Page& p = m_pages[slot];
        u32& at = m_at[cell(p.level, p.x, p.z)];
        if (at == slot) at = kInvalidIndex;
        p = {};
        m_free.push_back(slot);
        m_tableDirty = true;
    }

    u32 TerrainVt::takeSlot()
    {
        if (m_free.empty())
        {
            u32 best = kInvalidIndex;
            for (u32 i = 0; i < m_pages.size(); ++i)
            {
                const Page& p = m_pages[i];
                if (p.level + kPinnedLevels >= m_levels || p.wanted + 8 > m_frame) continue;
                if (best == kInvalidIndex || p.wanted < m_pages[best].wanted || (p.wanted == m_pages[best].wanted && p.level < m_pages[best].level)) best = i;
            }
            if (best == kInvalidIndex) return kInvalidIndex;
            release(best);
            ++m_stats.evicted;
        }
        const u32 s = m_free.back();
        m_free.pop_back();
        return s;
    }

    void TerrainVt::invalidate(f64 x0, f64 z0, f64 x1, f64 z1, u32 tileLevel)
    {
        for (Page& p : m_pages)
        {
            if (p.level == kInvalidIndex || (tileLevel != kInvalidIndex && tileLevelFor(p.level, m_tileLevels) != tileLevel)) continue;
            const f64 size = pageSize(p.level), margin = size * kBorder / kInner;
            p.stale |= p.x * size - margin < x1 && (p.x + 1) * size + margin > x0 && p.z * size - margin < z1 && (p.z + 1) * size + margin > z0;
        }
    }

    void TerrainVt::tileArrived(u32 level, u32 x, u32 z)
    {
        const f64 size = static_cast<f64>(content::kTerrainQuads * content::kTerrainSpacing) * (1u << level);
        for (Page& p : m_pages)
        {
            if (p.level == kInvalidIndex || !p.coarse || tileLevelFor(p.level, m_tileLevels) != level) continue;
            const f64 at = pageSize(p.level);
            p.stale |= static_cast<u32>((p.x + 0.5) * at / size) == x && static_cast<u32>((p.z + 0.5) * at / size) == z;
        }
    }

    bool TerrainVt::holdsDecal(u32 entity) const
    {
        const auto it = m_decals.find(entity);
        return m_active && it != m_decals.end() && it->second.settled;
    }

    // A road runs through the positions of its child entities (Catmull-Rom); their x scale widens it.
    void TerrainVt::roadCurve(const std::vector<Vec4>& knots, bool closed, f32 step, std::vector<Vec4>& points)
    {
        const i32 n = static_cast<i32>(knots.size()), spans = closed ? n : n - 1;
        const auto knot = [&](i32 i) { return closed ? knots[static_cast<usize>((i % n + n) % n)] : knots[static_cast<usize>(std::clamp(i, 0, n - 1))]; };
        f32 along = 0.0f;
        for (i32 s = 0; s < spans; ++s)
        {
            const Vec4 a = knot(s - 1), b = knot(s), c = knot(s + 1), d = knot(s + 2);
            const i32 steps = std::clamp(static_cast<i32>(std::hypot(c.x - b.x, c.y - b.y) / step), 1, 256);
            for (i32 i = s == 0 ? 0 : 1; i <= steps; ++i)
            {
                const f32 t = static_cast<f32>(i) / static_cast<f32>(steps), t2 = t * t, t3 = t2 * t;
                const auto curve = [&](f32 p0, f32 p1, f32 p2, f32 p3) { return 0.5f * (2.0f * p1 + (p2 - p0) * t + (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t2 + (3.0f * p1 - p0 - 3.0f * p2 + p3) * t3); };
                Vec4 p{ curve(a.x, b.x, c.x, d.x), curve(a.y, b.y, c.y, d.y), b.z + (c.z - b.z) * t, 0.0f };
                if (!points.empty()) along += std::hypot(p.x - points.back().x, p.y - points.back().y);
                p.w = along;
                points.push_back(p);
            }
        }
    }

    void TerrainVt::updateRoads(Scene& scene, bool rivers)
    {
        std::vector<Vec4>& knots = m_knots;
        u32 seen = 0, same = 0;
        std::vector<Road> roads;
        const auto each = [&](const auto& use) {
            scene.registry().each<RoadComponent, TransformComponent>([&](ecs::EntityId e, const RoadComponent& rc, const TransformComponent&) {
                if (!rc.enabled) return;
                knots.clear();
                for (const ecs::EntityId c : scene.childrenOf(e))
                    if (const auto* t = scene.registry().tryGet<TransformComponent>(c))
                    {
                        const DVec3 p = t->worldPosition - m_corner;
                        knots.push_back(Vec4(static_cast<f32>(p.x), static_cast<f32>(p.z), 0.5f * rc.width * (std::max)(t->scale.x, 0.05f), 0.0f));
                    }
                if (knots.size() >= 2) use(e.index, rc, false);
            });
            if (rivers) eachWaterBank(scene,m_corner,knots,[&](u32 id) {
                RoadComponent bank;
                bank.edge=1.1f;
                use(id,bank,true);
            });
        };
        const auto describe = [&](u32 entity, const RoadComponent& rc, bool bank) {
            Road r;
            r.entity  = entity;
            r.type    = bank ? 20u : 16u + static_cast<u32>(rc.surface);
            r.edge    = std::clamp(rc.edge, 0.02f, 4.0f);
            r.opacity = std::clamp(rc.opacity, 0.0f, 1.0f);
            const f32 values[4] = { static_cast<f32>(r.type), r.edge, r.opacity, rc.closed ? 1.0f : 0.0f };
            r.hash = content::hashBytes(knots.data(), knots.size() * sizeof(Vec4), content::hashBytes(values, sizeof(values)));
            return r;
        };
        each([&](u32 entity, const RoadComponent& rc, bool bank) {
            const Road r = describe(entity, rc, bank);
            same += seen < m_roads.size() && m_roads[seen].entity == r.entity && m_roads[seen].hash == r.hash;
            ++seen;
        });
        if (seen == same && seen == m_roads.size()) return;  // nearly every frame
        each([&](u32 entity, const RoadComponent& rc, bool bank) {
            Road r = describe(entity, rc, bank);

            roadCurve(knots, rc.closed, 1.5f, r.points);
            r.lo[0] = r.lo[1] = 1e12;
            r.hi[0] = r.hi[1] = -1e12;
            for (const Vec4& p : r.points)
            {
                const f64 m = p.z + r.edge;
                r.lo[0] = (std::min)(r.lo[0], p.x - m); r.lo[1] = (std::min)(r.lo[1], p.y - m);
                r.hi[0] = (std::max)(r.hi[0], p.x + m); r.hi[1] = (std::max)(r.hi[1], p.y + m);
            }
            roads.push_back(std::move(r));
        });
        const auto has = [](const std::vector<Road>& in, const Road& r) { return std::any_of(in.begin(), in.end(), [&](const Road& o) { return o.entity == r.entity && o.hash == r.hash; }); };
        for (const Road& r : m_roads) if (!has(roads, r)) invalidate(r.lo[0], r.lo[1], r.hi[0], r.hi[1]);
        for (const Road& r : roads) if (!has(m_roads, r)) invalidate(r.lo[0], r.lo[1], r.hi[0], r.hi[1]);
        m_roads = std::move(roads);
        m_stats.roads = static_cast<u32>(m_roads.size());
    }

    void TerrainVt::updateDecals(Scene& scene)
    {
        const auto touch = [&](const Stamp& s) { invalidate(s.centre.x - s.radius, s.centre.z - s.radius, s.centre.x + s.radius, s.centre.z + s.radius); };
        const u32 still = m_blocking ? 1u : kDecalStill;
        scene.registry().each<DecalComponent, TransformComponent>([&](ecs::EntityId e, const DecalComponent& dc, const TransformComponent& t) {
            if (!dc.enabled || !dc.bakeIntoTerrain || dc.emissiveIntensity > 0.0f) return;
            Stamp s;
            s.centre = t.worldPosition - m_corner;
            s.order  = dc.sortOrder;
            const Mat4 w = t.world.withTranslation({});
            const Mat4 inv = w.inverse();
            const auto& M = inv.m;
            s.rows[0] = Vec4(M._11, M._21, M._31, 0.0f);
            s.rows[1] = Vec4(M._12, M._22, M._32, 0.0f);
            s.rows[2] = Vec4(M._13, M._23, M._33, 0.0f);
            const auto& W = w.m;
            s.radius   = 0.5 * std::sqrt(static_cast<f64>(W._11 * W._11 + W._12 * W._12 + W._13 * W._13 + W._21 * W._21 + W._22 * W._22 + W._23 * W._23 + W._31 * W._31 + W._32 * W._32 + W._33 * W._33));
            s.colour   = Vec4(dc.baseColor, std::clamp(dc.opacity, 0.0f, 1.0f));
            s.emissive = Vec4(0.0f, 0.0f, 0.0f, std::clamp(dc.roughness, 0.03f, 1.0f));
            s.params   = Vec4(dc.normalStrength, std::cos(std::clamp(dc.maxAngleDegrees, 0.0f, 89.0f) * kDegToRad), dc.edgeFade, std::bit_cast<f32>(dc.blendMode == DecalBlendMode::Multiply ? 1u : 0u));
            const f64 place[4] = { s.centre.x, s.centre.y, s.centre.z, static_cast<f64>(s.order) };
            s.hash = content::hashBytes(place, sizeof(place), content::hashBytes(s.rows, sizeof(Vec4) * 6));  // rows, colour, emissive, params lie behind each other
            const auto it = m_decals.find(e.index);
            if (it == m_decals.end() || it->second.hash != s.hash)
            {
                if (it != m_decals.end() && it->second.baked) touch(it->second);
                s.changed = m_frame;
                m_decals[e.index] = s;
            }
            else if (!it->second.baked && m_frame >= it->second.changed + still)
            {
                it->second.baked = true;
                touch(it->second);
            }
            m_decals[e.index].seen = m_frame;
        });
        std::erase_if(m_decals, [&](const auto& d) {
            if (d.second.seen == m_frame) return false;
            if (d.second.baked) touch(d.second);
            return true;
        });
        m_stats.decals = static_cast<u32>(std::count_if(m_decals.begin(), m_decals.end(), [](const auto& d) { return d.second.baked; }));
    }

    // T16.8: which layers come from textures. The computed ones show until the pictures have arrived.
    void TerrainVt::updateLayers(Scene& scene)
    {
        const GroundTexturesComponent* from = nullptr;
        if (textured) scene.registry().each<GroundTexturesComponent>([&](ecs::EntityId, const GroundTexturesComponent& g) { if (g.enabled && !from) from = &g; });
        std::vector<Scan> scans;
        u64 key = 0;
        if (from)
            for (u32 l = 0; l < kLayers; ++l)
                if (const content::MaterialAsset* m = m_assets.material((from->*kGroundLayers[l]).id))
                {
                    scans.push_back({ l, m->id });
                    const u64 ids[] = { l, m->id, m->baseColorTexture.id, m->normalTexture.id, m->metallicRoughnessTexture.id, m->heightTexture.id };
                    const f32 look[] = { m->baseColor.x, m->baseColor.y, m->baseColor.z, m->roughness, m->normalStrength, m->uvScale };
                    key = content::hashBytes(ids, sizeof(ids), content::hashBytes(look, sizeof(look), key));
                }
        if (key == m_scanKey) return;
        const auto each = [&](const std::vector<Scan>& list, auto fn) {
            for (const Scan& s : list)
                if (const content::MaterialAsset* m = m_assets.material(s.material))
                    for (const content::AssetRef& r : { m->baseColorTexture, m->normalTexture, m->metallicRoughnessTexture, m->heightTexture })
                        if (const auto* t = r.isValid() ? m_assets.texture(r.id) : nullptr; t && t->streamSlot != kInvalidIndex) fn(*t);
        };
        bool here = !scans.empty() && m_device.pipelines().get(m_scanPso) != nullptr;
        each(scans, [&](const content::TextureAsset& t) {
            u32 mip = 0;
            while (((std::max)(t.width, t.height) >> mip) > kLayerSide) ++mip;
            if (key != m_nextScanKey) m_assets.streamer().pinMip(t.streamSlot, mip);
            const i32 resident = m_assets.streamer().residentMip(t.streamSlot);
            here = here && resident >= 0 && resident <= static_cast<i32>(mip);
        });
        m_nextScanKey = key;
        if (!here && !scans.empty()) return;
        m_scans      = std::move(scans);
        m_scanKey    = key;
        m_layersMade = false;
        invalidate(-1e30, -1e30, 1e30, 1e30);
        m_unpin = 3;                            // the pass reads them this frame
    }

    void TerrainVt::update(Scene& scene, const Ground& ground, const DVec3& camera, f32 dt, bool blocking, u32 poolPages, bool rivers, bool antiTiling)
    {
        const auto begin = std::chrono::steady_clock::now();
        ++m_frame;
        poolPages = std::clamp(poolPages, 256u, 2048u);
        const u32 levels = (std::min)(static_cast<u32>(std::lround(std::log2(ground.size / kPageSize))) + 1u, kLevels);
        if (m_pages.size() != poolPages) createPool(poolPages);
        if (m_levels != levels || m_size != ground.size || m_corner.x != ground.corner.x || m_corner.y != ground.corner.y || m_corner.z != ground.corner.z)
        {
            reset();
            m_levels = levels;
            m_size   = ground.size;
            m_corner = ground.corner;
        }
        m_tileLevels = ground.tileLevels;
        m_active     = true;
        if (antiTiling != m_antiTiling)
        {
            m_antiTiling = antiTiling;
            invalidate(-1e30, -1e30, 1e30, 1e30);  // every page shows the other blend: bake them all again
        }
        m_blocking   = blocking;
        m_stats.active = true;
        m_stats.levels = levels;
        m_stats.pool   = poolPages;
        for (const Bake& k : m_bakes) if (m_pages[k.slot].level != kInvalidIndex) m_pages[k.slot].stale = true;  // planned, but the frame had no terrain
        m_bakes.clear();

        // ---- the windows follow the camera ----
        const DVec3 local = camera - m_corner;
        std::array<i32, kLevels * 2> camPage{};
        bool moved = false;
        for (u32 l = 0; l < levels; ++l)
            for (u32 a = 0; a < 2; ++a)
            {
                const i32 n = pagesPerSide(l);
                const i32 c = static_cast<i32>(std::clamp(std::floor((a == 0 ? local.x : local.z) / pageSize(l)), 0.0, static_cast<f64>(n - 1)));
                camPage[l * 2 + a] = c;
                const i32 o = std::clamp(c - static_cast<i32>(kWindow / 2), 0, (std::max)(n - static_cast<i32>(kWindow), 0));
                moved |= m_origin[l * 2 + a] != o;
                m_origin[l * 2 + a] = o;
            }
        if (moved)
        {
            m_tableDirty = true;
            for (u32 i = 0; i < m_pages.size(); ++i)
                if (m_pages[i].level != kInvalidIndex && !inWindow(m_pages[i].level, m_pages[i].x, m_pages[i].z)) release(i);
        }

        if (m_unpin && --m_unpin == 0)
            for (const Scan& s : m_scans)
                if (const content::MaterialAsset* m = m_assets.material(s.material))
                    for (const content::AssetRef& r : { m->baseColorTexture, m->normalTexture, m->metallicRoughnessTexture, m->heightTexture })
                        if (const auto* t = r.isValid() ? m_assets.texture(r.id) : nullptr; t && t->streamSlot != kInvalidIndex) m_assets.streamer().pinMip(t->streamSlot, content::kCookedMaxMips);
        updateLayers(scene);
        updateRoads(scene, rivers);
        updateDecals(scene);

        // ---- pages somebody wants ----
        struct Want { u32 level; i32 x, z; };
        std::vector<Want> missing;
        const auto want = [&](u32 l, i32 x, i32 z) {
            for (; l < levels; ++l, x >>= 1, z >>= 1)  // and everything above it
            {
                if (!inWindow(l, x, z)) continue;
                if (const u32 s = pageAt(l, x, z); s != kInvalidIndex)
                {
                    if (m_pages[s].wanted == m_frame) return;
                    m_pages[s].wanted = m_frame;
                }
                else missing.push_back({ l, x, z });
            }
        };
        for (u32 l = levels > kPinnedLevels ? levels - kPinnedLevels : 0; l < levels; ++l)
            for (i32 z = 0; z < pagesPerSide(l); ++z)
                for (i32 x = 0; x < pagesPerSide(l); ++x) want(l, x, z);
        const u32 frameSlot = m_device.frameSlot();
        u32 asked = 0;
        if (Window& h = m_history[frameSlot]; h.pending)
        {
            h.pending = false;
            if (h.generation == m_generation)
            {
                const u32* words = reinterpret_cast<const u32*>(m_device.get(m_readback[frameSlot]).mapped);
                for (u32 w = 0; w < levels * kCells / 32; ++w)
                    for (u32 bits = words[w]; bits != 0; bits &= bits - 1)
                    {
                        const u32 c = w * 32 + static_cast<u32>(std::countr_zero(bits)), l = c / kCells;
                        const i32 ox = h.origin[l * 2], oz = h.origin[l * 2 + 1];
                        want(l, ox + ((static_cast<i32>(c % kWindow) - ox) & 63), oz + ((static_cast<i32>((c / kWindow) % kWindow) - oz) & 63));
                        ++asked;
                    }
            }
        }
        m_stats.wanted = asked;
        std::sort(missing.begin(), missing.end(), [&](const Want& a, const Want& b) {
            if (a.level != b.level) return a.level > b.level;
            const auto away = [&](const Want& w) { return (std::max)(std::abs(w.x - camPage[w.level * 2]), std::abs(w.z - camPage[w.level * 2 + 1])); };
            const i32 fa = away(a), fb = away(b);
            return fa != fb ? fa < fb : (a.z != b.z ? a.z < b.z : a.x < b.x);
        });
        missing.erase(std::unique(missing.begin(), missing.end(), [](const Want& a, const Want& b) { return a.level == b.level && a.x == b.x && a.z == b.z; }), missing.end());
        m_stats.missing = static_cast<u32>(missing.size());

        // ---- this frame's bakes: changed pages first, then missing ones, coarse levels first ----
        const u32 budget = blocking || !m_layersMade ? kBakesBlocking : kBakesPerFrame;
        const auto tileThere = [&](const Page& p) {
            const u32 tl = tileLevelFor(p.level, m_tileLevels);
            const f64 tile = static_cast<f64>(content::kTerrainQuads * content::kTerrainSpacing) * (1u << tl), at = pageSize(p.level);
            return ground.resident(tl, static_cast<u32>((p.x + 0.5) * at / tile), static_cast<u32>((p.z + 0.5) * at / tile));
        };
        const auto bake = [&](u32 slot) {
            Page& p = m_pages[slot];
            p.stale  = false;
            p.baked  = m_frame;
            p.coarse = !tileThere(p);
            m_bakes.push_back({ slot, tileLevelFor(p.level, m_tileLevels) });
        };
        std::vector<u32> stale;
        for (u32 i = 0; i < m_pages.size(); ++i)
            if (m_pages[i].level != kInvalidIndex && m_pages[i].stale)
            {
                if (m_pages[i].wanted + 8 < m_frame) release(i);  // nobody looks at it
                else stale.push_back(i);
            }
        std::sort(stale.begin(), stale.end(), [&](u32 a, u32 b) { return m_pages[a].baked != m_pages[b].baked ? m_pages[a].baked < m_pages[b].baked : m_pages[a].level < m_pages[b].level; });
        for (const u32 s : stale) if (m_bakes.size() < budget) bake(s);
        // A decal leaves the live list once every page under it shows it.
        if (m_bakes.size() == stale.size())
            for (auto& [e, d] : m_decals) d.settled = d.baked;
        const u32 again = static_cast<u32>(m_bakes.size());
        bool full = false;
        for (const Want& w : missing)
        {
            if (m_bakes.size() >= budget) break;
            const u32 s = takeSlot();
            if (s == kInvalidIndex) { full = true; break; }
            m_pages[s] = { .level = w.level, .x = w.x, .z = w.z, .wanted = m_frame, .shown = blocking ? 1.0f : 0.0f };
            m_at[cell(w.level, w.x, w.z)] = s;
            bake(s);
            m_tableDirty = true;
        }
        // Too many pages for the pool: everything a little coarser until they fit.
        m_bias = std::clamp(full ? m_bias + 0.02f : m_bias - 0.002f, 0.0f, 3.0f);
        m_stats.bias     = m_bias;
        m_stats.baked    = static_cast<u32>(m_bakes.size());
        m_stats.bakedTotal += m_bakes.size();
        m_stats.rebaked += again;
        m_stats.resident = static_cast<u32>(m_pages.size() - m_free.size());

        // ---- fades ----
        for (Page& p : m_pages)
            if (p.level != kInvalidIndex && p.shown < 1.0f)
            {
                p.shown = (std::min)(p.shown + (std::max)(dt, 0.001f) / kFadeSeconds, 1.0f);
                m_tableDirty = true;
            }
        if (m_tableDirty) rebuildTable();
        m_stats.updateMs = std::chrono::duration<f32, std::milli>(std::chrono::steady_clock::now() - begin).count();
    }

    void TerrainVt::rebuildTable()
    {
        for (u32 l = m_levels; l-- > 0;)
        {
            const i32 n = (std::min)(pagesPerSide(l), static_cast<i32>(kWindow)), ox = m_origin[l * 2], oz = m_origin[l * 2 + 1];
            u32* row = &m_entries[usize{ l } * kCells];
            const u32* above = l + 1 < m_levels ? row + kCells : nullptr;
            const u32* at = &m_at[usize{ l } * kCells];
            for (i32 z = oz; z < oz + n; ++z)
                for (i32 x = ox; x < ox + n; ++x)
                {
                    const u32 c = static_cast<u32>(z & 63) * kWindow + static_cast<u32>(x & 63);
                    if (const u32 s = at[c]; s != kInvalidIndex)
                        row[c] = s | (l << 12) | (static_cast<u32>(m_pages[s].shown * 255.0f) << 16) | 0x80000000u;
                    else
                        row[c] = above ? above[static_cast<u32>((z >> 1) & 63) * kWindow + static_cast<u32>((x >> 1) & 63)] : 0u;
                }
        }
    }

    u32 TerrainVt::viewSrv(const DVec3& renderOrigin)
    {
        if (!m_active) return kInvalidIndex;
        GpuView v{};
        v.tableSrv   = m_device.get(m_table).srv;
        v.albedoSrv  = m_device.get(m_albedo).srv;
        v.surfaceSrv = m_device.get(m_surface).srv;
        v.levels     = m_levels;
        const DVec3 corner = m_corner - renderOrigin;
        v.lo       = Vec2(static_cast<f32>(corner.x + 0.01), static_cast<f32>(corner.z + 0.01));
        v.hi       = Vec2(static_cast<f32>(corner.x + m_size - 0.01), static_cast<f32>(corner.z + m_size - 0.01));
        v.invTexel = static_cast<f32>(kInner / kPageSize);
        v.lodBias  = m_bias;
        for (u32 l = 0; l < m_levels; ++l)
        {
            const i32 ox = m_origin[l * 2], oz = m_origin[l * 2 + 1];
            v.level[l].corner  = Vec2(static_cast<f32>(corner.x + ox * pageSize(l)), static_cast<f32>(corner.z + oz * pageSize(l)));
            v.level[l].invPage = static_cast<f32>(1.0 / pageSize(l));
            v.level[l].wrap    = static_cast<u32>(ox & 63) | (static_cast<u32>(oz & 63) << 8);
        }
        return m_device.uploadFrameStructured(&v, 1);
    }

    TerrainVt::Nodes TerrainVt::addPasses(RenderGraph& graph, const WorldViewCB& cb)
    {
        if (!m_active) return {};
        Nodes n;
        n.table   = graph.importBuffer(m_table);
        n.albedo  = graph.importTexture(m_albedo);
        n.surface = graph.importTexture(m_surface);
        const u32 frameSlot = m_device.frameSlot();

        if (m_tableDirty)
        {
            m_tableDirty = false;
            struct Data { RGBuffer table; };
            n.table = graph.addPass<Data>("Terrain VT Table", RGQueue::Graphics,
                [&](RGBuilder& b, Data& d) { d.table = b.write(n.table, RGAccess::CopyDest); },
                [entries = std::vector<u32>(m_entries.begin(), m_entries.begin() + usize{ m_levels } * kCells)](const Data& d, RGContext& ctx) {
                    ctx.cmd.flushBarriers();
                    const u64 bytes = entries.size() * 4;
                    const TransientAllocation a = ctx.cmd.uploadTransient(entries.data(), bytes, 256);
                    ctx.cmd.native()->CopyBufferRegion(ctx.buffer(d.table).resource.Get(), 0, a.resource, a.offset, bytes);
                }).table;
        }

        struct LayerData { RGTexture colour, relief; };
        LayerData layers{ graph.importTexture(m_layerColour), graph.importTexture(m_layerRelief) };
        if (!m_layersMade)
        {
            m_layersMade = true;
            layers = graph.addPass<LayerData>("Terrain VT Layers", RGQueue::Graphics,
                [&](RGBuilder& b, LayerData& d) { b.computePass();
                    d.colour = b.write(layers.colour, RGAccess::UnorderedAccess);
                    d.relief = b.write(layers.relief, RGAccess::UnorderedAccess);
                },
                [this, cb](const LayerData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    cmd.setPipeline(m_layerPso);
                    if (!cmd.hasValidPipeline()) return;
                    const u32 a[2] = { ctx.uav(d.colour), ctx.uav(d.relief) };
                    cmd.setPushConstants(a, 2);
                    cmd.dispatch(kLayerSide / 8, kLayerSide / 8, kLayers);
                    if (!m_scans.empty())  // T16.8
                    {
                        cmd.uavBarrier();
                        cmd.setPipeline(m_scanPso);
                        if (!cmd.hasValidPipeline()) return;
                        WorldViewCB view = cb;
                        view.streamFeedbackUav = kInvalidIndex;
                        cmd.setViewConstants(view);
                        for (const Scan& s : m_scans)
                            if (const content::MaterialAsset* m = m_assets.material(s.material))
                            {
                                const u32 p[4] = { ctx.uav(d.colour), ctx.uav(d.relief), s.layer, m->tableIndex };
                                cmd.setPushConstants(p, 4);
                                cmd.dispatch(kLayerSide / 8, kLayerSide / 8, 1);
                            }
                    }
                    cmd.setPipeline(m_layerMipPso);
                    for (u32 m = 1; m < kLayerMips; ++m)
                    {
                        cmd.uavBarrier();
                        const u32 p[4] = { ctx.uav(d.colour, m - 1), ctx.uav(d.relief, m - 1), ctx.uav(d.colour, m), ctx.uav(d.relief, m) };
                        cmd.setPushConstants(p, 4);
                        const u32 groups = (std::max)((kLayerSide >> m) / 8, 1u);
                        cmd.dispatch(groups, groups, kLayers);
                    }
                });
        }

        if (!m_bakes.empty())
        {
            std::vector<GpuJob> jobs;
            std::vector<GpuRoad> roads;
            std::vector<GpuPageDecal> decals;
            std::vector<const Stamp*> stamps;
            for (const auto& [e, s] : m_decals) if (s.baked) stamps.push_back(&s);
            std::sort(stamps.begin(), stamps.end(), [](const Stamp* a, const Stamp* b) { return a->order != b->order ? a->order < b->order : a->hash < b->hash; });
            for (const Bake& k : m_bakes)
            {
                const Page& p = m_pages[k.slot];
                const f64 size = pageSize(p.level), margin = size * kBorder / kInner, x0 = p.x * size, z0 = p.z * size;
                GpuJob j{};
                j.base         = Vec2(wrapped(m_corner.x + x0), wrapped(m_corner.z + z0));
                j.local        = Vec2(static_cast<f32>(x0), static_cast<f32>(z0));
                j.size         = static_cast<f32>(size);
                j.height       = wrapped(m_corner.y);
                j.slot         = k.slot;
                j.terrainLevel = k.tileLevel;
                j.firstRoad    = static_cast<u32>(roads.size());
                for (u32 r = 0; r < m_roads.size(); ++r)
                {
                    const Road& road = m_roads[r];
                    if (road.lo[0] > x0 + size + margin || road.hi[0] < x0 - margin || road.lo[1] > z0 + size + margin || road.hi[1] < z0 - margin) continue;
                    for (usize i = 0; i + 1 < road.points.size() && roads.size() < kMaxRoadPieces; ++i)
                    {
                        const Vec4 &a = road.points[i], &b = road.points[i + 1];
                        const f64 m = margin + (std::max)(a.z, b.z) + road.edge;
                        if ((std::min)(a.x, b.x) - m > x0 + size || (std::max)(a.x, b.x) + m < x0 || (std::min)(a.y, b.y) - m > z0 + size || (std::max)(a.y, b.y) + m < z0) continue;
                        roads.push_back({ Vec2(static_cast<f32>(a.x - x0), static_cast<f32>(a.y - z0)), Vec2(static_cast<f32>(b.x - x0), static_cast<f32>(b.y - z0)), a.z, b.z, a.w, b.w, road.type, road.edge, road.opacity, r });
                    }
                }
                j.roads      = static_cast<u32>(roads.size()) - j.firstRoad;
                j.firstDecal = static_cast<u32>(decals.size());
                for (const Stamp* s : stamps)
                {
                    if (decals.size() - j.firstDecal >= kMaxPageDecals) break;
                    if (s->centre.x - s->radius > x0 + size + margin || s->centre.x + s->radius < x0 - margin || s->centre.z - s->radius > z0 + size + margin || s->centre.z + s->radius < z0 - margin) continue;
                    GpuPageDecal d{};
                    const f64 at[3] = { x0 - s->centre.x, -s->centre.y, z0 - s->centre.z };  // the page's corner, seen from the decal
                    for (u32 r = 0; r < 3; ++r)
                    {
                        d.toLocal[r]   = s->rows[r];
                        d.toLocal[r].w = static_cast<f32>(s->rows[r].x * at[0] + s->rows[r].y * at[1] + s->rows[r].z * at[2]);
                    }
                    d.colour   = s->colour;
                    d.emissive = s->emissive;
                    d.params   = s->params;
                    decals.push_back(d);
                }
                j.decals = static_cast<u32>(decals.size()) - j.firstDecal;
                jobs.push_back(j);
            }
            const u32 jobSrv = m_device.uploadFrameStructured(jobs.data(), static_cast<u32>(jobs.size()));
            const u32 roadSrv = m_device.uploadFrameStructured(roads.data(), static_cast<u32>(roads.size()));
            const u32 decalSrv = m_device.uploadFrameStructured(decals.data(), static_cast<u32>(decals.size()));
            struct BakeData { RGTexture colour, relief, albedo, surface; };
            const BakeData& baked = graph.addPass<BakeData>("Terrain VT Bake", RGQueue::Graphics,
                [&](RGBuilder& b, BakeData& d) { b.computePass();
                    d.colour  = b.read(layers.colour);
                    d.relief  = b.read(layers.relief);
                    d.albedo  = b.write(n.albedo, RGAccess::UnorderedAccess);
                    d.surface = b.write(n.surface, RGAccess::UnorderedAccess);
                },
                [this, cb, jobSrv, roadSrv, decalSrv, count = static_cast<u32>(jobs.size()), anti = m_antiTiling ? 1u : 0u](const BakeData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    cmd.setPipeline(m_bakePso);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    const u32 a[10] = { jobSrv, ctx.uav(d.albedo), ctx.uav(d.surface), ctx.srv(d.colour), ctx.srv(d.relief), roadSrv, decalSrv, ctx.uav(d.albedo, 1), ctx.uav(d.surface, 1), anti };
                    cmd.setPushConstants(a, 10);
                    cmd.dispatch(kPageTexels / 8, kPageTexels / 8, count);
                });
            n.albedo  = baked.albedo;
            n.surface = baked.surface;
            m_bakes.clear();
        }

        struct ClearData { RGBuffer wanted; };
        n.wanted = graph.addPass<ClearData>("Terrain VT Clear", RGQueue::Graphics,
            [&](RGBuilder& b, ClearData& d) { b.computePass(); d.wanted = b.write(b.createBuffer("TerrainVt.Wanted", { m_entries.size() / 8, 4 }), RGAccess::UnorderedAccess); },
            [this, words = static_cast<u32>(m_entries.size() / 32)](const ClearData& d, RGContext& ctx) {
                ctx.cmd.setPipeline(m_clearPso);
                if (!ctx.cmd.hasValidPipeline()) return;
                const u32 a[2] = { ctx.uav(d.wanted), words };
                ctx.cmd.setPushConstants(a, 2);
                ctx.cmd.dispatch((words + 63) / 64);
            }).wanted;
        m_history[frameSlot] = { m_origin, m_generation, false };
        return n;
    }

    void TerrainVt::addReadback(RenderGraph& graph, RGBuffer wanted)
    {
        const u32 frameSlot = m_device.frameSlot();
        struct Data { RGBuffer src, dst; };
        const RGBuffer dst = graph.importBuffer(m_readback[frameSlot]);
        graph.addPass<Data>("Terrain VT Readback", RGQueue::Graphics,
            [&](RGBuilder& b, Data& d) {
                d.src = b.read(wanted, RGAccess::CopySource);
                d.dst = b.write(dst, RGAccess::CopyDest);
                b.sideEffect();
            },
            [bytes = m_entries.size() / 8](const Data& d, RGContext& ctx) {
                ctx.cmd.flushBarriers();
                ctx.cmd.native()->CopyBufferRegion(ctx.buffer(d.dst).resource.Get(), 0, ctx.buffer(d.src).resource.Get(), 0, bytes);
            });
        m_history[frameSlot].pending = true;
    }
}
