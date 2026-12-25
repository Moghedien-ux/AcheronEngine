#include <Acheron/World/TerrainGenerator.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Content/TerrainTiles.h>
#include <Acheron/Content/TextureCooker.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Gfx/PipelineCache.h>
#include <Acheron/Gfx/UploadManager.h>
#include <algorithm>
#include <bit>
#include <chrono>
#include <vector>

namespace acheron::world
{
    using namespace gfx;
    using namespace content;

    namespace
    {
        constexpr u64 kVersion = 1;       // of TerrainGen.hlsl and this file: raise it when the result changes
        constexpr f32 kFinestCell = 4.0f; // m, the last erosion grid
        constexpr u32 kStages = 3;        // erosion grids, each twice as fine
        constexpr u32 kIterations[kStages] = { 1400, 420, 160 };
        constexpr u32 kPerSubmit = 20;

        struct GenParams  // == TerrainGen.hlsl
        {
            u32 seed, worldQuads, grid;
            f32 cell, maxHeight, featureSize, detail, snowLine, dt, rain, erode, talus;
            i32 regionX, regionZ;
            u32 regionSide, splatSide;
            i32 splatX, splatZ;
            u32 mapSrv, layerSrv;
        };
        static_assert(sizeof(GenParams) == 80);
    }

    u64 TerrainSettings::key() const
    {
        const u32 v[] = { tilesPerSide, seed, std::bit_cast<u32>(maxHeight), std::bit_cast<u32>(featureSize), std::bit_cast<u32>(erosion), std::bit_cast<u32>(detail), std::bit_cast<u32>(snowLine) };
        const u64 k = content::hashBytes(v, sizeof(v), kVersion);
        return mapHash ? content::hashBytes(&mapHash, sizeof(mapHash), k) : k;
    }

    std::filesystem::path terrainCacheFile(u64 key) { return derivedDataDirectory() / L"Terrain" / std::format("{:016x}.achterrain", key); }

    struct TerrainGenerator::Impl
    {
        GfxDevice& device;
        TerrainSettings s;
        std::filesystem::path file;
        std::string error;
        TerrainWriter writer;

        PipelineHandle base, flux, erode, move, refine, samples, layers, delta;
        gfx::TextureHandle map{}, layerMap{};  // T16.8
        struct Grid { gfx::TextureHandle a, b, f; };
        Grid grid[2]{};         // ping-pong of the current stage
        u32 current{ 0 }, stage{ 0 }, iteration{ 0 };
        bool started{ false }, finished{ false };

        struct Region { BufferHandle heights, splat, heightsBack, splatBack; SyncPoint sync{}; u32 rx{ 0 }, rz{ 0 }; bool pending{ false }; };
        Region region[2]{};     // the GPU makes one while the CPU compresses the other
        u32 nextRegion{ 0 }, doneRegions{ 0 };
        i32 lowest{ INT32_MAX }, highest{ INT32_MIN };  // height steps
        std::chrono::steady_clock::time_point begin{ std::chrono::steady_clock::now() };

        Impl(GfxDevice& d, const TerrainSettings& settings, std::filesystem::path f)
            : device(d), s(settings), file(std::move(f)), writer(file, settings.tilesPerSide, settings.key(), d.jobSystem()) {}

        [[nodiscard]] u32 regionsPerSide() const { return s.tilesPerSide / kTerrainRegionTiles; }
        [[nodiscard]] u32 gridOf(u32 st) const { return static_cast<u32>(static_cast<f32>(s.tilesPerSide * kTerrainQuads) * kTerrainSpacing / kFinestCell) >> (kStages - 1 - st); }

