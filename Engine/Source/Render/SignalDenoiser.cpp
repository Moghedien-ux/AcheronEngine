#include "SignalDenoiser.h"
#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Gfx/PipelineCache.h>
#include <algorithm>
#include <bit>

namespace acheron::render::detail
{
    using namespace gfx;

    SignalDenoiser::SignalDenoiser(GfxDevice& device) : m_device(device)
    {
        PipelineCache& pc = device.pipelines();
        auto cs = [&](const char* name, const char* entry) { return pc.createCompute({ name, { "World/Denoise.hlsl", entry, "cs_6_6" } }); };
        m_temporal = cs("Denoise.Temporal", "DenoiseTemporalCS");
        m_atrous   = cs("Denoise.Atrous", "DenoiseAtrousCS");
        m_upsample = cs("Denoise.Upsample", "DenoiseUpsampleCS");
    }

    SignalDenoiser::~SignalDenoiser()
    {
        for (PipelineHandle h : { m_temporal, m_atrous, m_upsample }) m_device.pipelines().destroy(h);
    }

    bool SignalDenoiser::ready() const
    {
        for (PipelineHandle h : { m_temporal, m_atrous, m_upsample })
            if (!h.isValid() || m_device.pipelines().get(h) == nullptr) return false;
        return true;
    }

    void SignalDenoiser::release(DenoiserHistory& h)
    {
        for (auto* set : { &h.signal, &h.stats, &h.guide })
            for (gfx::TextureHandle& t : *set)
            {
                if (t.isValid()) m_device.destroy(t);
                t = {};
            }
        h.width = h.height = 0;
        h.written = false;
    }

    bool SignalDenoiser::beginView(DenoiserHistory& h, u32 width, u32 height, u32 frame, bool cut)
    {
        if (h.width != width || h.height != height)
        {
            release(h);
            TextureDesc td{};
            td.width  = (width + 1) / 2;
            td.height = (height + 1) / 2;
            td.usage  = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess;
            for (u32 i = 0; i < 2; ++i)
            {
                td.format   = DXGI_FORMAT_R16G16B16A16_FLOAT;
                td.name     = "Denoiser.Signal";
                h.signal[i] = m_device.createTexture(td);
                td.name     = "Denoiser.Guide";
                h.guide[i]  = m_device.createTexture(td);
                td.format   = DXGI_FORMAT_R16G16_FLOAT;
                td.name     = "Denoiser.Stats";
                h.stats[i]  = m_device.createTexture(td);
            }
            h.width  = width;
            h.height = height;
        }
        const bool valid = h.written && !cut && h.lastFrame + 1 == frame;  // a skipped frame makes the motion wrong
        h.index ^= 1;
        h.lastFrame = frame;
        h.written   = true;
        return valid;
    }

    RGTexture SignalDenoiser::addPasses(RenderGraph& graph, const WorldViewCB& cb, DenoiserHistory& h, const DenoiserInputs& in)
    {
        const u32 width = h.width, height = h.height, hw = (width + 1) / 2, hh = (height + 1) / 2;
        const u32 cur = h.index, prev = h.index ^ 1;
        RGTextureDesc half{};
        half.width  = hw;
        half.height = hh;
        half.format = DXGI_FORMAT_R16G16B16A16_FLOAT;

        struct TemporalData { RGTexture raw, guide, motion, prevGuide, histSig, histStat, sig, stat; };
        const RGTexture prevSignal = graph.importTexture(h.signal[prev]), prevStats = graph.importTexture(h.stats[prev]);
        const RGTexture curSignal = graph.importTexture(h.signal[cur]), curStats = graph.importTexture(h.stats[cur]);
        const TemporalData& t = graph.addPass<TemporalData>(in.names[0], RGQueue::Graphics,
            [&](RGBuilder& b, TemporalData& d) {
                b.computePass();
                d.raw       = b.read(in.raw);
                d.guide     = b.read(in.guide);
                d.motion    = b.read(in.motion);
                d.prevGuide = b.read(in.prevGuide);
                d.histSig   = b.read(prevSignal);
                d.histStat  = b.read(prevStats);
                d.sig       = b.write(b.createTexture("DenoiserAccum", half), RGAccess::UnorderedAccess);
                d.stat      = b.write(curStats, RGAccess::UnorderedAccess);
                if (in.readSky) in.readSky(b);
            },
            [this, cb, hw, hh, valid = in.historyValid, fireflies = in.suppressFireflies](const TemporalData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_temporal);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[11] = { ctx.srv(d.raw), ctx.srv(d.guide), ctx.srv(d.motion), ctx.srv(d.prevGuide), ctx.srv(d.histSig), ctx.srv(d.histStat),
                                    ctx.uav(d.sig), ctx.uav(d.stat), valid ? 1u : 0u, std::bit_cast<u32>(1.5f), fireflies ? 1u : 0u };
                cmd.setPushConstants(a, 11);
                cmd.dispatch((hw + 7) / 8, (hh + 7) / 8);
            });

        struct AtrousData { RGTexture src, guide, stat, dst; };
        RGTexture signal = t.sig;
        for (u32 level = 0; level < (std::max)(in.levels, 1u); ++level)
        {
            const AtrousData& ad = graph.addPass<AtrousData>(in.names[1], RGQueue::Graphics,
                [&](RGBuilder& b, AtrousData& d) {
                    b.computePass();
                    d.src   = b.read(signal);
                    d.guide = b.read(in.guide);
                    d.stat  = b.read(t.stat);
                    // The first level doubles as next frame's history (SVGF).
                    d.dst   = b.write(level == 0 ? curSignal : b.createTexture("DenoiserLevel", half), RGAccess::UnorderedAccess);
                    if (in.readSky) in.readSky(b);
                },
                [this, cb, hw, hh, level](const AtrousData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    cmd.setPipeline(m_atrous);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    // Each level removes noise, so the luminance edge stop tightens.
                    const f32 sigma = 3.0f / static_cast<f32>(1u << level);
                    const u32 a[6] = { ctx.srv(d.src), ctx.srv(d.guide), ctx.srv(d.stat), ctx.uav(d.dst), 1u << level, std::bit_cast<u32>(sigma) };
                    cmd.setPushConstants(a, 6);
                    cmd.dispatch((hw + 7) / 8, (hh + 7) / 8);
                });
            signal = ad.dst;
        }

        RGTextureDesc full = half;
        full.width  = width;
        full.height = height;
        struct UpsampleData { RGTexture src, guide, depth, dst; };
        const UpsampleData& u = graph.addPass<UpsampleData>(in.names[2], RGQueue::Graphics,
            [&](RGBuilder& b, UpsampleData& d) {
                b.computePass();
                d.src   = b.read(signal);
                d.guide = b.read(in.guide);
                d.depth = b.read(in.depth);
                d.dst   = b.write(b.createTexture("DenoiserOutput", full), RGAccess::UnorderedAccess);
            },
            [this, cb, width, height](const UpsampleData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_upsample);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[4] = { ctx.srv(d.src), ctx.srv(d.guide), ctx.srv(d.depth), ctx.uav(d.dst) };
                cmd.setPushConstants(a, 4);
                cmd.dispatch((width + 7) / 8, (height + 7) / 8);
            });
        return u.dst;
    }
}
