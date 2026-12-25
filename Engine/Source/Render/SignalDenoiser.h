#pragma once
// Internal to the world renderer: spatiotemporal denoiser for half-resolution lighting signals
// (T9.6, Shaders/World/Denoise.hlsl): temporal accumulation with variance clamping, a-trous wavelet
// filter, plane-aware upsample to render resolution. The caller owns one DenoiserHistory per view and signal.
#include "WorldViewConstants.h"
#include <Acheron/Gfx/RenderGraph.h>
#include <array>
#include <functional>

namespace acheron::render::detail
{
    struct DenoiserHistory
    {
        std::array<gfx::TextureHandle, 2> signal{}, stats{}, guide{};  // guide: written by the caller (its frame's half-res normal + depth)
        u32 width{ 0 }, height{ 0 };                                   // render resolution
        u32 index{ 0 };
        u32 lastFrame{ 0 };
        bool written{ false };
    };

    struct DenoiserInputs
    {
        gfx::RGTexture raw{}, motion{}, depth{};   // half, half, full resolution
        gfx::RGTexture guide{}, prevGuide{};       // imports of history.guide[index] / [index ^ 1]
        bool historyValid{ false };
        bool suppressFireflies{ false };           // no texel of the raw signal may outshine all its neighbours
        u32 levels{ 3 };                           // a-trous levels: 1, 2, 4, ... texels
        const char* names[3]{ "Denoise Temporal", "Denoise Spatial", "Denoise Upsample" };  // pass names (static strings)
        std::function<void(gfx::RGBuilder&)> readSky;
    };

    class SignalDenoiser : NonCopyable
    {
    public:
        explicit SignalDenoiser(gfx::GfxDevice& device);
        ~SignalDenoiser();

        [[nodiscard]] bool ready() const;
        // (Re)creates the textures on a size change and advances the ping-pong. Returns whether last frame's data is usable.
        bool beginView(DenoiserHistory& h, u32 width, u32 height, u32 frame, bool cut);
        void release(DenoiserHistory& h);
        // Returns the denoised signal at render resolution (RGBA16F).
        gfx::RGTexture addPasses(gfx::RenderGraph& graph, const WorldViewCB& cb, DenoiserHistory& h, const DenoiserInputs& in);

    private:
        gfx::GfxDevice& m_device;
        gfx::PipelineHandle m_temporal, m_atrous, m_upsample;
    };
}