        Grid makeGrid(u32 size)
        {
            const auto make = [&](DXGI_FORMAT format, const char* name) {
                TextureDesc td{};
                td.width  = size;
                td.height = size;
                td.format = format;
                td.usage  = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess;
                td.name   = name;
                return device.createTexture(td);
            };
            return { make(DXGI_FORMAT_R32_FLOAT, "TerrainGen.Bed"), make(DXGI_FORMAT_R32G32B32A32_FLOAT, "TerrainGen.Water"), make(DXGI_FORMAT_R32G32B32A32_FLOAT, "TerrainGen.Flux") };
        }
        void destroy(Grid& g)
        {
            for (gfx::TextureHandle* t : { &g.a, &g.b, &g.f })
            {
                if (t->isValid()) device.destroy(*t);
                *t = {};
            }
        }

        [[nodiscard]] GenParams params() const
        {
            GenParams p{};
            p.seed        = s.seed;
            p.worldQuads  = s.tilesPerSide * kTerrainQuads;
            p.grid        = gridOf(stage);
            p.cell        = kFinestCell * static_cast<f32>(1u << (kStages - 1 - stage));
            p.maxHeight   = s.maxHeight;
            p.featureSize = s.featureSize;
            p.detail      = s.detail;
            p.snowLine    = s.snowLine;
            p.dt          = 0.12f * p.cell;
            p.rain        = 2.0e-4f;
            p.erode       = 0.6f * s.erosion;
            p.talus       = 0.95f;
            p.regionSide  = kTerrainRegionSide;
            p.splatSide   = kTerrainSplatRegionSide;
            p.mapSrv      = map.isValid() ? device.get(map).srv : kInvalidIndex;
            p.layerSrv    = layerMap.isValid() ? device.get(layerMap).srv : kInvalidIndex;
            return p;
        }

        // T16.8: the pictures; the simulation then only runs on the finest grid.
        void loadMaps()
        {
            if (s.heightmap.empty()) return;
            std::vector<u16> heights;
            std::vector<u8> weights;
            u32 side = 0, w = 0, h = 0;
            if (!decodeHeightFile(s.heightmap, heights, side)) { error = std::format("'{}' is not a square grey picture or .r16 file", s.heightmap); return; }
            if (!s.layerMap.empty() && !decodeImageFile(s.layerMap, weights, w, h)) { error = std::format("'{}' cannot be read", s.layerMap); return; }
            const auto make = [&](DXGI_FORMAT format, u32 tw, u32 th, const void* data, u32 pitch, const char* name) {
                TextureDesc td{};
                td.width  = tw;
                td.height = th;
                td.format = format;
                td.usage  = TextureUsage::ShaderResource;
                td.name   = name;
                const gfx::TextureHandle t = device.createTexture(td);
                const SubresourceData sub{ data, pitch, static_cast<u64>(pitch) * th };
                device.uploads().uploadTexture(t, { &sub, 1 });
                return t;
            };
            map = make(DXGI_FORMAT_R16_UNORM, side, side, heights.data(), side * 2, "TerrainGen.HeightMap");
            if (!weights.empty()) layerMap = make(DXGI_FORMAT_R8G8B8A8_UNORM, w, h, weights.data(), w * 4, "TerrainGen.LayerMap");
            device.graphicsQueue().waitFor(device.uploads().flush());  // the simulation may start before the next frame does it
            stage = kStages - 1;
        }

        void read(CommandList& cmd, gfx::TextureHandle t) { cmd.transition(t, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE); }
        void write(CommandList& cmd, gfx::TextureHandle t) { cmd.transition(t, D3D12_RESOURCE_STATE_UNORDERED_ACCESS); cmd.uavBarrier(device.get(t).resource.Get()); }
        [[nodiscard]] u32 srv(gfx::TextureHandle t) const { return device.get(t).srv; }
        [[nodiscard]] u32 uav(gfx::TextureHandle t) const { return device.get(t).uav(); }

