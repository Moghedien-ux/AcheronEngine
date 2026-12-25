#pragma once
// Internal to the world renderer: T14.4 physical bokeh depth of field (Shaders/World/DepthOfField.hlsl):
// thin-lens CoC -> half-res near/far separation + 16x16 tile min/max -> 3x3 / 5x5 tile dilation ->
// quarter-res CoC-weighted mip -> concentric hex-lattice gather (37 / 61 taps, N-blade diaphragm,
// cat's-eye vignetting, anamorphic) -> 3x3 tent post-filter -> full-res front-to-back composite.
#include "WorldViewConstants.h"
#include <Acheron/Gfx/RenderGraph.h>

namespace acheron::gfx { class GfxDevice; }

namespace acheron::render::detail
{
    struct DepthOfFieldInputs
    {
        gfx::RGTexture color{};     // output-resolution HDR color (after TAA, before motion blur / exposure / bloom)
        gfx::RGTexture depth{};     // render-resolution reversed-Z D32F (infinite far: d = near / z, sky = 0)
        u32 outWidth{ 0 };
        u32 outHeight{ 0 };
        f32 nearPlane{ 0.05f };
        f32 focusDistance{ 10.0f }; // metres
        f32 fStop{ 2.8f };          // f-number (1.0 .. 22.0)
        f32 focalLengthMm{ 50.0f }; // mm (12 .. 300)
        f32 sensorHeightMm{ 24.0f };// mm (24 = 35mm full-frame)
        u32 bladeCount{ 6 };        // 0 = circle, 5..12 = regular polygon (6 = hexagon)
        f32 bladeRotationDeg{ 0.0f };
        bool cinematic{ false };    // true = 4-ring 61-tap gather + wider bokeh radius (up to 28 full px)
        f32 anamorphic{ 1.0f };     // >= 1.0 horizontal squeeze
        f32 catsEye{ 0.25f };       // 0..1 corner optical vignetting
    };

    class DepthOfField : NonCopyable
    {
    public:
        explicit DepthOfField(gfx::GfxDevice& device);
        ~DepthOfField();

        [[nodiscard]] bool ready() const;

        // Returns the defocused output-resolution HDR texture (leaves input `color` untouched
        // so TAA's persistent history buffer is never corrupted).
        gfx::RGTexture addPasses(gfx::RenderGraph& graph, const WorldViewCB& cb, const DepthOfFieldInputs& in);

    private:
        gfx::GfxDevice& m_device;
        gfx::PipelineHandle m_prepTile, m_tileDilate, m_downQuarter, m_gather, m_postFilter, m_composite;
    };
}
