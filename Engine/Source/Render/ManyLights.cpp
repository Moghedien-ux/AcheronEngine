#include "ManyLights.h"
#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Gfx/PipelineCache.h>
#include <algorithm>

namespace acheron::render::detail
{
    using namespace gfx;

    namespace
    {
        constexpr u32 kLightGridCells    = 32 * 12 * 32 * 4;  // == kLgCells in ManyLights.hlsli
        constexpr u32 kLightListCapacity = 1u << 21;          // == kLgListCapacity
        constexpr u32 kAtrousLevels      = 3;                 // 1, 2, 4 pixels
    }

    ManyLights::ManyLights(GfxDevice& device) : m_device(device)
    {
        PipelineCache& pc = device.pipelines();
        auto cs = [&](const char* name, const char* file, const char* entry) { return pc.createCompute({ name, { file, entry, "cs_6_6" } }); };
        m_gridClear    = cs("LightGrid.Clear", "World/LightGrid.hlsl", "LightGridClearCS");
        m_gridCount    = cs("LightGrid.Count", "World/LightGrid.hlsl", "LightGridCountCS");
        m_gridAlloc    = cs("LightGrid.Alloc", "World/LightGrid.hlsl", "LightGridAllocCS");
        m_gridFill     = cs("LightGrid.Fill", "World/LightGrid.hlsl", "LightGridFillCS");
        m_temporal     = cs("Restir.Temporal", "World/ReStir.hlsl", "RestirTemporalCS");
        m_spatial      = cs("Restir.Spatial", "World/ReStir.hlsl", "RestirSpatialCS");
        m_reference    = cs("Restir.Reference", "World/ReStir.hlsl", "RestirReferenceCS");
        m_composite    = cs("Restir.Composite", "World/ReStir.hlsl", "RestirCompositeCS");
        m_dualTemporal = cs("DenoiseDual.Temporal", "World/DenoiseDual.hlsl", "DualTemporalCS");
        m_dualAtrous   = cs("DenoiseDual.Atrous", "World/DenoiseDual.hlsl", "DualAtrousCS");
    }

    ManyLights::~ManyLights()
    {
        releaseViews();
        for (PipelineHandle h : { m_gridClear, m_gridCount, m_gridAlloc, m_gridFill, m_temporal, m_spatial, m_reference, m_composite, m_dualTemporal, m_dualAtrous })
            m_device.pipelines().destroy(h);
    }

    bool ManyLights::ready() const
    {
        for (PipelineHandle h : { m_gridClear, m_gridCount, m_gridAlloc, m_gridFill, m_temporal, m_spatial, m_reference, m_composite, m_dualTemporal, m_dualAtrous })
            if (!h.isValid() || m_device.pipelines().get(h) == nullptr) return false;
        return true;
    }

    void ManyLights::release(View& v)
    {
        for (auto* set : { &v.reservoir, &v.surface, &v.diffuse, &v.specular, &v.length })
            for (gfx::TextureHandle& t : *set)
            {
                if (t.isValid()) m_device.destroy(t);
                t = {};
            }
        v.width = v.height = 0;
        v.written = false;
    }

    void ManyLights::releaseViews()
    {
        for (auto& [id, v] : m_views) release(v);
        m_views.clear();
    }