        bool simulate(CommandList& cmd)
        {
            CommandQueue& queue = device.graphicsQueue();
            (void)queue;
            const auto dispatch = [&](PipelineHandle pso, std::initializer_list<u32> push, u32 size) {
                cmd.setPipeline(pso);
                cmd.setPassConstants(params());
                cmd.setPushConstants(push.begin(), static_cast<u32>(push.size()));
                cmd.dispatch((size + 7) / 8, (size + 7) / 8);
            };
            const u32 size = gridOf(stage);
            if (!started)
            {
                started = true;
                grid[0] = makeGrid(size);
                grid[1] = makeGrid(size);
                for (gfx::TextureHandle t : { grid[0].a, grid[0].b, grid[0].f }) write(cmd, t);
                dispatch(base, { uav(grid[0].a), uav(grid[0].b), uav(grid[0].f) }, size);
            }
            const u32 iterations = s.erosion > 0.0f ? kIterations[stage] : 0u;
            for (u32 i = 0; i < kPerSubmit && iteration < iterations; ++i, ++iteration)
            {
                Grid &from = grid[current], &to = grid[current ^ 1];
                read(cmd, from.a); read(cmd, from.b); read(cmd, from.f); write(cmd, to.f);
                dispatch(flux, { srv(from.a), srv(from.b), srv(from.f), uav(to.f) }, size);
                read(cmd, to.f); write(cmd, to.a); write(cmd, to.b);
                dispatch(erode, { srv(from.a), srv(from.b), srv(to.f), uav(to.a), uav(to.b) }, size);
                read(cmd, to.a); read(cmd, to.b); write(cmd, from.a); write(cmd, from.b);
                dispatch(move, { srv(to.a), srv(to.b), srv(to.f), uav(from.a), uav(from.b) }, size);
                std::swap(from.f, to.f);  // A and B are back in `from`
            }
            if (iteration < iterations) return false;
            if (stage + 1 == kStages)
            {
                if (map.isValid())  // keep what the erosion changed: the picture itself is finer than the grid
                {
                    Grid &from = grid[current], &to = grid[current ^ 1];
                    read(cmd, from.a); write(cmd, to.a);
                    dispatch(delta, { srv(from.a), uav(to.a) }, size);
                    std::swap(from.a, to.a);
                }
                read(cmd, grid[current].a);
                read(cmd, grid[current].b);
                destroy(grid[current ^ 1]);
                return true;
            }
            ++stage;
            iteration = 0;
            Grid next[2] = { makeGrid(gridOf(stage)), makeGrid(gridOf(stage)) };
            const Grid from = grid[current];
            read(cmd, from.a); read(cmd, from.b); read(cmd, from.f);
            for (gfx::TextureHandle t : { next[0].a, next[0].b, next[0].f }) write(cmd, t);
            dispatch(refine, { srv(from.a), srv(from.b), srv(from.f), uav(next[0].a), uav(next[0].b), uav(next[0].f) }, gridOf(stage));
            destroy(grid[0]);  // released once the GPU is done with them
            destroy(grid[1]);
            grid[0] = next[0];
            grid[1] = next[1];
            current = 0;
            return false;
        }

