#include "DepthOfField.h"
#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Gfx/PipelineCache.h>
#include <algorithm>
#include <bit>
#include <cmath>

namespace acheron::render::detail
{
    using namespace gfx;

    DepthOfField::DepthOfField(GfxDevice& device) : m_device(device)
    {
        PipelineCache& pc = device.pipelines();
        m_prepTile    = pc.createCompute({ "World.DofPrepTile",    { "World/DepthOfField.hlsl", "DofPrepTileCS",          "cs_6_6" } });
        m_tileDilate  = pc.createCompute({ "World.DofTileDilate",  { "World/DepthOfField.hlsl", "DofTileDilateCS",        "cs_6_6" } });
        m_downQuarter = pc.createCompute({ "World.DofDownQuarter", { "World/DepthOfField.hlsl", "DofDownsampleQuarterCS", "cs_6_6" } });
        m_gather      = pc.createCompute({ "World.DofGather",      { "World/DepthOfField.hlsl", "DofGatherCS",            "cs_6_6" } });
        m_postFilter  = pc.createCompute({ "World.DofPostFilter",  { "World/DepthOfField.hlsl", "DofPostFilterCS",        "cs_6_6" } });
        m_composite   = pc.createCompute({ "World.DofComposite",   { "World/DepthOfField.hlsl", "DofCompositeCS",         "cs_6_6" } });
    }

    DepthOfField::~DepthOfField()
    {
        m_device.pipelines().destroy(m_prepTile);
        m_device.pipelines().destroy(m_tileDilate);
        m_device.pipelines().destroy(m_downQuarter);
        m_device.pipelines().destroy(m_gather);
        m_device.pipelines().destroy(m_postFilter);
        m_device.pipelines().destroy(m_composite);
    }

    bool DepthOfField::ready() const
    {
        auto ok = [this](PipelineHandle h) { return h.isValid() && m_device.pipelines().get(h) != nullptr; };
        return ok(m_prepTile) && ok(m_tileDilate) && ok(m_downQuarter) && ok(m_gather) && ok(m_postFilter) && ok(m_composite);
    }

