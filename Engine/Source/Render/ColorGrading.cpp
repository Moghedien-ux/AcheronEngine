#include "ColorGrading.h"
#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Gfx/PipelineCache.h>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace acheron::render::detail
{
    using namespace gfx;

    namespace
    {
        struct ColorGradeBakeParamsGpu
        {
            Vec4 liftAndTemp;
            Vec4 gammaAndTint;
            Vec4 gainAndSat;
            Vec4 curve0123;
            Vec4 curve4Contrast;
        };
        static_assert(sizeof(ColorGradeBakeParamsGpu) == 80);

        u64 fnv1aHash(const void* data, usize bytes) noexcept
        {
            const auto* p = static_cast<const u8*>(data);
            u64 h = 14695981039346656037ull;
            for (usize i = 0; i < bytes; ++i)
            {
                h ^= static_cast<u64>(p[i]);
                h *= 1099511628211ull;
            }
            return h;
        }
    }

    ColorGrading::ColorGrading(GfxDevice& device) : m_device(device)
    {
        PipelineCache& pc = device.pipelines();
        m_bakeLut   = pc.createCompute({ "World.ColorGradeBakeLut", { "World/ColorGrading.hlsl", "BakeLutCS",   "cs_6_6" } });
        m_lensFlare = pc.createCompute({ "World.LensFlare",         { "World/ColorGrading.hlsl", "LensFlareCS", "cs_6_6" } });

        TextureDesc td{};
        td.dimension        = TextureDimension::Texture3D;
        td.width            = 32;
        td.height           = 32;
        td.depthOrArraySize = 32;
        td.format           = DXGI_FORMAT_R16G16B16A16_FLOAT;
        td.usage            = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess;
        td.name             = "ColorGrading.Lut3D";
        m_lutTex = m_device.createTexture(td);
    }

    ColorGrading::~ColorGrading()
    {
        m_device.pipelines().destroy(m_bakeLut);
        m_device.pipelines().destroy(m_lensFlare);
        if (m_lutTex.isValid()) m_device.destroy(m_lutTex);
    }

    bool ColorGrading::ready() const
    {
        auto ok = [this](PipelineHandle h) { return h.isValid() && m_device.pipelines().get(h) != nullptr; };
        return ok(m_bakeLut) && ok(m_lensFlare) && m_lutTex.isValid();
    }

    bool ColorGrading::isGradingNeutral(const world::EnvironmentComponent& env) noexcept
    {
        auto approxEq = [](f32 a, f32 b) { return std::abs(a - b) <= 1e-4f; };
        return approxEq(env.gradeTemperature, 0.0f) &&
               approxEq(env.gradeTint, 0.0f) &&
               approxEq(env.gradeSaturation, 1.0f) &&
               approxEq(env.gradeContrast, 1.0f) &&
               approxEq(env.gradeLift.x, 0.0f) && approxEq(env.gradeLift.y, 0.0f) && approxEq(env.gradeLift.z, 0.0f) &&
               approxEq(env.gradeGamma.x, 1.0f) && approxEq(env.gradeGamma.y, 1.0f) && approxEq(env.gradeGamma.z, 1.0f) &&
               approxEq(env.gradeGain.x, 1.0f) && approxEq(env.gradeGain.y, 1.0f) && approxEq(env.gradeGain.z, 1.0f) &&
               approxEq(env.gradeCurveBlack, 0.0f) &&
               approxEq(env.gradeCurveShadow, 0.25f) &&
               approxEq(env.gradeCurveMid, 0.50f) &&
               approxEq(env.gradeCurveHighlight, 0.75f) &&
               approxEq(env.gradeCurveWhite, 1.0f);
    }

    void ColorGrading::applyPreset(world::EnvironmentComponent& env, world::ColorGradePreset preset) noexcept
    {
        world::applyColorGradePreset(env, preset);
    }

    void ColorGrading::computePhysicalExposure(f32 fStop, f32 shutterRecipSec, f32 iso, f32 calibrationEv, f32 evComp,
                                               f32& outEv100, f32& outExposure) noexcept
    {
        // Lagarde & de Rousiers (SIGGRAPH 2014): EV100 = log2(N^2 / t * 100 / ISO),
        // exposure = 1 / (1.2 * 2^EV100). Engine light units are non-physical, so a documented
        // calibration offset (`calibrationEv`, default +10 EV) maps sunny/typical camera settings
        // into the engine's lighting range, plus the artist's Exposure EV compensation.
        const f32 N   = std::clamp(fStop, 0.7f, 32.0f);
        const f32 t   = 1.0f / std::clamp(shutterRecipSec, 0.25f, 8000.0f);
        const f32 s   = std::clamp(iso, 25.0f, 51200.0f);
        outEv100      = std::log2((N * N / t) * (100.0f / s));
        const f32 baseExp = 1.0f / (1.2f * std::exp2(outEv100));
        outExposure   = std::clamp(baseExp * std::exp2(calibrationEv + evComp), 1e-4f, 1000.0f);
    }

    ColorPipelineResult ColorGrading::addPasses(RenderGraph& graph, const WorldViewCB& cb,
                                                const world::EnvironmentComponent& env,
                                                bool enabled, bool lit, bool deterministic, u32 frameIndex,
                                                f32 effectiveFStop, u32 outWidth, u32 outHeight,
                                                RGTexture bloomSource)
    {
        ColorPipelineResult out{};
        if (!enabled || !lit || !ready())
            return out;

        const bool lutActive   = !isGradingNeutral(env);
        const bool filmicOn    = env.tonemapCurve == world::TonemapCurve::Filmic;
        const bool physExpOn   = env.physicalExposure;
        const bool flareOn     = env.lensFlareIntensity > 1e-4f && bloomSource.isValid() && outWidth >= 8 && outHeight >= 8;
        const bool caOn        = env.chromaticAberration > 1e-4f;
        const bool vigOn       = env.vignetteIntensity > 1e-4f;
        const bool grainOn     = env.filmGrainIntensity > 1e-4f;

        // Default bypass: neutral grading + ACES + auto/manual exposure + all lens effects off.
        // Zero passes added, paramsSrv = kInvalidIndex -> CompositePS runs the exact legacy path.
        if (!lutActive && !filmicOn && !physExpOn && !flareOn && !caOn && !vigOn && !grainOn)
            return out;

        out.lutActive              = lutActive;
        out.physicalExposureActive = physExpOn;

        // 1. Physical exposure calculation (skips auto-exposure histogram in WorldRenderer).
        f32 physEv100 = 0.0f, physExpMult = 1.0f;
        if (physExpOn)
        {
            computePhysicalExposure(effectiveFStop, env.cameraShutterSpeed, env.cameraIso,
                                    env.physicalExposureCalibrationEV, env.exposureEV,
                                    physEv100, physExpMult);
            out.physicalEv100        = physEv100;
            out.physicalExposureMult = physExpMult;
        }

        // 2. 32^3 RGBA16F 3D LUT: import once per frame and bake ONLY when grading values changed.
        if (lutActive)
        {
            ColorGradeBakeParamsGpu bake{};
            bake.liftAndTemp    = Vec4(env.gradeLift.x, env.gradeLift.y, env.gradeLift.z, std::clamp(env.gradeTemperature, -1.0f, 1.0f));
            bake.gammaAndTint   = Vec4((std::max)(env.gradeGamma.x, 0.05f), (std::max)(env.gradeGamma.y, 0.05f),
                                       (std::max)(env.gradeGamma.z, 0.05f), std::clamp(env.gradeTint, -1.0f, 1.0f));
            bake.gainAndSat     = Vec4((std::max)(env.gradeGain.x, 0.0f), (std::max)(env.gradeGain.y, 0.0f),
                                       (std::max)(env.gradeGain.z, 0.0f), std::clamp(env.gradeSaturation, 0.0f, 2.0f));
            bake.curve0123      = Vec4(std::clamp(env.gradeCurveBlack, 0.0f, 1.0f),
                                       std::clamp(env.gradeCurveShadow, 0.0f, 1.0f),
                                       std::clamp(env.gradeCurveMid, 0.0f, 1.0f),
                                       std::clamp(env.gradeCurveHighlight, 0.0f, 1.0f));
            bake.curve4Contrast = Vec4(std::clamp(env.gradeCurveWhite, 0.0f, 1.0f),
                                       std::clamp(env.gradeContrast, 0.25f, 2.5f), 0.0f, 0.0f);

            const u64 hash = fnv1aHash(&bake, sizeof(bake));
            const u64 curFrame = m_device.frameIndex();
            if (m_importedFrame != curFrame)
            {
                m_frameLut      = graph.importTexture(m_lutTex);
                m_importedFrame = curFrame;
            }
            if (!m_lutValid || hash != m_lastGradeHash)
            {
                const u32 bakeSrv = m_device.uploadFrameStructured(&bake, 1);
                struct BakeData { RGTexture lut; };
                const BakeData& bd = graph.addPass<BakeData>("Color Grade LUT Bake", RGQueue::Graphics,
                    [&](RGBuilder& b, BakeData& d) {
                        b.computePass();
                        d.lut = b.write(m_frameLut, RGAccess::UnorderedAccess);
                    },
                    [this, cb, bakeSrv](const BakeData& d, RGContext& ctx) {
                        CommandList& cmd = ctx.cmd;
                        cmd.setPipeline(m_bakeLut);
                        if (!cmd.hasValidPipeline()) return;
                        cmd.setViewConstants(cb);
                        const u32 args[2] = { bakeSrv, ctx.uav(d.lut) };
                        cmd.setPushConstants(args, 2);
                        cmd.dispatch(4, 4, 4);  // 4*8 = 32 per axis
                    });
                m_frameLut            = bd.lut;
                m_lastGradeHash       = hash;
                m_lutValid            = true;
                out.lutBakedThisFrame = true;
            }
            out.lut3d = m_frameLut;
        }

        // 3. Optional quarter-res lens flare pass (ghosts + halo from the bloom downsample chain).
        if (flareOn)
        {
            const u32 fw = (std::max)(1u, outWidth / 4u);
            const u32 fh = (std::max)(1u, outHeight / 4u);
            const f32 threshold  = std::clamp(env.lensFlareThreshold, 0.05f, 20.0f);
            const f32 dispersal  = std::clamp(env.lensFlareDispersal, 0.05f, 1.0f);
            const f32 haloRadius = std::clamp(env.lensFlareHaloRadius, 0.15f, 0.75f);

            struct FlareData { RGTexture bloomSrc, flareOut; };
            const FlareData& fd = graph.addPass<FlareData>("Lens Flare", RGQueue::Graphics,
                [&](RGBuilder& b, FlareData& d) {
                    b.computePass();
                    d.bloomSrc = b.read(bloomSource);
                    RGTextureDesc td{};
                    td.width  = fw;
                    td.height = fh;
                    td.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                    d.flareOut = b.write(b.createTexture("LensFlare", td), RGAccess::UnorderedAccess);
                },
                [this, cb, fw, fh, threshold, dispersal, haloRadius](const FlareData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    cmd.setPipeline(m_lensFlare);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    const u32 packedDims = (fw & 0xFFFFu) | ((fh & 0xFFFFu) << 16u);
                    const u32 args[6] = {
                        ctx.srv(d.bloomSrc), ctx.uav(d.flareOut), packedDims,
                        std::bit_cast<u32>(threshold), std::bit_cast<u32>(dispersal), std::bit_cast<u32>(haloRadius)
                    };
                    cmd.setPushConstants(args, 6);
                    cmd.dispatch((fw + 7u) / 8u, (fh + 7u) / 8u);
                });
            out.lensFlare       = fd.flareOut;
            out.lensFlareActive = true;
        }

        // 4. Upload composite parameter block (48 bytes).
        ColorCompositeParams cp{};
        cp.tonemapMode          = filmicOn ? 1u : 0u;
        cp.flags                = (lutActive ? 1u : 0u) |
                                  (out.lensFlareActive ? 2u : 0u) |
                                  ((lutActive || filmicOn) ? 4u : 0u) |  // 8-bit dither only when grading / filmic is on
                                  (physExpOn ? 8u : 0u);
        cp.filmicContrast       = std::clamp(env.filmicContrast, 0.7f, 2.2f);
        cp.filmicShoulder       = std::clamp(env.filmicShoulder, 0.5f, 2.0f);
        cp.filmicHighlightDesat = std::clamp(env.filmicHighlightDesat, 0.0f, 1.0f);
        cp.physicalExposure     = physExpMult;
        cp.lensFlareIntensity   = std::clamp(env.lensFlareIntensity, 0.0f, 2.0f);
        cp.chromaticAberration  = std::clamp(env.chromaticAberration, 0.0f, 1.0f);
        cp.vignetteIntensity    = std::clamp(env.vignetteIntensity, 0.0f, 1.0f);
        cp.vignetteSmoothness   = std::clamp(env.vignetteSmoothness, 0.1f, 1.0f);
        cp.filmGrainIntensity   = std::clamp(env.filmGrainIntensity, 0.0f, 1.0f);
        cp.grainSeed            = deterministic ? 0u : (frameIndex & 0xFFFFu);
        out.paramsSrv           = m_device.uploadFrameStructured(&cp, 1);

        return out;
    }
}