        void makeRegion(Region& r, u32 index)
        {
            const usize heightBytes = usize{ kTerrainRegionSide } * kTerrainRegionSide * 4, splatBytes = usize{ kTerrainSplatRegionSide } * kTerrainSplatRegionSide * 4;
            if (!r.heights.isValid())
            {
                const auto make = [&](usize bytes, bool back, const char* name) {
                    BufferDesc bd{};
                    bd.size   = bytes;
                    bd.stride = back ? 0u : 4u;
                    bd.usage  = back ? BufferUsage::None : BufferUsage::UnorderedAccess;
                    bd.memory = back ? MemoryType::Readback : MemoryType::GpuOnly;
                    bd.name   = name;
                    return device.createBuffer(bd);
                };
                r.heights     = make(heightBytes, false, "TerrainGen.Heights");
                r.splat       = make(splatBytes, false, "TerrainGen.Layers");
                r.heightsBack = make(heightBytes, true, "TerrainGen.HeightsReadback");
                r.splatBack   = make(splatBytes, true, "TerrainGen.LayersReadback");
            }
            r.rx = index % regionsPerSide();
            r.rz = index / regionsPerSide();
            GenParams p = params();
            const i32 quads = static_cast<i32>(kTerrainRegionTiles * kTerrainQuads);
            p.regionX = static_cast<i32>(r.rx) * quads - static_cast<i32>(kTerrainRegionMargin);
            p.regionZ = static_cast<i32>(r.rz) * quads - static_cast<i32>(kTerrainRegionMargin);
            p.splatX  = static_cast<i32>(r.rx) * quads / 2 - static_cast<i32>(kTerrainSplatRegionMargin);
            p.splatZ  = static_cast<i32>(r.rz) * quads / 2 - static_cast<i32>(kTerrainSplatRegionMargin);
            CommandQueue& queue = device.graphicsQueue();
            CommandList& cmd = *queue.acquireList();
            cmd.beginEvent("Terrain Region");
            const Grid& g = grid[current];
            cmd.transition(r.heights, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            cmd.transition(r.splat, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            cmd.setPipeline(samples);
            cmd.setPassConstants(p);
            const u32 a[2] = { srv(g.a), device.get(r.heights).uav };
            cmd.setPushConstants(a, 2);
            cmd.dispatch((kTerrainRegionSide + 7) / 8, (kTerrainRegionSide + 7) / 8);
            cmd.setPipeline(layers);
            cmd.setPassConstants(p);
            const u32 b[3] = { srv(g.a), srv(g.b), device.get(r.splat).uav };
            cmd.setPushConstants(b, 3);
            cmd.dispatch((kTerrainSplatRegionSide + 7) / 8, (kTerrainSplatRegionSide + 7) / 8);
            cmd.transition(r.heights, D3D12_RESOURCE_STATE_COPY_SOURCE);
            cmd.transition(r.splat, D3D12_RESOURCE_STATE_COPY_SOURCE);
            cmd.flushBarriers();
            cmd.copyBuffer(device.get(r.heightsBack).resource.Get(), 0, device.get(r.heights).resource.Get(), 0, heightBytes);
            cmd.copyBuffer(device.get(r.splatBack).resource.Get(), 0, device.get(r.splat).resource.Get(), 0, splatBytes);
            cmd.endEvent();
            r.sync    = queue.submit(&cmd);
            r.pending = true;
        }
    };

    TerrainGenerator::TerrainGenerator(GfxDevice& device, const TerrainSettings& settings, std::filesystem::path file)
        : m(std::make_unique<Impl>(device, settings, std::move(file)))
    {
        PipelineCache& pc = device.pipelines();
        const auto cs = [&](const char* name, const char* entry) { return pc.createCompute({ name, { "World/TerrainGen.hlsl", entry, "cs_6_6" } }); };
        m->base    = cs("TerrainGen.Base", "TerrainBaseCS");
        m->flux    = cs("TerrainGen.Flux", "TerrainFluxCS");
        m->erode   = cs("TerrainGen.Erode", "TerrainErodeCS");
        m->move    = cs("TerrainGen.Move", "TerrainMoveCS");
        m->refine  = cs("TerrainGen.Refine", "TerrainRefineCS");
        m->samples = cs("TerrainGen.Samples", "TerrainSamplesCS");
        m->layers  = cs("TerrainGen.Layers", "TerrainLayersCS");
        m->delta   = cs("TerrainGen.Delta", "TerrainDeltaCS");
        m->loadMaps();
        for (const PipelineHandle p : { m->delta, m->base, m->flux, m->erode, m->move, m->refine, m->samples, m->layers })
            if (!pc.isReady(p)) m->error = "a generator shader does not compile";
    }

    TerrainGenerator::~TerrainGenerator()
    {
        for (auto& r : m->region)
        {
            if (r.pending) m->device.graphicsQueue().cpuWait(r.sync.value);
            for (const BufferHandle b : { r.heights, r.splat, r.heightsBack, r.splatBack })
                if (b.isValid()) m->device.destroy(b);
        }
        m->destroy(m->grid[0]);
        m->destroy(m->grid[1]);
        for (const gfx::TextureHandle t : { m->map, m->layerMap }) if (t.isValid()) m->device.destroy(t);
        PipelineCache& pc = m->device.pipelines();
        for (const PipelineHandle p : { m->delta, m->base, m->flux, m->erode, m->move, m->refine, m->samples, m->layers }) pc.destroy(p);
    }

    const std::string& TerrainGenerator::error() const noexcept { return m->error; }

    f32 TerrainGenerator::progress() const noexcept
    {
        u32 total = 0, done = m->iteration;
        for (u32 i = 0; i < kStages; ++i) { total += kIterations[i]; if (i < m->stage) done += kIterations[i]; }
        const f32 regions = static_cast<f32>(m->doneRegions) / static_cast<f32>(m->regionsPerSide() * m->regionsPerSide());
        return m->finished ? 0.5f + 0.5f * regions : 0.5f * static_cast<f32>(done) / static_cast<f32>(total);
    }

    bool TerrainGenerator::step(f64 budgetMs)
    {
        using Clock = std::chrono::steady_clock;
        const auto start = Clock::now();
        const auto spent = [&] { return std::chrono::duration<f64, std::milli>(Clock::now() - start).count(); };
        if (!m->error.empty()) return true;
        CommandQueue& queue = m->device.graphicsQueue();
        while (!m->finished)
        {
            CommandList& cmd = *queue.acquireList();
            cmd.beginEvent("Terrain Erosion");
            m->finished = m->simulate(cmd);
            cmd.endEvent();
            queue.cpuWait(queue.submit(&cmd).value);
            if (m->finished) ACH_LOG_INFO("Terrain", "Erosion on a {}x{} grid done after {:.1f} s", m->gridOf(m->stage), m->gridOf(m->stage), std::chrono::duration<f64>(Clock::now() - m->begin).count());
            if (spent() >= budgetMs) return false;
        }
        const u32 total = m->regionsPerSide() * m->regionsPerSide();
        while (m->doneRegions < total)
        {
            for (auto& r : m->region)
                if (!r.pending && m->nextRegion < total) m->makeRegion(r, m->nextRegion++);
            Impl::Region& r = m->region[m->doneRegions & 1];
            queue.cpuWait(r.sync.value);
            const i32* heights = reinterpret_cast<const i32*>(m->device.get(r.heightsBack).mapped);
            const auto [lo, hi] = std::minmax_element(heights, heights + usize{ kTerrainRegionSide } * kTerrainRegionSide);
            m->lowest  = (std::min)(m->lowest, *lo);
            m->highest = (std::max)(m->highest, *hi);
            m->writer.addRegion(r.rx, r.rz, heights, reinterpret_cast<const u32*>(m->device.get(r.splatBack).mapped));
            r.pending = false;
            ++m->doneRegions;
            if (spent() >= budgetMs && m->doneRegions < total) return false;
        }
        if (m->writer.finish(m->error))
        {
            std::error_code ec;
            ACH_LOG_INFO("Terrain", "Generated {} km of terrain in {:.1f} s: {:.0f} m to {:.0f} m, {:.0f} MB in '{}'", m->s.tilesPerSide / 8, std::chrono::duration<f64>(Clock::now() - m->begin).count(),
                         static_cast<f32>(m->lowest) * kTerrainHeightStep, static_cast<f32>(m->highest) * kTerrainHeightStep,
                         static_cast<f64>(std::filesystem::file_size(m->file, ec)) / 1048576.0, m->file.string());
        }
        return true;
    }
}
