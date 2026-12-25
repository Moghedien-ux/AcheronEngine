#include "ShortRangeGi.h"
#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Gfx/PipelineCache.h>
#include <bit>

namespace acheron::render::detail
{
    using namespace gfx;

    ShortRangeGi::ShortRangeGi(GfxDevice& device) : m_device(device), m_denoiser(device)
    {
        PipelineCache& pc = device.pipelines();
        m_prepare = pc.createCompute({ "Gi.Prepare", { "World/Ssgi.hlsl", "GiPrepareCS", "cs_6_6" } });
        m_trace   = pc.createCompute({ "Gi.Trace", { "World/Ssgi.hlsl", "GiTraceCS", "cs_6_6" } });
    }

    ShortRangeGi::~ShortRangeGi()
    {
        for (auto& [id, h] : m_views) m_denoiser.release(h);
        m_device.pipelines().destroy(m_prepare);
        m_device.pipelines().destroy(m_trace);
    }

    RGTexture ShortRangeGi::addPasses(RenderGraph& graph, const WorldViewCB& cb, const ShortRangeGiInputs& in, u32 width, u32 height, u32 viewportId)
    {
        auto ready = [this](PipelineHandle h) { return h.isValid() && m_device.pipelines().get(h) != nullptr; };
        if (!ready(m_prepare) || !ready(m_trace) || !m_denoiser.ready() || !in.depth.isValid() || !in.vis.isValid() || !in.prevColor.isValid()) return {};
        DenoiserHistory& h = m_views[viewportId];
        const bool historyValid = m_denoiser.beginView(h, width, height, cb.frameIndex, in.cameraCut);
        const u32 hw = (width + 1) / 2, hh = (height + 1) / 2;
        RGTextureDesc half{};
        half.width  = hw;
        half.height = hh;

        const RGTexture guideCur = graph.importTexture(h.guide[h.index]), guidePrev = graph.importTexture(h.guide[h.index ^ 1]);
        struct PrepareData { RGTexture depth, vis, prevColor, guide, radiance, motion; RGBuffer lightGrid; };
        const PrepareData& p = graph.addPass<PrepareData>("GI Prepare", RGQueue::Graphics,
            [&](RGBuilder& b, PrepareData& d) {
                b.computePass();
                d.depth     = b.read(in.depth);
                d.vis       = b.read(in.vis);
                d.prevColor = b.read(in.prevColor);
                if (in.lightGrid.isValid()) d.lightGrid = b.read(in.lightGrid);
                for (RGBuffer g : in.geometry) b.read(g);
                d.guide       = b.write(guideCur, RGAccess::UnorderedAccess);
                half.format   = DXGI_FORMAT_R11G11B10_FLOAT;
                d.radiance    = b.write(b.createTexture("GiRadiance", half), RGAccess::UnorderedAccess);
                half.format   = DXGI_FORMAT_R16G16B16A16_FLOAT;
                d.motion      = b.write(b.createTexture("GiMotion", half), RGAccess::UnorderedAccess);
            },
            [this, cb = WorldViewCB(cb), hw, hh, valid = in.prevColorValid](const PrepareData& d, RGContext& ctx) mutable {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_prepare);
                if (!cmd.hasValidPipeline()) return;
                if (d.lightGrid.isValid()) cb.lightGridSrv = ctx.srv(d.lightGrid);  // tells the shader that emitters are sampled
                cmd.setViewConstants(cb);
                const u32 a[7] = { ctx.srv(d.depth), ctx.srv(d.vis), ctx.srv(d.prevColor), ctx.uav(d.guide), ctx.uav(d.radiance), ctx.uav(d.motion), valid ? 1u : 0u };
                cmd.setPushConstants(a, 7);
                cmd.dispatch((hw + 7) / 8, (hh + 7) / 8);
            });

        struct TraceData { RGTexture guide, radiance, raw, ddgiIrr, ddgiVis; RGBuffer tlas, ddgiProbe, lightGrid, lightList; };
        const TraceData& t = graph.addPass<TraceData>("GI Trace", RGQueue::Graphics,
            [&](RGBuilder& b, TraceData& d) {
                b.computePass();
                d.guide    = b.read(p.guide);
                d.radiance = b.read(p.radiance);
                if (in.tlas.isValid())
                {
                    d.tlas = b.read(in.tlas, RGAccess::AccelerationStructure);
                    if (in.lightGrid.isValid())
                    {
                        d.lightGrid = b.read(in.lightGrid);
                        d.lightList = b.read(in.lightList);
                    }
                    if (in.ddgiIrr.isValid())
                    {
                        d.ddgiIrr = b.read(in.ddgiIrr);
                        d.ddgiVis = b.read(in.ddgiVis);
                        if (in.ddgiProbe.isValid()) d.ddgiProbe = b.read(in.ddgiProbe);
                    }
                    for (RGBuffer g : in.geometry) b.read(g);
                }
                half.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                d.raw       = b.write(b.createTexture("GiRaw", half), RGAccess::UnorderedAccess);
                if (in.readSky) in.readSky(b);
            },
            [this, cb = WorldViewCB(cb), hw, hh, radius = in.radius, thickness = in.thickness, rayRange = in.rayRange](const TraceData& d, RGContext& ctx) mutable {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_trace);
                if (!cmd.hasValidPipeline()) return;
                if (d.tlas.isValid()) cb.tlasSrv = ctx.srv(d.tlas);
                if (d.lightGrid.isValid())
                {
                    cb.lightGridSrv = ctx.srv(d.lightGrid);
                    cb.lightListSrv = ctx.srv(d.lightList);
                }
                if (d.ddgiIrr.isValid())
                {
                    cb.ddgiIrradianceSrv = ctx.srv(d.ddgiIrr);
                    cb.ddgiVisibilitySrv = ctx.srv(d.ddgiVis);
                    if (d.ddgiProbe.isValid()) cb.ddgiProbeSrv = ctx.srv(d.ddgiProbe);
                }
                cmd.setViewConstants(cb);
                const u32 a[7] = { ctx.srv(d.guide), ctx.srv(d.radiance), ctx.uav(d.raw), std::bit_cast<u32>(radius), std::bit_cast<u32>(thickness),
                                   d.tlas.isValid() ? 1u : 0u, std::bit_cast<u32>(rayRange) };
                cmd.setPushConstants(a, 7);
                cmd.dispatch((hw + 7) / 8, (hh + 7) / 8);
            });

        DenoiserInputs dn{};
        dn.raw          = t.raw;
        dn.motion       = p.motion;
        dn.depth        = in.depth;
        dn.guide        = p.guide;
        dn.prevGuide    = guidePrev;
        dn.historyValid = historyValid;
        dn.suppressFireflies = in.lightGrid.isValid();
        dn.names[0]     = "GI Denoise Temporal";
        dn.names[1]     = "GI Denoise Spatial";
        dn.names[2]     = "GI Upsample";
        dn.readSky      = in.readSky;
        return m_denoiser.addPasses(graph, cb, h, dn);
    }
}