    LightGridBuffers ManyLights::addGridPasses(RenderGraph& graph, const WorldViewCB& cb, gfx::RGBuffer combinedLights)
    {
        struct GridData { RGBuffer grid, cursor, list; };
        const GridData& g = graph.addPass<GridData>("Light Grid", RGQueue::Graphics,
            [&](RGBuilder& b, GridData& d) {
                b.computePass();
                if (combinedLights.isValid()) b.read(combinedLights);
                d.grid   = b.write(b.createBuffer("LightGrid.Cells", { u64{ kLightGridCells } * 8, 8 }), RGAccess::UnorderedAccess);
                d.cursor = b.write(b.createBuffer("LightGrid.Cursor", { u64{ kLightGridCells + 1 } * 4, 4 }), RGAccess::UnorderedAccess);
                d.list   = b.write(b.createBuffer("LightGrid.List", { u64{ kLightListCapacity } * 4, 4 }), RGAccess::UnorderedAccess);
            },
            [this, cb](const GridData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                const u32 a[3] = { ctx.uav(d.grid), ctx.uav(d.cursor), ctx.uav(d.list) };
                const u32 lightGroups = (cb.manyLightCount + 63) / 64;
                const std::pair<PipelineHandle, u32> steps[4] = { { m_gridClear, (kLightGridCells + 1 + 63) / 64 }, { m_gridCount, lightGroups },
                                                                  { m_gridAlloc, (kLightGridCells + 63) / 64 }, { m_gridFill, lightGroups } };
                for (const auto& [pso, groups] : steps)
                {
                    cmd.setPipeline(pso);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    cmd.setPushConstants(a, 3);
                    cmd.dispatch(groups);
                    cmd.uavBarrier(ctx.buffer(d.cursor).resource.Get());
                    cmd.uavBarrier(ctx.buffer(d.grid).resource.Get());
                }
            });
        return { g.grid, g.list };
    }

    ManyLightsSurface ManyLights::beginView(RenderGraph& graph, u32 viewportId, u32 width, u32 height, u32 frame, bool cut, u64 lightLayout)
    {
        View& v = m_views[viewportId];
        if (v.width != width || v.height != height)
        {
            release(v);
            TextureDesc td{};
            td.width  = width;
            td.height = height;
            td.usage  = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess;
            auto make = [&](std::array<gfx::TextureHandle, 2>& pair, DXGI_FORMAT format, const char* name) {
                td.format = format;
                td.name   = name;
                for (gfx::TextureHandle& t : pair) t = m_device.createTexture(td);
            };
            make(v.reservoir, DXGI_FORMAT_R32G32_UINT, "Restir.Reservoir");
            make(v.surface, DXGI_FORMAT_R32G32_UINT, "Restir.Surface");
            make(v.diffuse, DXGI_FORMAT_R16G16B16A16_FLOAT, "Restir.Diffuse");
            make(v.specular, DXGI_FORMAT_R16G16B16A16_FLOAT, "Restir.Specular");
            make(v.length, DXGI_FORMAT_R8_UNORM, "Restir.Length");
            v.width  = width;
            v.height = height;
        }
        v.historyValid    = v.written && !cut && v.lastFrame + 1 == frame;
        v.reservoirsValid = v.historyValid && v.lightLayout == lightLayout;  // reservoirs store light indices
        v.index ^= 1;
        v.lastFrame   = frame;
        v.lightLayout = lightLayout;
        v.written     = true;
        ManyLightsSurface s{};
        s.surface = graph.importTexture(v.surface[v.index]);
        return s;  // albedo: transient, created by the resolve pass
    }

    RGTexture ManyLights::addLightingPasses(RenderGraph& graph, const WorldViewCB& cb, u32 viewportId, const ManyLightsSurface& surface, const ManyLightsInputs& in)
    {
        View& v = m_views[viewportId];
        const u32 width = v.width, height = v.height, gx = (width + 7) / 8, gy = (height + 7) / 8;
        const u32 cur = v.index, prev = v.index ^ 1;
        RGTextureDesc td{};
        td.width  = width;
        td.height = height;
        const RGTexture prevRes = graph.importTexture(v.reservoir[prev]), prevSurf = graph.importTexture(v.surface[prev]);
        const RGTexture curRes = graph.importTexture(v.reservoir[cur]);

        struct TemporalData { RGTexture surf, albedo, depth, velocity, prevRes, prevSurf, res; RGBuffer grid, list; };
        const TemporalData& t = graph.addPass<TemporalData>("ReSTIR Temporal", RGQueue::Graphics,
            [&](RGBuilder& b, TemporalData& d) {
                b.computePass();
                d.surf     = b.read(surface.surface);
                d.albedo   = b.read(surface.albedo);
                d.depth    = b.read(in.depth);
                d.velocity = b.read(in.velocity);
                d.prevRes  = b.read(prevRes);
                d.prevSurf = b.read(prevSurf);
                d.grid     = b.read(in.lights.grid);
                d.list     = b.read(in.lights.list);
                td.format  = DXGI_FORMAT_R32G32_UINT;
                d.res      = b.write(b.createTexture("RestirReservoir", td), RGAccess::UnorderedAccess);
            },
            [this, cb = WorldViewCB(cb), gx, gy, valid = v.reservoirsValid](const TemporalData& d, RGContext& ctx) mutable {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_temporal);
                if (!cmd.hasValidPipeline()) return;
                cb.lightGridSrv = ctx.srv(d.grid);
                cb.lightListSrv = ctx.srv(d.list);
                cmd.setViewConstants(cb);
                const u32 a[8] = { ctx.srv(d.surf), ctx.srv(d.albedo), ctx.srv(d.depth), ctx.srv(d.velocity), ctx.srv(d.prevRes), ctx.srv(d.prevSurf),
                                   ctx.uav(d.res), valid ? 1u : 0u };
                cmd.setPushConstants(a, 8);
                cmd.dispatch(gx, gy);
            });

