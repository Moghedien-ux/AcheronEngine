#pragma once
// Internal to the world renderer: T14.5 color pipeline —
//   * 32^3 RGBA16F 3D LUT color grading (baked in compute only when parameters change)
//   * Physical camera exposure (EV100 from aperture, shutter speed, ISO + calibration offset)
//   * Tunable hue-preserving filmic tone curve (from-scratch chromaticity-inset Naka-Rushton fit)
//   * Screen-space lens flare (quarter-res ghosts + chromatic halo from the bloom chain),
//     plus chromatic aberration, vignette, film grain and 8-bit dither parameters for CompositePS.
#include "WorldViewConstants.h"
#include <Acheron/Gfx/RenderGraph.h>
#include <Acheron/World/Components.h>

namespace acheron::gfx { class GfxDevice; }

namespace acheron::render::detail
{
    // Uploaded per-frame to CompositePS when any T14.5 color/lens/physical-exposure feature is active.
    // Must match `struct ColorCompositeParams` in Shaders/World/Post.hlsl.
    struct ColorCompositeParams
    {
        u32 tonemapMode{ 0 };            // 0 = ACES Fitted (default), 1 = Filmic (inset Naka-Rushton)
        u32 flags{ 0 };                  // bit0 = LUT active, bit1 = lens flare, bit2 = 8-bit dither, bit3 = physical exposure
        f32 filmicContrast{ 1.28f };
        f32 filmicShoulder{ 1.0f };
        f32 filmicHighlightDesat{ 0.65f };
        f32 physicalExposure{ 1.0f };
        f32 lensFlareIntensity{ 0.0f };
        f32 chromaticAberration{ 0.0f };
        f32 vignetteIntensity{ 0.0f };
        f32 vignetteSmoothness{ 0.45f };
        f32 filmGrainIntensity{ 0.0f };
        u32 grainSeed{ 0 };              // 0 when --deterministic, else frameIndex
    };
    static_assert(sizeof(ColorCompositeParams) == 48);

    struct ColorPipelineResult
    {
        u32 paramsSrv{ kInvalidIndex };  // kInvalidIndex = full default bypass (exact previous ACES output)
        gfx::RGTexture lut3d{};          // valid only when grading is non-neutral and active
        gfx::RGTexture lensFlare{};      // valid only when lensFlareIntensity > 0 and bloom chain exists
        bool lutActive{ false };
        bool lutBakedThisFrame{ false };
        bool lensFlareActive{ false };
        bool physicalExposureActive{ false };
        f32 physicalEv100{ 0.0f };
        f32 physicalExposureMult{ 1.0f };
    };

    class ColorGrading : NonCopyable
    {
    public:
        explicit ColorGrading(gfx::GfxDevice& device);
        ~ColorGrading();

        [[nodiscard]] bool ready() const;

        // Returns true when every grading knob on `env` is at its neutral default (LUT can be bypassed).
        [[nodiscard]] static bool isGradingNeutral(const world::EnvironmentComponent& env) noexcept;

        // Applies one of the built-in grading presets (Neutral / WarmSunset / ColdStorm) onto `env`.
        static void applyPreset(world::EnvironmentComponent& env, world::ColorGradePreset preset) noexcept;

        // Evaluates physical exposure EV100 = log2(N^2 / t * 100 / ISO) and multiplier = 1 / (1.2 * 2^EV100) * 2^(cal + evComp).
        static void computePhysicalExposure(f32 fStop, f32 shutterRecipSec, f32 iso, f32 calibrationEv, f32 evComp,
                                            f32& outEv100, f32& outExposure) noexcept;

        // Prepares the LUT (baking only on change), optional lens-flare pass, and uploads CompositePS params.
        ColorPipelineResult addPasses(gfx::RenderGraph& graph, const WorldViewCB& cb,
                                      const world::EnvironmentComponent& env,
                                      bool enabled, bool lit, bool deterministic, u32 frameIndex,
                                      f32 effectiveFStop, u32 outWidth, u32 outHeight,
                                      gfx::RGTexture bloomSource);

    private:
        gfx::GfxDevice& m_device;
        gfx::PipelineHandle m_bakeLut;
        gfx::PipelineHandle m_lensFlare;
        gfx::TextureHandle m_lutTex;
        gfx::RGTexture m_frameLut{};
        u64 m_importedFrame{ ~0ull };
        u64 m_lastGradeHash{ 0 };
        bool m_lutValid{ false };
    };
}