    RGTexture DepthOfField::addPasses(RenderGraph& graph, const WorldViewCB& cb, const DepthOfFieldInputs& in)
    {
        if (!ready() || !in.color.isValid() || !in.depth.isValid() || in.outWidth == 0 || in.outHeight == 0)
            return in.color;

        const u32 outW  = in.outWidth;
        const u32 outH  = in.outHeight;
        const u32 hw    = (outW + 1u) / 2u;
        const u32 hh    = (outH + 1u) / 2u;
        const u32 qw    = (hw + 1u) / 2u;
        const u32 qh    = (hh + 1u) / 2u;
        const u32 tileW = (outW + 15u) / 16u;
        const u32 tileH = (outH + 15u) / 16u;

        // Physical thin-lens Circle of Confusion (full-resolution output pixel radius):
        //   r_full(z) = 0.5 * (f^2 / (N * (d_f - f) * sensorH)) * outH * (1 - d_f / z)
        // With infinite-far reversed-Z (d = near / z):
        //   1 - d_f / z = 1 - (d_f / near) * d
        // So r_full(d) = d * cocSlopeFull + cocBiasFull (exact for sky d == 0 -> +cocBiasFull).
        const f32 focalM   = std::clamp(in.focalLengthMm, 12.0f, 300.0f) * 0.001f;
        const f32 sensorHM = std::clamp(in.sensorHeightMm, 8.0f, 70.0f) * 0.001f;
        const f32 fStop    = std::clamp(in.fStop, 0.7f, 32.0f);
        const f32 focusM   = (std::max)(in.focusDistance, focalM + 0.05f);
        const f32 nearM    = (std::max)(in.nearPlane, 1e-4f);

        const f32 cocScaleFull  = 0.5f * (focalM * focalM) / (fStop * (focusM - focalM) * sensorHM) * static_cast<f32>(outH);
        const f32 maxRadiusFull = in.cinematic ? 28.0f : 16.0f;
        const f32 maxRadiusHalf = maxRadiusFull * 0.5f;

        const f32 cocBiasFull  = cocScaleFull;
        const f32 cocSlopeFull = -cocScaleFull * (focusM / nearM);
        const f32 cocBiasHalf  = cocBiasFull * 0.5f;
        const f32 cocSlopeHalf = cocSlopeFull * 0.5f;

        const u32 dilateRadius  = in.cinematic ? 2u : 1u;  // 5x5 covers <= 32 full px, 3x3 covers <= 16 full px
        const u32 numRings      = in.cinematic ? 4u : 3u;  // 61 taps cinematic, 37 taps normal
        const u32 bladeCount    = (in.bladeCount >= 3u && in.bladeCount <= 12u) ? in.bladeCount : 0u;
        const f32 bladeRotRad   = in.bladeRotationDeg * kDegToRad;
        const f32 invAnamorphic = 1.0f / std::clamp(in.anamorphic, 1.0f, 2.0f);
        const f32 catsEye       = std::clamp(in.catsEye, 0.0f, 1.0f);

        // Pass 1: half-res premultiplied near/far separation + premultiplied CoC + 16x16 tile min/max.
        struct PrepData { RGTexture color, depth, halfFar, halfNear, halfCoC, tileMinMax; };
        const PrepData& prep = graph.addPass<PrepData>("DoF Prep & Tile", RGQueue::Graphics,
            [&](RGBuilder& b, PrepData& d) {
                b.computePass();
                d.color = b.read(in.color);
                d.depth = b.read(in.depth);

                RGTextureDesc halfDesc{};
                halfDesc.width  = hw;
                halfDesc.height = hh;
                halfDesc.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                d.halfFar  = b.write(b.createTexture("DofHalfFar", halfDesc), RGAccess::UnorderedAccess);
                d.halfNear = b.write(b.createTexture("DofHalfNear", halfDesc), RGAccess::UnorderedAccess);

                RGTextureDesc cocDesc{};
                cocDesc.width  = hw;
                cocDesc.height = hh;
                cocDesc.format = DXGI_FORMAT_R16G16_FLOAT;
                d.halfCoC = b.write(b.createTexture("DofHalfCoC", cocDesc), RGAccess::UnorderedAccess);

                RGTextureDesc tileDesc{};
                tileDesc.width  = tileW;
                tileDesc.height = tileH;
                tileDesc.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                d.tileMinMax = b.write(b.createTexture("DofTileMinMax", tileDesc), RGAccess::UnorderedAccess);
            },
            [this, cb, outW, outH, hw, hh, tileW, tileH, cocSlopeHalf, cocBiasHalf, maxRadiusHalf](const PrepData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_prepTile);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 packedOut  = (outW & 0xFFFFu) | ((outH & 0xFFFFu) << 16u);
                const u32 packedHalf = (hw & 0xFFFFu) | ((hh & 0xFFFFu) << 16u);
                const u32 args[11] = {
                    ctx.srv(d.color), ctx.srv(d.depth),
                    ctx.uav(d.halfFar), ctx.uav(d.halfNear), ctx.uav(d.halfCoC), ctx.uav(d.tileMinMax),
                    packedOut, packedHalf,
                    std::bit_cast<u32>(cocSlopeHalf), std::bit_cast<u32>(cocBiasHalf), std::bit_cast<u32>(maxRadiusHalf)
                };
                cmd.setPushConstants(args, 11);
                cmd.dispatch(tileW, tileH);
            });

