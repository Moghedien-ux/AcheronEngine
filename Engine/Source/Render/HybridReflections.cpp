#include "HybridReflections.h"
#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Gfx/PipelineCache.h>
#include <algorithm>

namespace acheron::render::detail
{
    using namespace gfx;

    namespace
    {
        constexpr u32 kPyramidLevels = 6;  // == kRfMaxLevel in Reflections.hlsl
        constexpr u32 kAtrousLevels  = 2;  // 1, 2 pixels
        constexpr u64 kTileArgs      = 12; // byte offset of the tile dispatch in the counter buffer
    }

    HybridReflections::HybridReflections(GfxDevice& device) : m_device(device)
    {
        PipelineCache& pc = device.pipelines();
        auto cs = [&](const char* name, const char* entry) { return pc.createCompute({ name, { "World/Reflections.hlsl", entry, "cs_6_6" } }); };
        m_pyramid   = cs("Reflections.Pyramid", "ReflPyramidCS");
        m_init      = cs("Reflections.Init", "ReflInitCS");
        m_classify  = cs("Reflections.Classify", "ReflClassifyCS");
        m_args      = cs("Reflections.Args", "ReflArgsCS");
        m_trace     = cs("Reflections.Trace", "ReflTraceCS");
        m_rays      = cs("Reflections.Rays", "ReflRaysCS");
        m_resolve   = cs("Reflections.Resolve", "ReflResolveCS");
        m_temporal  = cs("Reflections.Temporal", "ReflTemporalCS");
        m_atrous    = cs("Reflections.Atrous", "ReflAtrousCS");
        m_composite = cs("Reflections.Composite", "ReflCompositeCS");
    }

    HybridReflections::~HybridReflections()
    {
        releaseViews();
        for (PipelineHandle h : { m_pyramid, m_init, m_classify, m_args, m_trace, m_rays, m_resolve, m_temporal, m_atrous, m_composite })
            m_device.pipelines().destroy(h);
    }

    bool HybridReflections::ready() const
    {
        for (PipelineHandle h : { m_pyramid, m_init, m_classify, m_args, m_trace, m_rays, m_resolve, m_temporal, m_atrous, m_composite })
            if (!h.isValid() || m_device.pipelines().get(h) == nullptr) return false;
        return true;
    }

    void HybridReflections::release(View& v)
    {
        for (auto* set : { &v.surface, &v.radiance, &v.length })
            for (gfx::TextureHandle& t : *set)
            {
                if (t.isValid()) m_device.destroy(t);
                t = {};
            }
        v.width = v.height = 0;
        v.written = false;
    }

    void HybridReflections::releaseViews()
    {
        for (auto& [id, v] : m_views) release(v);
        m_views.clear();
    }

