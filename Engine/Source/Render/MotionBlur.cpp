#include "MotionBlur.h"
#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Gfx/PipelineCache.h>
#include <algorithm>
#include <bit>

namespace acheron::render::detail
{
    using namespace gfx;

    MotionBlur::MotionBlur(GfxDevice& device) : m_device(device)
    {
        PipelineCache& pc = device.pipelines();
        m_prepTileMax = pc.createCompute({ "World.MotionBlurPrepTileMax", { "World/MotionBlur.hlsl", "MotionPrepTileMaxCS", "cs_6_6" } });
        m_neighborMax = pc.createCompute({ "World.MotionBlurNeighborMax", { "World/MotionBlur.hlsl", "MotionNeighborMaxCS", "cs_6_6" } });
        m_gatherHalf  = pc.createCompute({ "World.MotionBlurGatherHalf",  { "World/MotionBlur.hlsl", "MotionGatherHalfCS",  "cs_6_6" } });
        m_reconstruct = pc.createCompute({ "World.MotionBlurReconstruct", { "World/MotionBlur.hlsl", "MotionReconstructCS", "cs_6_6" } });
    }

    MotionBlur::~MotionBlur()
    {
        m_device.pipelines().destroy(m_prepTileMax);
        m_device.pipelines().destroy(m_neighborMax);
        m_device.pipelines().destroy(m_gatherHalf);
        m_device.pipelines().destroy(m_reconstruct);
    }

    bool MotionBlur::ready() const
    {
        auto ok = [this](PipelineHandle h) { return h.isValid() && m_device.pipelines().get(h) != nullptr; };
        return ok(m_prepTileMax) && ok(m_neighborMax) && ok(m_gatherHalf) && ok(m_reconstruct);
    }

    RGTexture MotionBlur::addPasses(RenderGraph& graph, const WorldViewCB& cb, const MotionBlurInputs& in)
    {
        if (!ready() || !in.color.isValid() || !in.depth.isValid() || !in.velocity.isValid() || in.outWidth == 0 || in.outHeight == 0)
            return in.color;

        const u32 outW  = in.outWidth;
        const u32 outH  = in.outHeight;
        const u32 hw    = (outW + 1u) / 2u;
        const u32 hh    = (outH + 1u) / 2u;
        const u32 tileW = (outW + 15u) / 16u;
        const u32 tileH = (outH + 15u) / 16u;

        const f32 shutterScale = std::clamp(in.shutterAngle, 0.0f, 360.0f) / 360.0f;
        const f32 camMul       = std::clamp(in.cameraScale, 0.0f, 2.0f) * shutterScale;
        const f32 objMul       = std::clamp(in.objectScale, 0.0f, 2.0f) * shutterScale;
        const f32 maxRadiusPx  = std::clamp(in.maxRadiusPx, 2.0f, 16.0f);

        // Pass 1: half-res color + closest-depth camera/object-separated velocity + 16x16 tile max.
        struct PrepData { RGTexture color, depth, velocity, halfColor, halfVelDepth, tileMax; };
        const PrepData& prep = graph.addPass<PrepData>("Motion Blur TileMax", RGQueue::Graphics,
            [&](RGBuilder& b, PrepData& d) {
                b.computePass();
                d.color    = b.read(in.color);
                d.depth    = b.read(in.depth);
                d.velocity = b.read(in.velocity);

                RGTextureDesc halfColDesc{};
                halfColDesc.width  = hw;
                halfColDesc.height = hh;
                halfColDesc.format = DXGI_FORMAT_R11G11B10_FLOAT;
                d.halfColor = b.write(b.createTexture("MotionBlurHalfColor", halfColDesc), RGAccess::UnorderedAccess);

                RGTextureDesc halfVdDesc{};
                halfVdDesc.width  = hw;
                halfVdDesc.height = hh;
                halfVdDesc.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                d.halfVelDepth = b.write(b.createTexture("MotionBlurHalfVelDepth", halfVdDesc), RGAccess::UnorderedAccess);

                RGTextureDesc tileDesc{};
                tileDesc.width  = tileW;
                tileDesc.height = tileH;
                tileDesc.format = DXGI_FORMAT_R16G16_FLOAT;
                d.tileMax = b.write(b.createTexture("MotionBlurTileMax", tileDesc), RGAccess::UnorderedAccess);
            },
            [this, cb, outW, outH, hw, hh, tileW, tileH, camMul, objMul, maxRadiusPx](const PrepData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_prepTileMax);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 args[13] = {
                    ctx.srv(d.color), ctx.srv(d.depth), ctx.srv(d.velocity),
                    ctx.uav(d.halfColor), ctx.uav(d.halfVelDepth), ctx.uav(d.tileMax),
                    outW, outH, hw, hh,
                    std::bit_cast<u32>(camMul), std::bit_cast<u32>(objMul), std::bit_cast<u32>(maxRadiusPx)
                };
                cmd.setPushConstants(args, 13);
                cmd.dispatch(tileW, tileH);
            });

