#pragma once

#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Gfx/RenderGraph.h>
#include <Acheron/UI/Ui.h>
#include <span>

namespace acheron::ui
{
    // Draws an AcheronUI frame (main + overlay lists) in one render-graph pass.
    class UiRenderer : NonCopyable
    {
    public:
        UiRenderer(gfx::GfxDevice& device, DXGI_FORMAT targetFormat);
        ~UiRenderer();

        // Uploads the glyph atlas and stores its bindless index in font.textureSrv. Any number of fonts; one that is given
        // again gets its new atlas and the old one goes.
        void uploadFont(Font& font);
        u32 playerDisplay{ 0 };  // T25.10: RenderSettings::playerDisplay(), for games

        // `sampled` lists render-graph textures the UI samples (e.g. viewports) so the graph
        // transitions them to shader-readable state first. clearColor null: drawn over what is there (T15.3).
        void addPass(gfx::RenderGraph& graph, gfx::RGTexture target, const Context& ui, std::span<const gfx::RGTexture> sampled,
                     const f32 clearColor[4]);

    private:
        gfx::GfxDevice& m_device;
        gfx::PipelineHandle m_pso{};
        struct Atlas { gfx::TextureHandle texture; u32 srv; };
        std::vector<Atlas> m_fonts;
    };
}