    RGTexture HybridReflections::beginView(RenderGraph& graph, u32 viewportId, u32 width, u32 height, u32 frame, bool cut)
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
            make(v.surface, DXGI_FORMAT_R32G32_UINT, "Reflections.Surface");
            make(v.radiance, DXGI_FORMAT_R16G16B16A16_FLOAT, "Reflections.History");
            make(v.length, DXGI_FORMAT_R8_UNORM, "Reflections.Length");
            v.width  = width;
            v.height = height;
        }
        v.historyValid = v.written && !cut && v.lastFrame + 1 == frame;
        v.index ^= 1;
        v.lastFrame = frame;
        v.written   = true;
        return graph.importTexture(v.surface[v.index]);
    }

    RGTexture HybridReflections::addPasses(RenderGraph& graph, const WorldViewCB& cb, u32 viewportId, const ReflectionInputs& in)
    {
        View& v = m_views[viewportId];
        const u32 width = v.width, height = v.height, gx = (width + 7) / 8, gy = (height + 7) / 8;
        const u32 cur = v.index, prev = v.index ^ 1;
        const bool rays = in.tlas.isValid();
        const u32 flags = (in.prevColor.isValid() ? 1u : 0u) | (rays ? 2u : 0u) | (in.screenTrace || !rays ? 0u : 4u);
        RGTextureDesc td{};
        td.width  = width;
        td.height = height;

        // Nearest-depth pyramid. Sizes are rounded up to 64 pixels, so pixel >> level is always the right cell.
        struct PyramidData { RGTexture depth, pyramid; };
        const PyramidData& py = graph.addPass<PyramidData>("Reflections Pyramid", RGQueue::Graphics,
            [&](RGBuilder& b, PyramidData& d) {
                b.computePass();
                RGTextureDesc pd{};
                pd.width     = (width + 63) / 64 * 32;
                pd.height    = (height + 63) / 64 * 32;
                pd.mipLevels = kPyramidLevels;
                pd.format    = DXGI_FORMAT_R32_FLOAT;
                d.depth   = b.read(in.depth);
                d.pyramid = b.write(b.createTexture("ReflPyramid", pd), RGAccess::UnorderedAccess);
            },
            [this, width, height](const PyramidData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_pyramid);
                if (!cmd.hasValidPipeline()) return;
                ID3D12Resource* res = ctx.texture(d.pyramid).resource.Get();
                u32 sw = width, sh = height;  // the first level reads the depth buffer and clamps at its border
                u32 dw = (width + 63) / 64 * 32, dh = (height + 63) / 64 * 32;
                for (u32 m = 0; m < kPyramidLevels; ++m)
                {
                    if (m > 0) cmd.uavBarrier(res);
                    const u32 a[5] = { m == 0 ? ctx.srv(d.depth) : ctx.uav(d.pyramid, m - 1), ctx.uav(d.pyramid, m), sw, sh, m == 0 ? 1u : 0u };
                    cmd.setPushConstants(a, 5);
                    cmd.dispatch((dw + 7) / 8, (dh + 7) / 8);
                    sw = dw;
                    sh = dh;
                    dw /= 2;
                    dh /= 2;
                }
            });

        const u64 listBytes = (u64{ width } * height + 64) * 4;
        struct ClassifyData { RGTexture surf, depth, ray; RGBuffer list, tiles, counters; };
        const ClassifyData& cl = graph.addPass<ClassifyData>("Reflections Classify", RGQueue::Graphics,
            [&](RGBuilder& b, ClassifyData& d) {
                b.computePass();
                d.surf     = b.read(in.surface);
                d.depth    = b.read(in.depth);
                td.format  = DXGI_FORMAT_R32G32_UINT;
                d.ray      = b.write(b.createTexture("ReflRay", td), RGAccess::UnorderedAccess);
                d.list     = b.write(b.createBuffer("ReflRayList", { listBytes, 4 }), RGAccess::UnorderedAccess);
                d.tiles    = b.write(b.createBuffer("ReflTiles", { u64{ gx } * gy * 4, 4 }), RGAccess::UnorderedAccess);
                d.counters = b.write(b.createBuffer("ReflCounters", { 32, 4 }), RGAccess::UnorderedAccess);
            },
            [this, cb, gx, gy](const ClassifyData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                ID3D12Resource* counters = ctx.buffer(d.counters).resource.Get();
                cmd.setPipeline(m_init);
                if (!cmd.hasValidPipeline()) return;
                const u32 i[1] = { ctx.uav(d.counters) };
                cmd.setPushConstants(i, 1);
                cmd.dispatch(1);
                cmd.uavBarrier(counters);
                cmd.setPipeline(m_classify);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[6] = { ctx.srv(d.surf), ctx.srv(d.depth), ctx.uav(d.list), ctx.uav(d.tiles), ctx.uav(d.counters), ctx.uav(d.ray) };
                cmd.setPushConstants(a, 6);
                cmd.dispatch(gx, gy);
                cmd.uavBarrier(counters);
                cmd.uavBarrier(ctx.buffer(d.list).resource.Get());
                cmd.setPipeline(m_args);
                if (!cmd.hasValidPipeline()) return;
                const u32 g[2] = { ctx.uav(d.counters), ctx.uav(d.list) };
                cmd.setPushConstants(g, 2);
                cmd.dispatch(1);
            });

        // Everything a ray hit is shaded with.
        struct HitData { RGTexture ddgiIrr, ddgiVis; RGBuffer ddgiProbe, lightGrid, lightList; };
        const auto readHit = [&in](RGBuilder& b, HitData& h) {
            if (in.ddgiIrr.isValid())
            {
                h.ddgiIrr = b.read(in.ddgiIrr);
                h.ddgiVis = b.read(in.ddgiVis);
                if (in.ddgiProbe.isValid()) h.ddgiProbe = b.read(in.ddgiProbe);
            }
            if (in.lightGrid.isValid())
            {
                h.lightGrid = b.read(in.lightGrid);
                h.lightList = b.read(in.lightList);
            }
            for (const RGBuffer g : in.geometry) b.read(g);
            if (in.readSky) in.readSky(b);
        };
        const auto bindHit = [](WorldViewCB& c, const HitData& h, RGContext& ctx) {
            if (h.ddgiIrr.isValid())
            {
                c.ddgiIrradianceSrv = ctx.srv(h.ddgiIrr);
                c.ddgiVisibilitySrv = ctx.srv(h.ddgiVis);
                if (h.ddgiProbe.isValid()) c.ddgiProbeSrv = ctx.srv(h.ddgiProbe);
            }
            if (h.lightGrid.isValid())
            {
                c.lightGridSrv = ctx.srv(h.lightGrid);
                c.lightListSrv = ctx.srv(h.lightList);
            }
        };

        struct TraceData { RGTexture factor, surf, depth, pyramid, velocity, color, vis, radiance, ray; RGBuffer list, args, misses, missCounters; HitData hit; };
        const TraceData& tr = graph.addPass<TraceData>("Reflections Screen Trace", RGQueue::Graphics,
            [&](RGBuilder& b, TraceData& d) {
                b.computePass();
                d.surf         = b.read(in.surface);
                d.depth        = b.read(in.depth);
                d.pyramid      = b.read(py.pyramid);
                d.velocity     = b.read(in.velocity);
                d.color        = b.read(in.prevColor.isValid() ? in.prevColor : in.color);
                d.vis          = b.read(in.vis);
                d.factor          = b.read(in.factor);
                d.list         = b.read(cl.list);
                d.args         = b.read(cl.counters, RGAccess::IndirectArgs);
                td.format      = DXGI_FORMAT_R16G16B16A16_FLOAT;
                d.radiance     = b.write(b.createTexture("ReflRadiance", td), RGAccess::UnorderedAccess);
                d.ray          = b.write(cl.ray, RGAccess::UnorderedAccess);
                d.misses       = b.write(b.createBuffer("ReflMissList", { listBytes, 4 }), RGAccess::UnorderedAccess);
                d.missCounters = b.write(b.createBuffer("ReflMissCounters", { 32, 4 }), RGAccess::UnorderedAccess);
                readHit(b, d.hit);
            },
            [this, cb = WorldViewCB(cb), bindHit, flags](const TraceData& d, RGContext& ctx) mutable {
                CommandList& cmd = ctx.cmd;
                ID3D12Resource* counters = ctx.buffer(d.missCounters).resource.Get();
                cmd.setPipeline(m_init);
                if (!cmd.hasValidPipeline()) return;
                const u32 i[1] = { ctx.uav(d.missCounters) };
                cmd.setPushConstants(i, 1);
                cmd.dispatch(1);
                cmd.uavBarrier(counters);
                cmd.setPipeline(m_trace);
                if (!cmd.hasValidPipeline()) return;
                bindHit(cb, d.hit, ctx);
                cmd.setViewConstants(cb);
                const u32 a[13] = { ctx.srv(d.list), ctx.srv(d.surf), ctx.srv(d.depth), ctx.srv(d.pyramid), ctx.srv(d.velocity), ctx.srv(d.color), ctx.srv(d.vis),
                                    ctx.uav(d.radiance), ctx.uav(d.ray), ctx.uav(d.misses), ctx.uav(d.missCounters), flags, ctx.srv(d.factor) };
                cmd.setPushConstants(a, 13);
                cmd.executeIndirect(ctx.device().dispatchIndirectSignature(), 1, ctx.buffer(d.args), 0, nullptr, 0);
                cmd.uavBarrier(counters);
                cmd.uavBarrier(ctx.buffer(d.misses).resource.Get());
                cmd.setPipeline(m_args);
                if (!cmd.hasValidPipeline()) return;
                const u32 g[2] = { ctx.uav(d.missCounters), ctx.uav(d.misses) };
                cmd.setPushConstants(g, 2);
                cmd.dispatch(1);
            });

        RGTexture radiance = tr.radiance;
        if (rays)
        {
            struct RayData { RGTexture factor, surf, depth, velocity, color, vis, radiance, ray; RGBuffer misses, args, tlas; HitData hit; };
            const RayData& rd = graph.addPass<RayData>("Reflections Rays", RGQueue::Graphics,
                [&](RGBuilder& b, RayData& d) {
                    b.computePass();
                    d.surf     = b.read(in.surface);
                    d.depth    = b.read(in.depth);
                    d.velocity = b.read(in.velocity);
                    d.color    = b.read(in.prevColor.isValid() ? in.prevColor : in.color);
                    d.vis      = b.read(in.vis);
                    d.factor   = b.read(in.factor);
                    d.ray      = b.read(tr.ray);
                    d.misses   = b.read(tr.misses);
                    d.args     = b.read(tr.missCounters, RGAccess::IndirectArgs);
                    d.tlas     = b.read(in.tlas, RGAccess::AccelerationStructure);
                    d.radiance = b.write(tr.radiance, RGAccess::UnorderedAccess);
                    readHit(b, d.hit);
                },
                [this, cb = WorldViewCB(cb), bindHit, flags](const RayData& d, RGContext& ctx) mutable {
                    CommandList& cmd = ctx.cmd;
                    cmd.setPipeline(m_rays);
                    if (!cmd.hasValidPipeline()) return;
                    bindHit(cb, d.hit, ctx);
                    cb.tlasSrv = ctx.srv(d.tlas);
                    cmd.setViewConstants(cb);
                    const u32 a[10] = { ctx.srv(d.misses), ctx.srv(d.surf), ctx.srv(d.depth), ctx.srv(d.velocity), ctx.srv(d.color), ctx.srv(d.vis), ctx.uav(d.radiance), ctx.srv(d.ray), flags, ctx.srv(d.factor) };
                    cmd.setPushConstants(a, 10);
                    cmd.executeIndirect(ctx.device().dispatchIndirectSignature(), 1, ctx.buffer(d.args), 0, nullptr, 0);
                });
            radiance = rd.radiance;
        }

        struct ResolveData { RGTexture surf, depth, radiance, ray, out; RGBuffer tiles, args; };
        const ResolveData& rs = graph.addPass<ResolveData>("Reflections Resolve", RGQueue::Graphics,
            [&](RGBuilder& b, ResolveData& d) {
                b.computePass();
                d.surf     = b.read(in.surface);
                d.depth    = b.read(in.depth);
                d.radiance = b.read(radiance);
                d.ray      = b.read(tr.ray);
                d.tiles    = b.read(cl.tiles);
                d.args     = b.read(cl.counters, RGAccess::IndirectArgs);
                td.format  = DXGI_FORMAT_R16G16B16A16_FLOAT;
                d.out      = b.write(b.createTexture("ReflResolved", td), RGAccess::UnorderedAccess);
            },
            [this, cb](const ResolveData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_resolve);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[6] = { ctx.srv(d.tiles), ctx.srv(d.surf), ctx.srv(d.depth), ctx.srv(d.radiance), ctx.srv(d.ray), ctx.uav(d.out) };
                cmd.setPushConstants(a, 6);
                cmd.executeIndirect(ctx.device().dispatchIndirectSignature(), 1, ctx.buffer(d.args), kTileArgs, nullptr, 0);
            });

        const RGTexture prevSurf = graph.importTexture(v.surface[prev]);
        const RGTexture histIn = graph.importTexture(v.radiance[prev]), histOut = graph.importTexture(v.radiance[cur]);
        const RGTexture lenIn = graph.importTexture(v.length[prev]), lenOut = graph.importTexture(v.length[cur]);
        struct TemporalData { RGTexture surf, depth, cur, velocity, prevSurf, hist, len, out, outLen; RGBuffer tiles, args; };
        const TemporalData& te = graph.addPass<TemporalData>("Reflections Temporal", RGQueue::Graphics,
            [&](RGBuilder& b, TemporalData& d) {
                b.computePass();
                d.surf     = b.read(in.surface);
                d.depth    = b.read(in.depth);
                d.cur      = b.read(rs.out);
                d.velocity = b.read(in.velocity);
                d.prevSurf = b.read(prevSurf);
                d.hist     = b.read(histIn);
                d.len      = b.read(lenIn);
                d.tiles    = b.read(cl.tiles);
                d.args     = b.read(cl.counters, RGAccess::IndirectArgs);
                d.out      = b.write(histOut, RGAccess::UnorderedAccess);
                d.outLen   = b.write(lenOut, RGAccess::UnorderedAccess);
            },
            [this, cb, valid = v.historyValid](const TemporalData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_temporal);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[11] = { ctx.srv(d.tiles), ctx.srv(d.surf), ctx.srv(d.depth), ctx.srv(d.cur), ctx.srv(d.velocity), ctx.srv(d.prevSurf), ctx.srv(d.hist), ctx.srv(d.len),
                                    ctx.uav(d.out), ctx.uav(d.outLen), valid ? 1u : 0u };
                cmd.setPushConstants(a, 11);
                cmd.executeIndirect(ctx.device().dispatchIndirectSignature(), 1, ctx.buffer(d.args), kTileArgs, nullptr, 0);
            });

        RGTexture filtered = te.out;
        struct AtrousData { RGTexture surf, depth, src, dst; RGBuffer tiles, args; };
        for (u32 level = 0; level < kAtrousLevels; ++level)
        {
            const AtrousData& at = graph.addPass<AtrousData>("Reflections Spatial", RGQueue::Graphics,
                [&](RGBuilder& b, AtrousData& d) {
                    b.computePass();
                    d.surf  = b.read(in.surface);
                    d.depth = b.read(in.depth);
                    d.src   = b.read(filtered);
                    d.tiles = b.read(cl.tiles);
                    d.args  = b.read(cl.counters, RGAccess::IndirectArgs);
                    d.dst   = b.write(b.createTexture("ReflFiltered", td), RGAccess::UnorderedAccess);
                },
                [this, cb, level](const AtrousData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    cmd.setPipeline(m_atrous);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    const u32 a[6] = { ctx.srv(d.tiles), ctx.srv(d.surf), ctx.srv(d.depth), ctx.srv(d.src), ctx.uav(d.dst), 1u << level };
                    cmd.setPushConstants(a, 6);
                    cmd.executeIndirect(ctx.device().dispatchIndirectSignature(), 1, ctx.buffer(d.args), kTileArgs, nullptr, 0);
                });
            filtered = at.dst;
        }

        struct CompositeData { RGTexture surf, factor, refl, color; RGBuffer tiles, args; };
        const CompositeData& co = graph.addPass<CompositeData>("Reflections Composite", RGQueue::Graphics,
            [&](RGBuilder& b, CompositeData& d) {
                b.computePass();
                d.surf   = b.read(in.surface);
                d.factor = b.read(in.factor);
                d.refl   = b.read(filtered);
                d.tiles  = b.read(cl.tiles);
                d.args   = b.read(cl.counters, RGAccess::IndirectArgs);
                d.color  = b.write(in.color, RGAccess::UnorderedAccess);
            },
            [this, cb, showOnly = in.showOnly, gx, gy](const CompositeData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_composite);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[6] = { ctx.srv(d.tiles), ctx.srv(d.surf), ctx.srv(d.factor), ctx.srv(d.refl), ctx.uav(d.color), showOnly ? 1u : 0u };
                cmd.setPushConstants(a, 6);
                if (showOnly) cmd.dispatch(gx, gy);
                else cmd.executeIndirect(ctx.device().dispatchIndirectSignature(), 1, ctx.buffer(d.args), kTileArgs, nullptr, 0);
            });
        return co.color;
    }
}