        // Pass 2: 3x3 tile neighborhood dilation.
        struct NeighborData { RGTexture tileMax, neighborMax; };
        const NeighborData& nb = graph.addPass<NeighborData>("Motion Blur NeighborMax", RGQueue::Graphics,
            [&](RGBuilder& b, NeighborData& d) {
                b.computePass();
                d.tileMax = b.read(prep.tileMax);
                RGTextureDesc tileDesc{};
                tileDesc.width  = tileW;
                tileDesc.height = tileH;
                tileDesc.format = DXGI_FORMAT_R16G16_FLOAT;
                d.neighborMax = b.write(b.createTexture("MotionBlurNeighborMax", tileDesc), RGAccess::UnorderedAccess);
            },
            [this, cb, tileW, tileH](const NeighborData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_neighborMax);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 args[4] = { ctx.srv(d.tileMax), ctx.uav(d.neighborMax), tileW, tileH };
                cmd.setPushConstants(args, 4);
                cmd.dispatch((tileW + 7u) / 8u, (tileH + 7u) / 8u);
            });

        // Pass 3: half-resolution 12-tap IGN-jittered depth-aware gather.
        struct GatherData { RGTexture halfColor, halfVelDepth, neighborMax, halfBlur; };
        const GatherData& gather = graph.addPass<GatherData>("Motion Blur Gather", RGQueue::Graphics,
            [&](RGBuilder& b, GatherData& d) {
                b.computePass();
                d.halfColor    = b.read(prep.halfColor);
                d.halfVelDepth = b.read(prep.halfVelDepth);
                d.neighborMax  = b.read(nb.neighborMax);
                RGTextureDesc blurDesc{};
                blurDesc.width  = hw;
                blurDesc.height = hh;
                blurDesc.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                d.halfBlur = b.write(b.createTexture("MotionBlurHalfGather", blurDesc), RGAccess::UnorderedAccess);
            },
            [this, cb, hw, hh, tileW, tileH](const GatherData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_gatherHalf);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 args[8] = {
                    ctx.srv(d.halfColor), ctx.srv(d.halfVelDepth), ctx.srv(d.neighborMax), ctx.uav(d.halfBlur),
                    hw, hh, tileW, tileH
                };
                cmd.setPushConstants(args, 8);
                cmd.dispatch((hw + 7u) / 8u, (hh + 7u) / 8u);
            });

        // Pass 4: full-resolution joint-bilateral depth-aware reconstruction.
        struct ReconstructData { RGTexture fullColor, depth, halfBlur, halfVelDepth, neighborMax, outColor; };
        const ReconstructData& rec = graph.addPass<ReconstructData>("Motion Blur Reconstruct", RGQueue::Graphics,
            [&](RGBuilder& b, ReconstructData& d) {
                b.computePass();
                d.fullColor    = b.read(in.color);
                d.depth        = b.read(in.depth);
                d.halfBlur     = b.read(gather.halfBlur);
                d.halfVelDepth = b.read(prep.halfVelDepth);
                d.neighborMax  = b.read(nb.neighborMax);
                RGTextureDesc outDesc{};
                outDesc.width  = outW;
                outDesc.height = outH;
                outDesc.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                d.outColor = b.write(b.createTexture("MotionBlurOut", outDesc), RGAccess::UnorderedAccess);
            },
            [this, cb, outW, outH, hw, hh, tileW, tileH](const ReconstructData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_reconstruct);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 args[12] = {
                    ctx.srv(d.fullColor), ctx.srv(d.depth), ctx.srv(d.halfBlur), ctx.srv(d.halfVelDepth),
                    ctx.srv(d.neighborMax), ctx.uav(d.outColor),
                    outW, outH, hw, hh, tileW, tileH
                };
                cmd.setPushConstants(args, 12);
                cmd.dispatch((outW + 7u) / 8u, (outH + 7u) / 8u);
            });

        return rec.outColor;
    }
}