        struct SpatialData { RGTexture surf, albedo, depth, res, outRes, diffuse, specular; RGBuffer grid, list, tlas; };
        const SpatialData& s = graph.addPass<SpatialData>(in.reference ? "ReSTIR Reference" : "ReSTIR Spatial + Rays", RGQueue::Graphics,
            [&](RGBuilder& b, SpatialData& d) {
                b.computePass();
                d.surf     = b.read(surface.surface);
                d.albedo   = b.read(surface.albedo);
                d.depth    = b.read(in.depth);
                d.res      = b.read(t.res);
                d.grid     = b.read(in.lights.grid);
                d.list     = b.read(in.lights.list);
                d.tlas     = b.read(in.tlas, RGAccess::AccelerationStructure);
                d.outRes   = b.write(curRes, RGAccess::UnorderedAccess);
                td.format  = DXGI_FORMAT_R16G16B16A16_FLOAT;
                d.diffuse  = b.write(b.createTexture("RestirDiffuse", td), RGAccess::UnorderedAccess);
                d.specular = b.write(b.createTexture("RestirSpecular", td), RGAccess::UnorderedAccess);
            },
            [this, cb = WorldViewCB(cb), gx, gy, neighbours = in.neighbours, unbiased = in.unbiased, pso = in.reference ? m_reference : m_spatial](const SpatialData& d, RGContext& ctx) mutable {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(pso);
                if (!cmd.hasValidPipeline()) return;
                cb.lightGridSrv = ctx.srv(d.grid);
                cb.lightListSrv = ctx.srv(d.list);
                cb.tlasSrv      = ctx.srv(d.tlas);
                cmd.setViewConstants(cb);
                const u32 a[9] = { ctx.srv(d.surf), ctx.srv(d.albedo), ctx.srv(d.depth), ctx.srv(d.res), ctx.uav(d.outRes), ctx.uav(d.diffuse), ctx.uav(d.specular), neighbours, unbiased ? 1u : 0u };
                cmd.setPushConstants(a, 9);
                cmd.dispatch(gx, gy);
            });