        // Pass 2: 3x3 (normal) or 5x5 (cinematic) tile min/max CoC dilation.
        struct DilateData { RGTexture tileMinMax, tileDilated; };
        const DilateData& dil = graph.addPass<DilateData>("DoF Tile Dilate", RGQueue::Graphics,
            [&](RGBuilder& b, DilateData& d) {
                b.computePass();
                d.tileMinMax = b.read(prep.tileMinMax);
                RGTextureDesc tileDesc{};
                tileDesc.width  = tileW;
                tileDesc.height = tileH;
                tileDesc.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                d.tileDilated = b.write(b.createTexture("DofTileDilated", tileDesc), RGAccess::UnorderedAccess);
            },
            [this, cb, tileW, tileH, dilateRadius](const DilateData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_tileDilate);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 args[5] = { ctx.srv(d.tileMinMax), ctx.uav(d.tileDilated), tileW, tileH, dilateRadius };
                cmd.setPushConstants(args, 5);
                cmd.dispatch((tileW + 7u) / 8u, (tileH + 7u) / 8u);
            });

        // Pass 3: Premultiplied quarter-res box mip for solid, gap-free bokeh on bright HDR highlights.
        struct QuarterData { RGTexture halfFar, halfNear, halfCoC, quarterFar, quarterNear, quarterCoC; };
        const QuarterData& qtr = graph.addPass<QuarterData>("DoF Quarter Mip", RGQueue::Graphics,
            [&](RGBuilder& b, QuarterData& d) {
                b.computePass();
                d.halfFar  = b.read(prep.halfFar);
                d.halfNear = b.read(prep.halfNear);
                d.halfCoC  = b.read(prep.halfCoC);

                RGTextureDesc qDesc{};
                qDesc.width  = qw;
                qDesc.height = qh;
                qDesc.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                d.quarterFar  = b.write(b.createTexture("DofQuarterFar", qDesc), RGAccess::UnorderedAccess);
                d.quarterNear = b.write(b.createTexture("DofQuarterNear", qDesc), RGAccess::UnorderedAccess);

                RGTextureDesc qCocDesc{};
                qCocDesc.width  = qw;
                qCocDesc.height = qh;
                qCocDesc.format = DXGI_FORMAT_R16G16_FLOAT;
                d.quarterCoC = b.write(b.createTexture("DofQuarterCoC", qCocDesc), RGAccess::UnorderedAccess);
            },
            [this, cb, hw, hh, qw, qh](const QuarterData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_downQuarter);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 packedHalf = (hw & 0xFFFFu) | ((hh & 0xFFFFu) << 16u);
                const u32 packedQtr  = (qw & 0xFFFFu) | ((qh & 0xFFFFu) << 16u);
                const u32 args[8] = {
                    ctx.srv(d.halfFar), ctx.srv(d.halfNear), ctx.srv(d.halfCoC),
                    ctx.uav(d.quarterFar), ctx.uav(d.quarterNear), ctx.uav(d.quarterCoC),
                    packedHalf, packedQtr
                };
                cmd.setPushConstants(args, 8);
                cmd.dispatch((qw + 7u) / 8u, (qh + 7u) / 8u);
            });

        // Pass 4: Half-resolution separated near & far hexagonal bokeh gather.
        struct GatherData { RGTexture halfFar, halfNear, halfCoC, quarterFar, quarterNear, quarterCoC, tileDilated, gatherFar, gatherNear; };
        const GatherData& gath = graph.addPass<GatherData>("DoF Gather", RGQueue::Graphics,
            [&](RGBuilder& b, GatherData& d) {
                b.computePass();
                d.halfFar     = b.read(prep.halfFar);
                d.halfNear    = b.read(prep.halfNear);
                d.halfCoC     = b.read(prep.halfCoC);
                d.quarterFar  = b.read(qtr.quarterFar);
                d.quarterNear = b.read(qtr.quarterNear);
                d.quarterCoC  = b.read(qtr.quarterCoC);
                d.tileDilated = b.read(dil.tileDilated);

                RGTextureDesc halfDesc{};
                halfDesc.width  = hw;
                halfDesc.height = hh;
                halfDesc.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                d.gatherFar  = b.write(b.createTexture("DofGatherFar", halfDesc), RGAccess::UnorderedAccess);
                d.gatherNear = b.write(b.createTexture("DofGatherNear", halfDesc), RGAccess::UnorderedAccess);
            },
            [this, cb, hw, hh, tileW, tileH, numRings, bladeCount, bladeRotRad, invAnamorphic, catsEye](const GatherData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_gather);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 packedDims   = (hw & 0xFFFFu) | ((hh & 0xFFFFu) << 16u);
                const u32 packedTiles  = (tileW & 0xFFFFu) | ((tileH & 0xFFFFu) << 16u);
                const u32 packedOptics = (numRings & 0xFFu) | ((bladeCount & 0xFFu) << 8u);
                const u32 args[15] = {
                    ctx.srv(d.halfFar), ctx.srv(d.halfNear), ctx.srv(d.halfCoC),
                    ctx.srv(d.quarterFar), ctx.srv(d.quarterNear), ctx.srv(d.quarterCoC),
                    ctx.srv(d.tileDilated),
                    ctx.uav(d.gatherFar), ctx.uav(d.gatherNear),
                    packedDims, packedTiles, packedOptics,
                    std::bit_cast<u32>(bladeRotRad), std::bit_cast<u32>(invAnamorphic), std::bit_cast<u32>(catsEye)
                };
                cmd.setPushConstants(args, 15);
                cmd.dispatch((hw + 7u) / 8u, (hh + 7u) / 8u);
            });

        // Pass 5: Bokeh-preserving alpha-aware 3x3 tent post-filter at half resolution.
        struct PostData { RGTexture gatherFar, gatherNear, tileDilated, filteredFar, filteredNear; };
        const PostData& post = graph.addPass<PostData>("DoF PostFilter", RGQueue::Graphics,
            [&](RGBuilder& b, PostData& d) {
                b.computePass();
                d.gatherFar   = b.read(gath.gatherFar);
                d.gatherNear  = b.read(gath.gatherNear);
                d.tileDilated = b.read(dil.tileDilated);

                RGTextureDesc halfDesc{};
                halfDesc.width  = hw;
                halfDesc.height = hh;
                halfDesc.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                d.filteredFar  = b.write(b.createTexture("DofFilteredFar", halfDesc), RGAccess::UnorderedAccess);
                d.filteredNear = b.write(b.createTexture("DofFilteredNear", halfDesc), RGAccess::UnorderedAccess);
            },
            [this, cb, hw, hh, tileW, tileH](const PostData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_postFilter);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 args[9] = {
                    ctx.srv(d.gatherFar), ctx.srv(d.gatherNear), ctx.srv(d.tileDilated),
                    ctx.uav(d.filteredFar), ctx.uav(d.filteredNear),
                    hw, hh, tileW, tileH
                };
                cmd.setPushConstants(args, 9);
                cmd.dispatch((hw + 7u) / 8u, (hh + 7u) / 8u);
            });

        // Pass 6: Full-resolution front-to-back composite.
        struct CompositeData { RGTexture fullColor, depth, filteredFar, filteredNear, tileDilated, halfCoC, outColor; };
        const CompositeData& comp = graph.addPass<CompositeData>("DoF Composite", RGQueue::Graphics,
            [&](RGBuilder& b, CompositeData& d) {
                b.computePass();
                d.fullColor    = b.read(in.color);
                d.depth        = b.read(in.depth);
                d.filteredFar  = b.read(post.filteredFar);
                d.filteredNear = b.read(post.filteredNear);
                d.tileDilated  = b.read(dil.tileDilated);
                d.halfCoC      = b.read(prep.halfCoC);

                RGTextureDesc outDesc{};
                outDesc.width  = outW;
                outDesc.height = outH;
                outDesc.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                d.outColor = b.write(b.createTexture("DofOut", outDesc), RGAccess::UnorderedAccess);
            },
            [this, cb, outW, outH, hw, hh, tileW, tileH, cocSlopeFull, cocBiasFull, maxRadiusFull](const CompositeData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_composite);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 packedOut  = (outW & 0xFFFFu) | ((outH & 0xFFFFu) << 16u);
                const u32 packedHalf = (hw & 0xFFFFu) | ((hh & 0xFFFFu) << 16u);
                const u32 packedTile = (tileW & 0xFFFFu) | ((tileH & 0xFFFFu) << 16u);
                const u32 args[13] = {
                    ctx.srv(d.fullColor), ctx.srv(d.depth),
                    ctx.srv(d.filteredFar), ctx.srv(d.filteredNear),
                    ctx.srv(d.tileDilated), ctx.uav(d.outColor),
                    packedOut, packedHalf, packedTile,
                    std::bit_cast<u32>(cocSlopeFull), std::bit_cast<u32>(cocBiasFull), std::bit_cast<u32>(maxRadiusFull),
                    ctx.srv(d.halfCoC)
                };
                cmd.setPushConstants(args, 13);
                cmd.dispatch((outW + 7u) / 8u, (outH + 7u) / 8u);
            });

        return comp.outColor;
    }
}
