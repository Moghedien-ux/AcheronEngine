#pragma once
// T16.6: what the window shows while a game gets ready. The first start on a computer (and the first after a new graphics
// driver) takes the driver a while: it translates every shader for its card.

#include <Acheron/Game/Texts.h>
#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Gfx/RenderGraph.h>
#include <Acheron/Gfx/SwapChain.h>
#include <Acheron/Platform/AppWindow.h>
#include <Acheron/UI/UiRenderer.h>

#include <chrono>
#include <string>
#include <vector>

namespace acheron
{
    class StartPicture : NonCopyable
    {
    public:
        StartPicture(platform::AppWindow& window, gfx::GfxDevice& device, gfx::SwapChain& swapChain, gfx::RenderGraph& graph, ui::UiRenderer& renderer, std::string title)
            : m_window(window), m_device(device), m_swapChain(swapChain), m_graph(graph), m_renderer(renderer), m_title(std::move(title))
        {
            const f32 dpi = window.dpiScale();
            m_ready = m_large.build(L"Segoe UI Light", std::round(44.0f * dpi)) && m_small.build(L"Segoe UI", std::round(17.0f * dpi));
            if (!m_ready) return;
            (void)learn(m_large, m_title);
            m_renderer.uploadFont(m_large);
            m_renderer.uploadFont(m_small);
            m_context.setFont(&m_small);
            m_device.setLoading(true);
        }
        ~StartPicture() { end(); }

        // False: the window was closed. `share` < 0: nobody knows how long it takes.
        bool show(std::string_view text, f32 share)
        {
            if (!m_window.update()) return false;
            const auto now = std::chrono::steady_clock::now();
            if (!m_ready || m_window.minimized() || (m_shown && now - m_last < std::chrono::milliseconds(33))) return true;
            const f32 dt = m_shown ? std::chrono::duration<f32>(now - m_last).count() : 0.0f;
            m_last  = now;
            m_shown = true;
            if (m_window.consumeResize())
            {
                m_device.waitIdle();
                m_swapChain.resize((std::max)(1u, m_window.width()), (std::max)(1u, m_window.height()));
            }
            m_share = share < 0.0f ? -1.0f : (std::max)(m_share, share);  // never backwards
            if (m_text != text)
            {
                m_text = text;
                if (learn(m_small, text)) { m_device.waitIdle(); m_renderer.uploadFont(m_small); }
            }
            m_device.beginFrame();
            m_graph.reset();
            const gfx::RGTexture target = m_graph.importTexture(m_swapChain.currentBackBuffer(), D3D12_RESOURCE_STATE_PRESENT);
            const f32 w = static_cast<f32>(m_swapChain.extent().width), h = static_cast<f32>(m_swapChain.extent().height), dpi = m_window.dpiScale();
            m_context.beginFrame(m_window.input(), w, h, dt);
            ui::DrawList& d = m_context.draw();
            const f32 left = std::round(w * 0.08f), bar = std::round(h * 0.86f), wide = std::round(w * 0.84f), thick = std::round((std::max)(2.0f * dpi, 2.0f));
            write(d, m_large, { left, bar - m_large.lineHeight() - std::round(18.0f * dpi) }, m_title, ui::rgba(242, 242, 242));
            d.rectFilled({ left, bar, wide, thick }, ui::rgba(58, 58, 58));
            if (m_share >= 0.0f) d.rectFilled({ left, bar, std::round(wide * (std::min)(m_share, 1.0f)), thick }, ui::rgba(242, 242, 242));
            write(d, m_small, { left, bar + std::round(12.0f * dpi) }, text, ui::rgba(154, 154, 154));
            m_context.endFrame();
            static constexpr f32 kDark[4]{ 0.02f, 0.02f, 0.022f, 1.0f };
            m_renderer.addPass(m_graph, target, m_context, {}, kDark);
            m_graph.execute();
            m_swapChain.present();
            m_device.endFrame();
            return true;
        }

        void end() { m_device.setLoading(false); }

    private:
        // Letters the typeface did not bring: Greek, Japanese, ... True: its atlas is another one.
        static bool learn(ui::Font& font, std::string_view text)
        {
            std::vector<u32> more;
            for (usize i = 0; i < text.size();)
                if (const u32 c = ui::nextCodepoint(text, i); !ui::Font::standard(c)) more.push_back(c);
            return !more.empty() && font.add(more);
        }
        void write(ui::DrawList& d, ui::Font& font, Vec2 at, std::string_view text, u32 color)
        {
            m_context.setFont(&font);
            m_context.drawText(d, at, text, color);
        }

        platform::AppWindow& m_window;
        gfx::GfxDevice& m_device;
        gfx::SwapChain& m_swapChain;
        gfx::RenderGraph& m_graph;
        ui::UiRenderer& m_renderer;
        std::string m_title, m_text;
        ui::Font m_large, m_small;
        ui::Context m_context;
        std::chrono::steady_clock::time_point m_last{};
        f32 m_share{ -1.0f };
        bool m_ready{ false }, m_shown{ false };
    };
}
