#include "BiomeSystem.h"
#include "TerrainVt.h"
#include <Acheron/Content/TextureCooker.h>
#include <Acheron/Core/JobSystem.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Gfx/CommandList.h>
#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Gfx/PipelineCache.h>
#include <Acheron/Gfx/UploadManager.h>
#include <Acheron/World/Foliage.h>
#include <Acheron/World/LargeTerrain.h>
#include <Acheron/World/Components.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace acheron::render::detail
{
    using namespace gfx;
    using namespace world;
    using content::kTerrainHeightStep;
    using content::kTerrainQuads;
    using content::kTerrainSide;
    using content::kTerrainSpacing;
    using content::kTerrainSplatSide;
    using content::terrainTileKey;

    namespace
    {
        constexpr u32 kStampPoints  = 256;                      // == BiomePlace.hlsl
        constexpr f32 kTileSize     = 512.0f;
        constexpr u32 kMaxWork      = 6;                        // tiles in preparation at once
        constexpr f32 kFineDistance = 500.0f;                   // m: nearer tiles stand on the finest heights
        constexpr f32 kMeshOnly     = 250.0f;                   // m: reach of meshes that have no impostor to turn into
        constexpr f32 kKeepMargin   = 600.0f;                   // m a tile stays beyond the reach
        constexpr u32 kFirstPool    = 8192, kMaxPool = 65536;   // chunks
        constexpr u32 kMaxTileBlockers = 512;

        struct GpuSpecies      // == BiomeSpecies (BiomePlace.hlsl)
        {
            Vec4 ground;
            f32 density, minScale, maxScale, cosMaxSlope;
            f32 minHeight, maxHeight, minMoisture, maxMoisture;
            f32 clusterSize, clustering, clearance;
            u32 inWater;
            u32 layer, id, salt, pad2;
        };
        static_assert(sizeof(GpuSpecies) == 80);
        struct GpuJob          // == BiomeJob
        {
            Vec2 corner, base;
            f32 stamp;
            u32 layer, species, salt;
            u32 firstBlocker, blockers, slot, capacity;
        };
        static_assert(sizeof(GpuJob) == 48);

        f32 elapsedMs(std::chrono::steady_clock::time_point t0) { return std::chrono::duration<f32, std::milli>(std::chrono::steady_clock::now() - t0).count(); }

        u32 spread(u32 v)      // 16 bits -> every other bit
        {
            v = (v | (v << 8)) & 0x00FF00FFu;
            v = (v | (v << 4)) & 0x0F0F0F0Fu;
            v = (v | (v << 2)) & 0x33333333u;
            return (v | (v << 1)) & 0x55555555u;
        }

        Quat unpackRotation(const u32 r[2])
        {
            const auto f = [](u32 v) { return static_cast<f32>(static_cast<i16>(static_cast<u16>(v & 0xFFFFu))) / 32767.0f; };
            return Quat(f(r[0]), f(r[0] >> 16), f(r[1]), f(r[1] >> 16)).normalized();
        }

        Vec3 rotate(const Quat& q, const Vec3& v)
        {
            const Vec3 u(q.x, q.y, q.z);
            const Vec3 t = Vec3::cross(u, v) * 2.0f;
            return v + t * q.w + Vec3::cross(u, t);
        }
    }

    BiomeSystem::BiomeSystem(GfxDevice& device, content::AssetDatabase& assets) : m_device(device), m_assets(assets)
    {
        m_place = device.pipelines().createCompute({ "Biome.Place", { "World/BiomePlace.hlsl", "BiomePlaceCS", "cs_6_6" } });
        m_clear = device.pipelines().createCompute({ "Biome.Clear", { "World/BiomePlace.hlsl", "BiomeClearCS", "cs_6_6" } });
    }

    BiomeSystem::~BiomeSystem()
    {
        reset();
        for (BufferHandle b : { m_stamp, m_out, m_counters, m_records, m_chunks }) if (b.isValid()) m_device.destroy(b);
        for (BufferHandle b : m_readback) if (b.isValid()) m_device.destroy(b);
        for (PipelineHandle p : { m_place, m_clear }) if (p.isValid()) m_device.pipelines().destroy(p);
    }

    bool BiomeSystem::ready() const
    {
        for (PipelineHandle p : { m_place, m_clear }) if (!p.isValid() || !m_device.pipelines().get(p)) return false;
        return true;
    }

    void BiomeSystem::reset()
    {
        for (auto& [key, w] : m_work)       // their threads hold copies of what they need, the store included
        {
            if (w.inputs.valid()) w.inputs.wait();
            if (w.data.valid()) w.data.wait();
        }
        for (auto& [key, t] : m_tiles)
        {
            if (t.refined.valid()) t.refined.wait();
            if (t.poolFirst != kInvalidIndex) m_cooling.push_back({ t.poolFirst, t.poolCount, m_frame });
        }
        m_work.clear();
        m_tiles.clear();
        m_bySerial.clear();
        m_views.clear();
        m_dispatch.clear();
        for (auto& r : m_reading) r.clear();
        m_key    = 0;
        m_active = false;
        m_stats  = {};
    }

    // 256 points on a torus, each far from those before it: any first n of them are spread evenly, so a density d takes
    // the first 256 d. Always taking the farthest place (Eldar et al. 1997) ends in a square grid, and its rows show from
    // afar; a random one among those at least kLoose times as far does not.
    void BiomeSystem::createStamp()
    {
        constexpr u32 kGrid = 96;
        constexpr f32 kLoose = 0.75f;
        std::vector<Vec2> candidates;
        u32 rng = 0x2545F491u;
        const auto next = [&] { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return static_cast<f32>(rng >> 8) * (1.0f / 16777216.0f); };
        for (u32 z = 0; z < kGrid; ++z)
            for (u32 x = 0; x < kGrid; ++x)
            {
                const f32 a = next(), b = next();
                candidates.push_back(Vec2((static_cast<f32>(x) + a) / kGrid, (static_cast<f32>(z) + b) / kGrid));
            }
        std::vector<f32> away(candidates.size(), 1e9f);
        std::vector<Vec2> points;
        usize pick = candidates.size() / 2;
        f32 smallest = 1e9f;
        while (points.size() < kStampPoints)
        {
            const Vec2 p = candidates[pick];
            if (!points.empty()) smallest = (std::min)(smallest, away[pick]);
            points.push_back(p);
            f32 farthest = 0.0f;
            for (usize i = 0; i < candidates.size(); ++i)
            {
                f32 dx = std::abs(candidates[i].x - p.x), dz = std::abs(candidates[i].y - p.y);
                dx = (std::min)(dx, 1.0f - dx);
                dz = (std::min)(dz, 1.0f - dz);
                away[i] = (std::min)(away[i], dx * dx + dz * dz);
                farthest = (std::max)(farthest, away[i]);
            }
            do pick = (std::min)(static_cast<usize>(next() * static_cast<f32>(candidates.size())), candidates.size() - 1);
            while (away[pick] < farthest * (kLoose * kLoose));
        }
        m_stampSpacing = std::sqrt(smallest);
        BufferDesc bd{};
        bd.size   = points.size() * sizeof(Vec2);
        bd.stride = sizeof(Vec2);
        bd.usage  = BufferUsage::ShaderResource;
        bd.name   = "Biome.Stamp";
        m_stamp = m_device.createBuffer(bd, points.data());
    }

    namespace
    {
        // A tree is tall and stands on a thin trunk: the vertices at knee to chest height that are nearest to the axis are its bark.
        f32 trunkRadius(const content::MeshAsset& mesh, f32 scale)
        {
            if (mesh.bounds.max.y * scale < 2.5f) return 0.0f;
            std::vector<f32> r;
            for (const content::Vertex& v : mesh.cpuVertices)
                if (const f32 y = v.position.y * scale; y > 0.3f && y < 1.3f) r.push_back(std::sqrt(v.position.x * v.position.x + v.position.z * v.position.z));
            if (r.size() < 6) return 0.0f;
            const auto at = r.begin() + static_cast<std::ptrdiff_t>(r.size() / 5);
            std::nth_element(r.begin(), at, r.end());
            return std::clamp(*at, 0.05f / scale, 0.9f / scale);
        }
    }

    void BiomeSystem::collectSpecies(Scene& scene)
    {
        struct Item { u32 entity; const BiomeSpeciesComponent* c; };
        std::vector<Item> items;
        scene.registry().each<BiomeSpeciesComponent>([&](ecs::EntityId e, const BiomeSpeciesComponent& c) { if (c.enabled) items.push_back({ e.index, &c }); });
        std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.entity < b.entity; });
        m_species.clear();
        u64 key = 0xB10EEull;
        for (const Item& it : items)
        {
            const BiomeSpeciesComponent& c = *it.c;
            const content::MeshAsset* mesh = m_assets.mesh(c.mesh.id);
            if (!mesh || m_species.size() >= kMaxSpecies) continue;
            Species s{};
            s.mesh         = c.mesh.id;
            s.material     = m_assets.material(c.material.id) ? c.material.id : m_assets.defaultMaterial;
            s.entity       = it.entity;
            s.sphere       = mesh->sphere;
            s.tree         = c.tree || mesh->windHierarchy;
            u64 partsKey = 0;
            for (const auto& [m, t] : { std::pair{ c.mesh2.id, c.material2.id }, std::pair{ c.mesh3.id, c.material3.id }, std::pair{ c.mesh4.id, c.material4.id } })
                if (const content::MeshAsset* part = m_assets.mesh(m))
                {
                    s.more[s.parts++ - 1] = { m, m_assets.material(t) ? t : m_assets.defaultMaterial };
                    s.sphere = content::sphereAround(s.sphere, part->sphere);
                    partsKey = content::hashBytes(&m, sizeof(m), partsKey + part->revision);
                }
            s.minScale     = (std::max)(c.minScale, 0.01f);
            s.maxScale     = std::clamp(c.maxScale, s.minScale, 15.9f);
            s.wind         = c.windStrength;
            s.cullDistance = std::clamp(c.cullDistance, 1.0f, 20000.0f);
            s.detail       = c.impostorDetail;
            s.castShadows  = c.castShadows;
            s.inWater      = c.inWater;
            s.impostor     = c.impostor;
            s.layer        = static_cast<u32>(std::clamp(static_cast<i32>(c.layer), 0, static_cast<i32>(kLayers) - 1));
            s.spacing      = std::clamp(c.spacing, 0.8f, 60.0f);
            s.density      = std::clamp(c.density, 0.0f, 1.0f);
            s.align        = std::clamp(c.alignToNormal, 0.0f, 1.0f);
            s.sink         = c.sink;
            s.cosSlope     = std::cos(std::clamp(c.maxSlopeDegrees, 0.0f, 90.0f) * kDegToRad);
            s.minHeight    = c.minHeight;
            s.maxHeight    = c.maxHeight;
            s.minMoisture  = c.minMoisture;
            s.maxMoisture  = c.maxMoisture;
            s.clusterSize  = std::clamp(c.clusterSize, 4.0f, 1024.0f);
            s.clustering   = std::clamp(c.clustering, 0.0f, 1.0f);
            s.ground       = Vec4(c.grass, c.rock, c.dirt, c.snow);
            auto& [revision, trunk] = m_trunkOf[mesh->id];
            if (revision != mesh->revision)
            {
                revision = mesh->revision;
                trunk    = trunkRadius(*mesh, s.maxScale);
            }
            s.trunk = trunk;
            m_species.push_back(s);
            const u64 ids[] = { s.mesh, mesh->revision, s.entity, s.layer, (s.impostor ? 1ull : 0ull) | (s.inWater ? 2ull : 0ull), partsKey };
            const f32 v[] = { s.minScale, s.maxScale, s.spacing, s.density, s.align, s.sink, s.cosSlope, s.minHeight, s.maxHeight, s.minMoisture, s.maxMoisture, s.clusterSize, s.clustering,
                              s.ground.x, s.ground.y, s.ground.z, s.ground.w, s.sphere.x, s.sphere.y, s.sphere.z, s.sphere.w };
            key = content::hashBytes(v, sizeof(v), content::hashBytes(ids, sizeof(ids), key));
        }
        m_key = m_species.empty() ? 0 : content::hashBytes(m_blockers.data(), m_blockers.size() * sizeof(Blocker), key);
    }

    void BiomeSystem::publishTrunks(Scene& scene, const DVec3& camera)
    {
        constexpr f32 kReach = 24.0f;
        std::vector<Scene::Trunk>& out = scene.trunks();
        out.clear();
        world::nearPlantTrunks(scene, camera, kReach, out);  // T25.3
        if (!m_active) return;
        const Vec3 eye = (camera - m_corner).toFloat();
        for (const auto& [key, t] : m_tiles)
        {
            const TileData& d = *t.data;
            if ((d.all.xyz() - eye).length() - d.all.w > kReach) continue;
            for (u32 i = 0; i < m_species.size(); ++i)
            {
                const Species& s = m_species[i];
                const Range& range = d.species[i];
                if (s.trunk <= 0.0f) continue;
                for (u32 c = range.firstChunk; c < range.firstChunk + range.chunks; ++c)
                {
                    const GpuImpostorChunk& chunk = d.chunks[c];
                    if ((chunk.center - eye).length() - chunk.radius > kReach) continue;
                    for (u32 k = chunk.first; k < chunk.first + chunk.count; ++k)
                    {
                        const GpuImpostorRecord& r = d.records[k];
                        const f32 size = r.radius / (std::max)(s.sphere.w, 1e-6f);
                        const Vec3 base = r.center - rotate(unpackRotation(r.rotation), s.sphere.xyz() * size);
                        const f32 dx = base.x - eye.x, dz = base.z - eye.z;
                        if (dx * dx + dz * dz < kReach * kReach) out.push_back({ m_corner + DVec3(base), s.trunk * size, 0.7f * (s.sphere.y + s.sphere.w) * size });
                    }
                }
            }
        }
    }

    void BiomeSystem::collectBlockers(Scene& scene)
    {
        m_blockers.clear();
        auto& reg = scene.registry();
        const auto add = [&](const Vec4& a, const Vec4& b) { m_blockers.push_back({ { { a.x, a.y }, { b.x, b.y }, a.z, b.z, {} } }); };
        reg.each<RoadComponent, TransformComponent>([&](ecs::EntityId e, const RoadComponent& rc, const TransformComponent&) {
            if (!rc.enabled) return;
            m_knots.clear();
            for (const ecs::EntityId c : scene.childrenOf(e))
                if (const auto* t = reg.tryGet<TransformComponent>(c))
                {
                    const DVec3 p = t->worldPosition - m_corner;
                    m_knots.push_back(Vec4(static_cast<f32>(p.x), static_cast<f32>(p.z), 0.5f * rc.width * (std::max)(t->scale.x, 0.05f), 0.0f));
                }
            if (m_knots.size() < 2) return;
            m_curve.clear();
            TerrainVt::roadCurve(m_knots, rc.closed, 6.0f, m_curve);
            for (usize i = 1; i < m_curve.size(); ++i) add(m_curve[i - 1], m_curve[i]);
        });
        reg.each<BiomeClearingComponent, TransformComponent>([&](ecs::EntityId, const BiomeClearingComponent& c, const TransformComponent& t) {
            const DVec3 p = t.worldPosition - m_corner;
            const Vec4 at(static_cast<f32>(p.x), static_cast<f32>(p.z), c.radius, 0.0f);
            add(at, at);
        });
        // T16.8: rivers and lakes, for every species that does not stand in water. The banks come as 3/4 of the half width (grass grows into the edge).
        eachWaterBank(scene, m_corner, m_knots, [&](u32) {
            for (Vec4& k : m_knots) k.z = (k.z - 1.15f) / 0.75f + 0.4f;
            m_curve.clear();
            if (m_knots.size() == 2 && m_knots[0].x == m_knots[1].x && m_knots[0].y == m_knots[1].y) m_curve = m_knots;  // a lake
            else TerrainVt::roadCurve(m_knots, false, 6.0f, m_curve);
            for (usize i = 1; i < m_curve.size(); ++i)
            {
                add(m_curve[i - 1], m_curve[i]);
                m_blockers.back().shape.pad.x = 1.0f;
            }
        });
    }

    // ---- the pool of records ------------------------------------------------------------------
    u32 BiomeSystem::allocate(u32 chunks)
    {
        for (usize i = 0; i < m_freeRanges.size(); ++i)
        {
            auto& [first, count] = m_freeRanges[i];
            if (count < chunks) continue;
            const u32 at = first;
            first += chunks;
            count -= chunks;
            if (count == 0) m_freeRanges.erase(m_freeRanges.begin() + static_cast<std::ptrdiff_t>(i));
            m_stats.usedChunks += chunks;
            return at;
        }
        return kInvalidIndex;
    }

    void BiomeSystem::release(u32 first, u32 count)
    {
        auto it = std::lower_bound(m_freeRanges.begin(), m_freeRanges.end(), std::pair<u32, u32>{ first, 0u });
        it = m_freeRanges.insert(it, { first, count });
        if (const auto after = it + 1; after != m_freeRanges.end() && it->first + it->second == after->first)
        {
            it->second += after->second;
            m_freeRanges.erase(after);
        }
        if (it != m_freeRanges.begin())
            if (const auto before = it - 1; before->first + before->second == it->first)
            {
                before->second += it->second;
                m_freeRanges.erase(it);
            }
        m_stats.usedChunks -= (std::min)(count, m_stats.usedChunks);
    }

    void BiomeSystem::grow(u32 chunks)
    {
        u32 size = (std::max)(m_poolChunks, kFirstPool / 2);
        do size *= 2; while (size < kMaxPool && size - m_poolChunks < chunks);
        if (size > kMaxPool) return;
        for (BufferHandle* h : { &m_records, &m_chunks }) if (h->isValid()) { m_device.destroy(*h); *h = {}; }
        const auto create = [&](u64 count, const char* name) {
            BufferDesc bd{};
            bd.size   = count * 32;
            bd.stride = 32;
            bd.usage  = BufferUsage::ShaderResource;
            bd.name   = name;
            return m_device.createBuffer(bd);
        };
        m_records = create(u64{ size } * kChunk, "Biome.Records");
        m_chunks  = create(size, "Biome.Chunks");
        m_poolChunks = size;
        m_stats.usedChunks = 0;
        m_cooling.clear();
        m_freeRanges.assign(1, { 0u, size });
        for (auto& [key, t] : m_tiles)
        {
            t.poolFirst = kInvalidIndex;
            put(t);
        }
        m_stats.poolChunks = size;
    }

    void BiomeSystem::put(Tile& t)
    {
        const TileData& d = *t.data;
        if (d.gpuChunks == 0) return;
        const u32 first = allocate(d.gpuChunks);
        if (first == kInvalidIndex) return;
        t.poolFirst = first;
        t.poolCount = d.gpuChunks;
        std::vector<GpuImpostorChunk> chunks(d.chunks.begin(), d.chunks.begin() + d.gpuChunks);
        for (GpuImpostorChunk& c : chunks) c.first += first * kChunk;
        m_device.uploads().uploadBuffer(m_records, u64{ first } * kChunk * 32, d.records.data(), u64{ d.gpuChunks } * kChunk * 32);
        m_device.uploads().uploadBuffer(m_chunks, u64{ first } * 32, chunks.data(), chunks.size() * 32);
    }

    // ---- worker: places -> records --------------------------------------------------------------
    BiomeSystem::TileDataPtr BiomeSystem::organise(const std::vector<Placed>& placed, const std::vector<Species>& species, content::TerrainStore& store, u32 x, u32 z, bool fine)
    {
        const auto t0 = std::chrono::steady_clock::now();
        auto d = std::make_shared<TileData>();
        // Species with impostors first, neighbours next to each other. The key holds the whole position, so the order does
        // not depend on the order in which the GPU wrote.
        const f64 cx = static_cast<f64>(x) * kTileSize, cz = static_cast<f64>(z) * kTileSize;
        const bool holes = store.holesIn(cx, cz, cx + kTileSize, cz + kTileSize);
        std::vector<std::pair<u64, u32>> order(placed.size());
        for (u32 i = 0; i < placed.size(); ++i)
        {
            const Placed& p = placed[i];
            const u32 id = p.look & 63u;
            u64 rank = id < species.size() ? id + (species[id].impostor ? 0u : 64u) : 255u;
            if (holes && store.hole(cx + (p.at & 0xFFFFu) / 128.0, cz + (p.at >> 16) / 128.0)) rank = 255u;  // T26.10
            order[i] = { (rank << 32) | spread(p.at & 0xFFFFu) | (u64{ spread(p.at >> 16) } << 1), i };
        }
        std::sort(order.begin(), order.end());
        const auto tile = store.tile(kTileLevel, x, z);
        for (usize i = 0; i < order.size();)
        {
            const u32 rank = static_cast<u32>(order[i].first >> 32), id = rank & 63u;
            if (rank == 255u) break;
            const Species& s = species[id];
            Range& range = d->species[id];
            range.firstChunk = static_cast<u32>(d->chunks.size());
            for (; i < order.size() && static_cast<u32>(order[i].first >> 32) == rank;)
            {
                GpuImpostorChunk c{};
                c.first = static_cast<u32>(d->records.size());
                c.group = id;
                d->records.resize(d->records.size() + kChunk);
                for (; c.count < kChunk && i < order.size() && static_cast<u32>(order[i].first >> 32) == rank; ++i, ++c.count)
                {
                    const Placed& p = placed[order[i].second];
                    const f32 yaw = static_cast<f32>((p.look >> 6) & 0xFFFu) * (kTwoPi / 4096.0f), size = static_cast<f32>(p.look >> 18) / 1024.0f;
                    const auto n16 = [](u32 v) { return static_cast<f32>(static_cast<i16>(static_cast<u16>(v & 0xFFFFu))) / 32767.0f; };
                    const f32 nx = n16(p.normal), nz = n16(p.normal >> 16), ny = std::sqrt((std::max)(1.0f - nx * nx - nz * nz, 0.0f));
                    Quat q = Quat::fromAxisAngle({ 0, 1, 0 }, yaw);
                    if (s.align > 0.0f && ny < 0.9995f)
                        q = (Quat::fromAxisAngle(Vec3::cross({ 0, 1, 0 }, { nx, ny, nz }).normalized(), std::acos(std::clamp(ny, -1.0f, 1.0f)) * s.align) * q).normalized();
                    const f64 px = cx + (p.at & 0xFFFFu) / 128.0, pz = cz + (p.at >> 16) / 128.0;
                    const f32 ground = fine ? store.height(px, pz, 0) : p.height;
                    GpuImpostorRecord& r = d->records[c.first + c.count];
                    packRotation(q, r.rotation);
                    r.center = Vec3(static_cast<f32>(px), ground - s.sink * size, static_cast<f32>(pz)) + rotate(q, s.sphere.xyz() * size);
                    r.radius = s.sphere.w * size;
                    r.group  = id;
                }
                d->chunks.push_back(c);
                range.instances += c.count;
            }
            range.chunks = static_cast<u32>(d->chunks.size()) - range.firstChunk;
            d->instances += range.instances;
            if (s.impostor) d->gpuChunks = static_cast<u32>(d->chunks.size());
        }
        d->fine = fine;
        finishBounds(*d, species);
        d->cpuMs = elapsedMs(t0);
        return d;
    }

    void BiomeSystem::finishBounds(TileData& d, const std::vector<Species>&)
    {
        const auto enclose = [](u32 count, const auto& sphere) {
            Vec3 lo(1e30f), hi(-1e30f);
            for (u32 i = 0; i < count; ++i)
            {
                const Vec4 s = sphere(i);
                lo = Vec3((std::min)(lo.x, s.x - s.w), (std::min)(lo.y, s.y - s.w), (std::min)(lo.z, s.z - s.w));
                hi = Vec3((std::max)(hi.x, s.x + s.w), (std::max)(hi.y, s.y + s.w), (std::max)(hi.z, s.z + s.w));
            }
            const Vec3 c = (lo + hi) * 0.5f;
            f32 radius = 0.0f;
            for (u32 i = 0; i < count; ++i) radius = (std::max)(radius, (sphere(i).xyz() - c).length() + sphere(i).w);
            return Vec4(c, radius);
        };
        for (GpuImpostorChunk& c : d.chunks)
        {
            const Vec4 b = enclose(c.count, [&](u32 i) { const GpuImpostorRecord& r = d.records[c.first + i]; return Vec4(r.center, r.radius); });
            c.center = b.xyz();
            c.radius = b.w;
            c.minRadius = 1e30f;
            for (u32 i = 0; i < c.count; ++i) c.minRadius = (std::min)(c.minRadius, d.records[c.first + i].radius);
        }
        const auto chunk = [&](u32 i) { return Vec4(d.chunks[i].center, d.chunks[i].radius); };
        d.bounds = d.gpuChunks ? enclose(d.gpuChunks, chunk) : Vec4{};
        d.all    = d.chunks.empty() ? Vec4{} : enclose(static_cast<u32>(d.chunks.size()), chunk);
    }

    // ---- once per frame ---------------------------------------------------------------------------
    void BiomeSystem::update(Scene& scene, const std::shared_ptr<content::TerrainStore>& store, const DVec3& corner, const DVec3& camera, bool enabled, bool blocking, const ChangedFn& changed)
    {
        const auto t0 = std::chrono::steady_clock::now();
        ++m_frame;
        m_dispatch.clear();
        if (m_store != store || (m_corner - corner).lengthSq() > 0.0)
        {
            reset();
            m_store  = store;
            m_corner = corner;
            m_changeCursor = 0;
        }
        bool any = false;
        if (enabled && store && store->levels() > kTileLevel && ready())
            scene.registry().each<BiomeSpeciesComponent>([&](ecs::EntityId, const BiomeSpeciesComponent& c) { any |= c.enabled; });
        if (any)
        {
            collectBlockers(scene);
            collectSpecies(scene);
        }
        if (!any || m_species.empty())
        {
            if (m_active) reset();
            return;
        }
        m_active = true;
        if (!m_stamp.isValid()) createStamp();
        std::erase_if(m_cooling, [&](const Cooling& c) {
            if (m_frame - c.frame <= kMaxFramesInFlight + 1) return false;
            release(c.first, c.count);
            return true;
        });

        f32 reach = 0.0f;
        bool shadows = false;
        for (const Species& s : m_species) { reach = (std::max)(reach, s.cullDistance); shadows |= s.castShadows; }
        const f64 lx = camera.x - corner.x, lz = camera.z - corner.z;
        const auto distanceTo = [&](u32 x, u32 z) {
            const f64 dx = (std::max)({ x * f64{ kTileSize } - lx, lx - (x + 1) * f64{ kTileSize }, 0.0 }), dz = (std::max)({ z * f64{ kTileSize } - lz, lz - (z + 1) * f64{ kTileSize }, 0.0 });
            return static_cast<f32>(std::sqrt(dx * dx + dz * dz));
        };
        JobSystem* jobs = m_device.jobSystem();
        const auto start = [&](auto fn) {
            using R = decltype(fn());
            if (jobs) return jobs->enqueue(std::move(fn));
            std::promise<R> p;
            p.set_value(fn());
            return p.get_future();
        };
        const auto finished = [&](const auto& f) { return blocking || f.wait_for(std::chrono::seconds(0)) == std::future_status::ready; };
        const auto measured = [&](f32 ms) {
            m_stats.tileCpuMs    = m_stats.placedTotal ? m_stats.tileCpuMs + (ms - m_stats.tileCpuMs) / static_cast<f32>(m_stats.placedTotal + 1) : ms;
            m_stats.tileCpuMaxMs = (std::max)(m_stats.tileCpuMaxMs, ms);
        };

        // ---- sculpted ground ----
        std::vector<u64> edited;
        m_store->changesSince(m_changeCursor, edited);
        for (const u64 k : edited)
        {
            if (const auto t = m_tiles.find(k); t != m_tiles.end()) t->second.stale = true;
            if (const auto w = m_work.find(k); w != m_work.end()) w->second.key = 0;   // placed on the old ground: once more
        }

        // ---- places from the GPU -> workers ----
        const u32 frameSlot = m_device.frameSlot();
        for (const Dispatch& r : m_reading[frameSlot])
        {
            const auto it = m_work.find(r.tile);
            if (it == m_work.end() || !it->second.onGpu) continue;
            const u8* mapped = static_cast<const u8*>(static_cast<const void*>(m_device.get(m_readback[frameSlot]).mapped));
            u32 count = 0;
            std::memcpy(&count, mapped + r.slot * 4, 4);
            if (count > kCapacity)
            {
                m_stats.overflow += count - kCapacity;
                count = kCapacity;
            }
            std::vector<Placed> placed(count);
            if (count) std::memcpy(placed.data(), mapped + 256 + u64{ r.slot } * kCapacity * sizeof(Placed), count * sizeof(Placed));
            Work& w = it->second;
            w.onGpu = false;
            w.data = start([placed = std::move(placed), species = m_species, s = m_store, x = w.x, z = w.z, fine = distanceTo(w.x, w.z) < kFineDistance] { return organise(placed, species, *s, x, z, fine); });
        }
        m_reading[frameSlot].clear();

        // ---- finished tiles -> pool ----
        const auto place = [&](Tile& t, TileDataPtr data) {
            if (t.poolFirst != kInvalidIndex) m_cooling.push_back({ t.poolFirst, t.poolCount, m_frame });
            t.poolFirst = kInvalidIndex;
            t.poolCount = 0;
            t.data = std::move(data);
            if (t.data->gpuChunks == 0) return;
            put(t);
            if (t.poolFirst == kInvalidIndex) grow(t.data->gpuChunks);
        };
        for (auto it = m_work.begin(); it != m_work.end();)
        {
            Work& w = it->second;
            if (!w.data.valid() || !finished(w.data)) { ++it; continue; }
            TileDataPtr data = w.data.get();
            measured(w.cpuMs + data->cpuMs);
            Tile& t = m_tiles[it->first];
            if (t.serial) m_bySerial.erase(t.serial);
            if (t.refined.valid()) t.refined.wait();
            t.refined = {};
            const Vec4 before = t.data ? t.data->bounds : Vec4{};
            place(t, data);
            t.serial = m_nextSerial++;
            t.key    = w.key;
            t.stale  = w.key != m_key;
            m_bySerial[t.serial] = &t;
            ++m_stats.placedTotal;
            if (shadows)
                for (const Vec4& b : { before, t.data->bounds }) if (b.w > 0.0f) changed(b.xyz(), b.w);
            it = m_work.erase(it);
        }

        // ---- tiles that came near stand on the finest heights ----
        for (auto& [key, t] : m_tiles)
        {
            if (t.refined.valid() && finished(t.refined))
            {
                TileDataPtr data = t.refined.get();
                if (t.refinedFor == t.serial)
                {
                    place(t, data);
                    if (shadows && data->bounds.w > 0.0f) changed(data->bounds.xyz(), data->bounds.w);
                }
            }
            if (t.data->fine || t.stale || t.refined.valid() || t.data->instances == 0) continue;
            if (distanceTo(static_cast<u32>(key & 0xFFFFFu), static_cast<u32>((key >> 20) & 0xFFFFFu)) >= kFineDistance) continue;
            t.refinedFor = t.serial;
            t.refined = start([old = t.data, species = m_species, s = m_store]() -> TileDataPtr {
                const auto begin = std::chrono::steady_clock::now();
                auto d = std::make_shared<TileData>(*old);
                for (const GpuImpostorChunk& c : d->chunks)
                    for (u32 i = 0; i < c.count; ++i)
                    {
                        GpuImpostorRecord& r = d->records[c.first + i];
                        const Species& sp = species[c.group];
                        const f32 size = r.radius / (std::max)(sp.sphere.w, 1e-6f);
                        const Vec3 base = r.center - rotate(unpackRotation(r.rotation), sp.sphere.xyz() * size);
                        r.center.y += s->height(base.x, base.z, 0) - (base.y + sp.sink * size);
                    }
                d->fine = true;
                finishBounds(*d, species);
                d->cpuMs = elapsedMs(begin);
                return d;
            });
        }

        // ---- tiles in reach ----
        const u32 side = m_store->tilesPerSide(kTileLevel);
        struct Want { f32 distance; u32 x, z; };
        std::vector<Want> wants;
        const auto index = [&](f64 v) { return static_cast<u32>(std::clamp(std::floor(v / kTileSize), 0.0, static_cast<f64>(side - 1))); };
        for (u32 z = index(lz - reach); z <= index(lz + reach); ++z)
            for (u32 x = index(lx - reach); x <= index(lx + reach); ++x)
            {
                const f32 d = distanceTo(x, z);
                if (d > reach) continue;
                const u64 key = terrainTileKey(kTileLevel, x, z);
                const auto t = m_tiles.find(key);
                if (t != m_tiles.end() && !t->second.stale && t->second.key == m_key) continue;
                wants.push_back({ d, x, z });
            }
        std::sort(wants.begin(), wants.end(), [](const Want& a, const Want& b) { return a.distance != b.distance ? a.distance < b.distance : a.z != b.z ? a.z < b.z : a.x < b.x; });
        m_stats.missing = static_cast<u32>(wants.size());
        const u32 maxWork = blocking ? 4 * kTilesBlocking : kMaxWork;
        for (const Want& w : wants)
        {
            if (m_work.size() >= maxWork) break;
            const u64 key = terrainTileKey(kTileLevel, w.x, w.z);
            if (m_work.contains(key)) continue;
            Work work;
            work.x   = w.x;
            work.z   = w.z;
            work.key = m_key;
            work.inputs = start([s = m_store, x = w.x, z = w.z] {
                const auto begin = std::chrono::steady_clock::now();
                auto in = std::make_shared<Inputs>();
                const auto tile = s->tile(kTileLevel, x, z);
                in->heights.resize(tile->heights.size());
                for (usize i = 0; i < tile->heights.size(); ++i) in->heights[i] = static_cast<f32>(tile->heights[i]) * kTerrainHeightStep;
                in->weights = tile->splat;
                in->cpuMs = elapsedMs(begin);
                return in;
            });
            m_work.emplace(key, std::move(work));
        }

        // ---- this frame's placement, nearest first ----
        const u32 perFrame = blocking ? kTilesBlocking : kTilesLive;
        for (const Want& w : wants)
        {
            if (m_dispatch.size() >= perFrame) break;
            const auto it = m_work.find(terrainTileKey(kTileLevel, w.x, w.z));
            if (it == m_work.end()) break;
            Work& work = it->second;
            if (work.onGpu || work.data.valid()) continue;
            if (!work.ready && work.inputs.valid() && finished(work.inputs))
            {
                work.ready = work.inputs.get();
                work.cpuMs = work.ready->cpuMs;
            }
            if (!work.ready) continue;
            m_dispatch.push_back({ it->first, static_cast<u32>(m_dispatch.size()) });
        }

        // ---- far tiles ----
        std::erase_if(m_tiles, [&](auto& item) {
            Tile& t = item.second;
            if (distanceTo(static_cast<u32>(item.first & 0xFFFFFu), static_cast<u32>((item.first >> 20) & 0xFFFFFu)) <= reach + kKeepMargin) return false;
            if (t.refined.valid() && !finished(t.refined)) return false;
            if (t.poolFirst != kInvalidIndex) m_cooling.push_back({ t.poolFirst, t.poolCount, m_frame });
            m_bySerial.erase(t.serial);
            return true;
        });

        m_stats.active    = true;
        m_stats.species   = static_cast<u32>(m_species.size());
        m_stats.tiles     = static_cast<u32>(m_tiles.size());
        m_stats.instances = 0;
        for (const auto& [key, t] : m_tiles) m_stats.instances += t.data->instances;
        m_stats.poolChunks = m_poolChunks;
        m_stats.updateMs   = elapsedMs(t0);
    }

    void BiomeSystem::addPlacementPass(RenderGraph& graph, const WorldViewCB& cb)
    {
        if (!m_active || m_dispatch.empty()) return;
        const u32 tiles = (std::max)(static_cast<u32>(m_dispatch.size()), kTilesLive);
        if (m_outTiles < tiles)
        {
            for (BufferHandle* b : { &m_out, &m_counters }) if (b->isValid()) { m_device.destroy(*b); *b = {}; }
            for (BufferHandle& b : m_readback) if (b.isValid()) { m_device.destroy(b); b = {}; }
            // What they held is placed again.
            for (auto& r : m_reading)
            {
                for (const Dispatch& d : r) m_work.erase(d.tile);
                r.clear();
            }
            m_outTiles = tiles;
            BufferDesc bd{};
            bd.size   = u64{ tiles } * kCapacity * sizeof(Placed);
            bd.stride = sizeof(Placed);
            bd.usage  = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess;
            bd.name   = "Biome.Placed";
            m_out = m_device.createBuffer(bd);
            BufferDesc cd{};
            cd.size  = 256;
            cd.usage = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess;
            cd.name  = "Biome.Counters";
            m_counters = m_device.createBuffer(cd);
            for (BufferHandle& b : m_readback)
            {
                BufferDesc rd{};
                rd.size   = 256 + bd.size;
                rd.usage  = BufferUsage::None;
                rd.memory = MemoryType::Readback;
                rd.name   = "Biome.Readback";
                b = m_device.createBuffer(rd);
            }
        }

        // ---- rules ----
        f32 spacing[kLayers];
        for (f32& s : spacing) s = 1e9f;
        for (const Species& s : m_species) spacing[s.layer] = (std::min)(spacing[s.layer], s.spacing);
        std::vector<GpuSpecies> species;
        for (u32 i = 0; i < m_species.size(); ++i)
        {
            const Species& s = m_species[i];
            const f32 thin = spacing[s.layer] / s.spacing;
            GpuSpecies g{};
            g.ground      = s.ground;
            g.density     = s.density * thin * thin;
            g.minScale    = s.minScale;
            g.maxScale    = s.maxScale;
            g.cosMaxSlope = s.cosSlope;
            g.minHeight   = s.minHeight;
            g.maxHeight   = s.maxHeight;
            g.minMoisture = s.minMoisture;
            g.maxMoisture = s.maxMoisture;
            g.clusterSize = s.clusterSize;
            g.clustering  = s.clustering;
            g.clearance   = 0.2f * s.spacing;
            g.inWater     = s.inWater ? 1u : 0u;
            g.layer       = s.layer;
            g.id          = i;
            g.salt        = i;
            species.push_back(g);
        }

        struct Run { u32 job, heights, weights, cells; };
        std::vector<GpuJob> jobs;
        std::vector<GpuBlocker> blockers;
        std::vector<Run> runs;
        struct Copy { u32 slot; u64 bytes; };
        std::vector<Copy> copies;
        const u32 frameSlot = m_device.frameSlot();
        for (const Dispatch& d : m_dispatch)
        {
            Work& w = m_work.at(d.tile);
            w.onGpu = true;
            const f64 cx = static_cast<f64>(w.x) * kTileSize, cz = static_cast<f64>(w.z) * kTileSize;
            const auto wrap = [](f64 v) { return static_cast<f32>(v - 4096.0 * std::floor(v / 4096.0)); };
            GpuJob j{};
            j.corner       = Vec2(static_cast<f32>(cx), static_cast<f32>(cz));
            j.base         = Vec2(wrap(m_corner.x + cx), wrap(m_corner.z + cz));
            j.species      = static_cast<u32>(species.size());
            j.slot         = d.slot;
            j.capacity     = kCapacity;
            j.firstBlocker = static_cast<u32>(blockers.size());
            for (const Blocker& b : m_blockers)
            {
                GpuBlocker g = b.shape;
                g.a = Vec2(static_cast<f32>(g.a.x - cx), static_cast<f32>(g.a.y - cz));
                g.b = Vec2(static_cast<f32>(g.b.x - cx), static_cast<f32>(g.b.y - cz));
                const f32 m = (std::max)(g.halfA, g.halfB) + 12.0f;   // the largest clearance
                if ((std::max)(g.a.x, g.b.x) < -m || (std::min)(g.a.x, g.b.x) > kTileSize + m || (std::max)(g.a.y, g.b.y) < -m || (std::min)(g.a.y, g.b.y) > kTileSize + m) continue;
                if (j.blockers == kMaxTileBlockers) break;
                blockers.push_back(g);
                ++j.blockers;
            }
            const u32 heights = m_device.uploadFrameStructured(w.ready->heights.data(), static_cast<u32>(w.ready->heights.size()));
            const u32 weights = m_device.uploadFrameStructured(w.ready->weights.data(), static_cast<u32>(w.ready->weights.size()));
            f64 bound = 1024.0;
            for (u32 l = 0; l < kLayers; ++l)
            {
                if (spacing[l] > 1e8f) continue;
                j.layer = l;
                j.salt  = 0x9E3779B9u * (l + 1);
                j.stamp = spacing[l] / m_stampSpacing;
                f32 density = 0.0f;
                for (const GpuSpecies& s : species) if (s.layer == l) density += s.density;
                bound += 1.15 * kStampPoints * (std::min)(density, 1.0f) * f64{ kTileSize } * kTileSize / (f64{ j.stamp } * j.stamp) + kStampPoints;
                runs.push_back({ static_cast<u32>(jobs.size()), heights, weights, static_cast<u32>(std::ceil(kTileSize / j.stamp)) + 1 });
                jobs.push_back(j);
            }
            copies.push_back({ d.slot, (std::min)(static_cast<u64>(bound), u64{ kCapacity }) * sizeof(Placed) });
            w.ready.reset();
        }
        m_reading[frameSlot] = m_dispatch;

        struct Data { RGBuffer out, counters; };
        const RGBuffer out = graph.importBuffer(m_out), counters = graph.importBuffer(m_counters);
        const Data& p = graph.addPass<Data>("Biome Placement", RGQueue::Graphics,
            [&](RGBuilder& b, Data& d) { b.computePass();
                d.out      = b.write(out, RGAccess::UnorderedAccess);
                d.counters = b.write(counters, RGAccess::UnorderedAccess);
                b.sideEffect();
            },
            [this, cb, runs, jobSrv = m_device.uploadFrameStructured(jobs.data(), static_cast<u32>(jobs.size())), speciesSrv = m_device.uploadFrameStructured(species.data(), static_cast<u32>(species.size())),
             blockerSrv = m_device.uploadFrameStructured(blockers.data(), static_cast<u32>(blockers.size()))](const Data& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_clear);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 c[2] = { ctx.uav(d.counters), 64 };
                cmd.setPushConstants(c, 2);
                cmd.dispatch(8);
                cmd.uavBarrier(ctx.buffer(d.counters).resource.Get());
                cmd.setPipeline(m_place);
                if (!cmd.hasValidPipeline()) return;
                for (const Run& r : runs)
                {
                    const u32 a[9] = { jobSrv, speciesSrv, m_device.get(m_stamp).srv, r.heights, r.weights, ctx.uav(d.out), ctx.uav(d.counters), r.job, blockerSrv };
                    cmd.setPushConstants(a, 9);
                    cmd.dispatch(r.cells, r.cells, kStampPoints / 64);
                }
            });
        struct CopyData { RGBuffer out, counters, dst; };
        const RGBuffer dst = graph.importBuffer(m_readback[frameSlot]);
        graph.addPass<CopyData>("Biome Readback", RGQueue::Graphics,
            [&](RGBuilder& b, CopyData& d) {
                d.out      = b.read(p.out, RGAccess::CopySource);
                d.counters = b.read(p.counters, RGAccess::CopySource);
                d.dst      = b.write(dst, RGAccess::CopyDest);
                b.sideEffect();
            },
            [copies](const CopyData& d, RGContext& ctx) {
                ctx.cmd.flushBarriers();
                ID3D12Resource* to = ctx.buffer(d.dst).resource.Get();
                ctx.cmd.native()->CopyBufferRegion(to, 0, ctx.buffer(d.counters).resource.Get(), 0, 256);
                for (const Copy& c : copies)
                {
                    const u64 at = u64{ c.slot } * kCapacity * sizeof(Placed);
                    ctx.cmd.native()->CopyBufferRegion(to, 256 + at, ctx.buffer(d.out).resource.Get(), at, c.bytes);
                }
            });
    }

    // ---- one view -----------------------------------------------------------------------------------
    void BiomeSystem::beginView(ImpostorFrame& f, const ImpostorSystem& impostors, const DVec3& renderOrigin) const
    {
        if (!m_active || !f.active || !m_records.isValid()) return;
        const Vec3 origin = (m_corner - renderOrigin).toFloat();
        for (u32 i = 0; i < m_species.size(); ++i)
        {
            const Species& s = m_species[i];
            if (s.impostor) (void)impostors.setGroup(f, i, s.mesh, s.material, s.parts > 1 ? s.more[s.parts - 2].material : s.material, origin, s.entity + 1, s.tree ? -s.wind : s.wind, s.detail, s.cullDistance, s.castShadows);
        }
        f.biomeRecordSrv = m_device.get(m_records).srv;
        f.biomeChunkSrv  = m_device.get(m_chunks).srv;
        for (const auto& [key, t] : m_tiles)
        {
            if (t.poolFirst == kInvalidIndex) continue;
            GpuImpostorChunk c{};
            c.center = t.data->bounds.xyz() + origin;
            c.radius = t.data->bounds.w;
            c.first  = t.poolFirst;
            c.count  = t.poolCount;
            f.biomeTiles.push_back(c);
            f.biomeRecords += t.poolCount * kChunk;
        }
    }

    std::array<BiomeSystem::SpeciesView, BiomeSystem::kMaxSpecies>& BiomeSystem::updateMeshes(u32 viewport, const DVec3& camera, const ImpostorFrame& f, bool meshShadows)
    {
        Meshes& v = m_views[viewport];
        if (v.key != m_key)
        {
            v = {};
            v.key = m_key;
        }
        v.frame = m_frame;
        const Vec3 eye = (camera - m_corner).toFloat();
        // Reach of an instance: factor * radius, no further than `most`.
        struct Reach { f32 factor, most; };
        std::array<Reach, kMaxSpecies> reach{};
        for (u32 i = 0; i < m_species.size(); ++i)
        {
            const Species& s = m_species[i];
            const bool impostor = f.active && s.impostor && m_assets.impostor(s.mesh, s.material) != nullptr;
            const f32 swap = f.swapScale * impostorDetail(packImpostorDetail(s.detail)) * 1.001f;
            reach[i] = impostor && !(meshShadows && s.castShadows) ? Reach{ swap, s.cullDistance } : Reach{ 1e6f, (std::min)(s.cullDistance, kMeshOnly) };
            if (impostor && meshShadows && s.castShadows) reach[i].most = (std::min)(s.cullDistance, (std::max)(kMeshOnly, swap * s.sphere.w * s.maxScale));
        }
        const auto wanted = [&](const GpuImpostorRecord& r, const Reach& l) {
            const f32 limit = (std::min)(l.factor * r.radius, l.most);
            return (r.center - eye).lengthSq() < limit * limit;
        };

        // Leave: out of reach, or the tile is gone.
        for (u32 i = 0; i < m_species.size(); ++i)
        {
            SpeciesView& sv = v.species[i];
            for (u32 k = 0; k < sv.slots.size(); ++k)
            {
                Slot& slot = sv.slots[k];
                if (slot.tile == 0) continue;
                const auto t = m_bySerial.find(slot.tile);
                if (t != m_bySerial.end() && wanted(t->second->data->records[slot.record], reach[i])) continue;
                if (const auto of = v.slotOf.find(slot.tile); of != v.slotOf.end()) of->second[slot.record] = kInvalidIndex;
                slot = {};
                sv.free.push_back(k);
            }
        }
        std::erase_if(v.slotOf, [&](const auto& s) { return !m_bySerial.contains(s.first); });

        // Enter.
        for (const auto& [key, t] : m_tiles)
        {
            const TileData& d = *t.data;
            const f32 away = (d.all.xyz() - eye).length() - d.all.w;
            std::vector<u32>* slotOf = nullptr;
            for (u32 i = 0; i < m_species.size(); ++i)
            {
                const Species& s = m_species[i];
                const Range& range = d.species[i];
                const f32 most = (std::min)(reach[i].factor * s.sphere.w * s.maxScale, reach[i].most);
                if (range.chunks == 0 || away > most) continue;
                SpeciesView& sv = v.species[i];
                for (u32 c = range.firstChunk; c < range.firstChunk + range.chunks; ++c)
                {
                    const GpuImpostorChunk& chunk = d.chunks[c];
                    if ((chunk.center - eye).length() - chunk.radius > most) continue;
                    for (u32 k = chunk.first; k < chunk.first + chunk.count; ++k)
                    {
                        if (!wanted(d.records[k], reach[i])) continue;
                        if (!slotOf)
                        {
                            slotOf = &v.slotOf[t.serial];
                            if (slotOf->empty()) slotOf->assign(d.records.size(), kInvalidIndex);
                        }
                        u32& at = (*slotOf)[k];
                        if (at != kInvalidIndex) continue;
                        if (sv.free.empty())
                        {
                            const u32 first = static_cast<u32>(sv.slots.size()), more = (std::max)(64u, first / 2);
                            sv.slots.resize(first + more);
                            for (u32 n = more; n-- > 0;) sv.free.push_back(first + n);
                        }
                        at = sv.free.back();
                        sv.free.pop_back();
                        sv.slots[at] = { t.serial, k };
                    }
                }
            }
        }
        std::erase_if(m_views, [&](const auto& o) { return m_frame - o.second.frame > 60; });  // closed viewports
        return v.species;
    }

    Mat4 BiomeSystem::instance(const Species& s, const Slot& slot, const DVec3& renderOrigin, Vec4& sphere) const
    {
        const GpuImpostorRecord& r = m_bySerial.at(slot.tile)->data->records[slot.record];
        const Vec3 origin = (m_corner - renderOrigin).toFloat();
        const Quat q = unpackRotation(r.rotation);
        const f32 size = r.radius / (std::max)(s.sphere.w, 1e-6f);
        sphere = Vec4(r.center + origin, r.radius);
        return Mat4::trs(sphere.xyz() - rotate(q, s.sphere.xyz() * size), q, { size, size, size });
    }
}