        RGTexture diffuse = s.diffuse, specular = s.specular;
        if (in.denoise)
        {
            const RGTexture histD = graph.importTexture(v.diffuse[prev]), histS = graph.importTexture(v.specular[prev]), histL = graph.importTexture(v.length[prev]);
            const RGTexture curD = graph.importTexture(v.diffuse[cur]), curS = graph.importTexture(v.specular[cur]), curL = graph.importTexture(v.length[cur]);
            struct DualTemporalData { RGTexture rawD, rawS, surf, depth, velocity, prevSurf, prevRes, histD, histS, histL, outD, outS, outL; };
            const DualTemporalData& dt = graph.addPass<DualTemporalData>("ReSTIR Denoise Temporal", RGQueue::Graphics,
                [&](RGBuilder& b, DualTemporalData& d) {
                    b.computePass();
                    d.rawD     = b.read(s.diffuse);
                    d.rawS     = b.read(s.specular);
                    d.surf     = b.read(surface.surface);
                    d.depth    = b.read(in.depth);
                    d.velocity = b.read(in.velocity);
                    d.prevSurf = b.read(prevSurf);
                    d.prevRes  = b.read(prevRes);
                    d.histD    = b.read(histD);
                    d.histS    = b.read(histS);
                    d.histL    = b.read(histL);
                    td.format  = DXGI_FORMAT_R16G16B16A16_FLOAT;
                    // History is the accumulation before the spatial filter. Feeding the first a-trous level back (SVGF)
                    // filters the image again every frame, which carves steps into smooth falloffs and wipes normal maps.
                    d.outD     = b.write(curD, RGAccess::UnorderedAccess);
                    d.outS     = b.write(curS, RGAccess::UnorderedAccess);
                    d.outL     = b.write(curL, RGAccess::UnorderedAccess);
                },
                [this, cb, gx, gy, valid = v.historyValid](const DualTemporalData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    cmd.setPipeline(m_dualTemporal);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    const u32 a[14] = { ctx.srv(d.rawD), ctx.srv(d.rawS), ctx.srv(d.surf), ctx.srv(d.depth), ctx.srv(d.velocity), ctx.srv(d.prevSurf), ctx.srv(d.prevRes),
                                        ctx.srv(d.histD), ctx.srv(d.histS), ctx.srv(d.histL), ctx.uav(d.outD), ctx.uav(d.outS), ctx.uav(d.outL), valid ? 1u : 0u };
                    cmd.setPushConstants(a, 14);
                    cmd.dispatch(gx, gy);
                });
            diffuse  = dt.outD;
            specular = dt.outS;
            struct DualAtrousData { RGTexture inD, inS, surf, depth, outD, outS; };
            for (u32 level = 0; level < kAtrousLevels; ++level)
            {
                const DualAtrousData& da = graph.addPass<DualAtrousData>("ReSTIR Denoise Spatial", RGQueue::Graphics,
                    [&](RGBuilder& b, DualAtrousData& d) {
                        b.computePass();
                        d.inD   = b.read(diffuse);
                        d.inS   = b.read(specular);
                        d.surf  = b.read(surface.surface);
                        d.depth = b.read(in.depth);
                        d.outD  = b.write(b.createTexture("RestirLevelDiffuse", td), RGAccess::UnorderedAccess);
                        d.outS  = b.write(b.createTexture("RestirLevelSpecular", td), RGAccess::UnorderedAccess);
                    },
                    [this, cb, gx, gy, level](const DualAtrousData& d, RGContext& ctx) {
                        CommandList& cmd = ctx.cmd;
                        cmd.setPipeline(m_dualAtrous);
                        if (!cmd.hasValidPipeline()) return;
                        cmd.setViewConstants(cb);
                        const u32 a[7] = { ctx.srv(d.inD), ctx.srv(d.inS), ctx.srv(d.surf), ctx.srv(d.depth), ctx.uav(d.outD), ctx.uav(d.outS), 1u << level };
                        cmd.setPushConstants(a, 7);
                        cmd.dispatch(gx, gy);
                    });
                diffuse  = da.outD;
                specular = da.outS;
            }
        }

        struct CompositeData { RGTexture surf, albedo, depth, diffuse, specular, color; };
        const CompositeData& c = graph.addPass<CompositeData>("ReSTIR Composite", RGQueue::Graphics,
            [&](RGBuilder& b, CompositeData& d) {
                b.computePass();
                d.surf     = b.read(surface.surface);
                d.albedo   = b.read(surface.albedo);
                d.depth    = b.read(in.depth);
                d.diffuse  = b.read(diffuse);
                d.specular = b.read(specular);
                d.color    = b.write(in.color, RGAccess::UnorderedAccess);
            },
            [this, cb, gx, gy](const CompositeData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_composite);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[6] = { ctx.srv(d.surf), ctx.srv(d.albedo), ctx.srv(d.depth), ctx.srv(d.diffuse), ctx.srv(d.specular), ctx.uav(d.color) };
                cmd.setPushConstants(a, 6);
                cmd.dispatch(gx, gy);
            });
        return c.color;
    }
}
