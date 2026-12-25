#pragma once
// Internal to the world renderer: T9.6 short-range diffuse GI (Shaders/World/Ssgi.hlsl), half resolution:
// screen-space visibility bitmask + one short ray per texel where the screen has no answer, then SignalDenoiser.
#include "SignalDenoiser.h"
#include <memory>
#include <unordered_map>
#include <vector>

namespace acheron::render::detail
{
    struct ShortRangeGiInputs
    {
        gfx::RGTexture depth{}, vis{};           // render resolution
        gfx::RGTexture prevColor{};              // last frame's lit output (TAA history)
        bool prevColorValid{ false };
        bool cameraCut{ false };
        gfx::RGBuffer tlas{};                    // invalid = screen-space only
        gfx::RGTexture ddgiIrr{}, ddgiVis{};
        gfx::RGBuffer ddgiProbe{};
        gfx::RGBuffer lightGrid{}, lightList{};  // T9.7: valid while ReSTIR is active
        std::vector<gfx::RGBuffer> geometry;     // meshlet, vertex and index buffers
        f32 radius{ 3.0f }, thickness{ 0.3f }, rayRange{ 80.0f };
        std::function<void(gfx::RGBuilder&)> readSky;
    };

    class ShortRangeGi : NonCopyable
    {
    public:
        explicit ShortRangeGi(gfx::GfxDevice& device);
        ~ShortRangeGi();

        // Render-resolution RGBA16F: rgb near-field irradiance / pi, a open share of the hemisphere. Invalid if not ready.
        gfx::RGTexture addPasses(gfx::RenderGraph& graph, const WorldViewCB& cb, const ShortRangeGiInputs& in, u32 width, u32 height, u32 viewportId);

    private:
        gfx::GfxDevice& m_device;
        SignalDenoiser m_denoiser;
        gfx::PipelineHandle m_prepare, m_trace;
        std::unordered_map<u32, DenoiserHistory> m_views;
    };
}
