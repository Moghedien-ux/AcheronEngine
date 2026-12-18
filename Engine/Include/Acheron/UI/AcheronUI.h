#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <Acheron/RHI/D3D12Device.h>
#include <Acheron/RHI/D3D12ShaderCompiler.h>
#include <Acheron/UI/AcheronFont.h>
#include <Windows.h>
#include <array>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace acheron::ui
{
    struct Rect
    {
        f32 x{ 0.0f }, y{ 0.0f }, w{ 0.0f }, h{ 0.0f };

        [[nodiscard]] f32 right()  const noexcept { return x + w; }
        [[nodiscard]] f32 bottom() const noexcept { return y + h; }
        [[nodiscard]] Vec2 pos()   const noexcept { return { x, y }; }
        [[nodiscard]] Vec2 size()  const noexcept { return { w, h }; }
        [[nodiscard]] Vec2 center() const noexcept { return { x + w * 0.5f, y + h * 0.5f }; }
        [[nodiscard]] bool empty() const noexcept { return w <= 0.0f || h <= 0.0f; }

        [[nodiscard]] bool contains(Vec2 p) const noexcept
        {
            return p.x >= x && p.x <= (x + w) && p.y >= y && p.y <= (y + h);
        }

        [[nodiscard]] Rect inset(f32 pad) const noexcept
        {
            return { x + pad, y + pad, (std::max)(0.0f, w - pad * 2.0f), (std::max)(0.0f, h - pad * 2.0f) };
        }

        [[nodiscard]] Rect inset(f32 padX, f32 padY) const noexcept
        {
            return { x + padX, y + padY, (std::max)(0.0f, w - padX * 2.0f), (std::max)(0.0f, h - padY * 2.0f) };
        }

        [[nodiscard]] Rect intersect(const Rect& o) const noexcept
        {
            const f32 nx0 = (std::max)(x, o.x);
            const f32 ny0 = (std::max)(y, o.y);
            const f32 nx1 = (std::min)(right(), o.right());
            const f32 ny1 = (std::min)(bottom(), o.bottom());
            return { nx0, ny0, (std::max)(0.0f, nx1 - nx0), (std::max)(0.0f, ny1 - ny0) };
        }
    };

    struct Color
    {
        f32 r{ 1.0f }, g{ 1.0f }, b{ 1.0f }, a{ 1.0f };

        static constexpr Color rgba(f32 r_, f32 g_, f32 b_, f32 a_ = 1.0f) noexcept { return { r_, g_, b_, a_ }; }
        static constexpr Color hex(u32 rrggbb, f32 alpha = 1.0f) noexcept
        {
            return {
                static_cast<f32>((rrggbb >> 16) & 0xFFu) / 255.0f,
                static_cast<f32>((rrggbb >>  8) & 0xFFu) / 255.0f,
                static_cast<f32>( rrggbb        & 0xFFu) / 255.0f,
                alpha
            };
        }
        [[nodiscard]] Color withAlpha(f32 na) const noexcept { return { r, g, b, na }; }
        [[nodiscard]] Color brighten(f32 mul) const noexcept
        {
            return { (std::min)(1.0f, r * mul), (std::min)(1.0f, g * mul), (std::min)(1.0f, b * mul), a };
        }
        static Color lerp(Color c0, Color c1, f32 t) noexcept
        {
            return { c0.r + (c1.r - c0.r) * t, c0.g + (c1.g - c0.g) * t, c0.b + (c1.b - c0.b) * t, c0.a + (c1.a - c0.a) * t };
        }
    };

    // Signature Acheron 16.0 Studio — Refined Professional Dark Palette
    namespace Theme
    {
        inline constexpr Color bgCanvas       = Color::hex(0x0A0B0E);
        inline constexpr Color bgPanel        = Color::hex(0x12141A);
        inline constexpr Color bgPanelDeep    = Color::hex(0x0E1015);
        inline constexpr Color bgSurface      = Color::hex(0x191C24);
        inline constexpr Color bgSurfaceHover = Color::hex(0x222732);
        inline constexpr Color bgElevated     = Color::hex(0x1D212C);
        inline constexpr Color bgHeaderTop    = Color::hex(0x161921);
        inline constexpr Color bgHeaderBot    = Color::hex(0x0F1118);
        inline constexpr Color bgInput        = Color::hex(0x0B0D12);
        inline constexpr Color bgMenuBar      = Color::hex(0x0E1015);
        inline constexpr Color bgToolbarTop   = Color::hex(0x15181F);
        inline constexpr Color bgToolbarBot   = Color::hex(0x10131A);

        inline constexpr Color borderSubtle   = Color::hex(0x2A2E3A);
        inline constexpr Color borderStrong   = Color::hex(0x3C4456);
        inline constexpr Color borderFocus    = Color::hex(0x22D3EE);

        inline constexpr Color accentAmber    = Color::hex(0xF59E0B);
        inline constexpr Color accentAmberDk  = Color::hex(0xB45309);
        inline constexpr Color accentCyan     = Color::hex(0x22D3EE);
        inline constexpr Color accentCyanDk   = Color::hex(0x0E7490);
        inline constexpr Color accentEmerald  = Color::hex(0x10B981);
        inline constexpr Color accentEmeraldDk= Color::hex(0x0B825B);
        inline constexpr Color accentCrimson  = Color::hex(0xEF4444);
        inline constexpr Color accentViolet   = Color::hex(0xA855F7);
        inline constexpr Color accentSky      = Color::hex(0x38BDF8);
        inline constexpr Color accentRose     = Color::hex(0xF43F5E);

        inline constexpr Color textPrimary    = Color::hex(0xE5E7EB);
        inline constexpr Color textSecondary  = Color::hex(0x9CA3AF);
        inline constexpr Color textMuted      = Color::hex(0x6B7280);
        inline constexpr Color textDim        = Color::hex(0x4B5563);
        inline constexpr Color transparent    = Color::rgba(0, 0, 0, 0);
    }

    enum class DrawLayer : u8
    {
        Base    = 0, // Docked studio chrome, panels, inspector, workbench tabs
        Overlay = 1, // Floating viewport HUD, 3D ViewCube, Play HUD
        Popup   = 2, // Dropdown menus, context menus, HSV color picker, modals
        Tooltip = 3, // Topmost tooltips
        Count   = 4
    };

    enum class TextAlign : u8 { Left = 0, Center, Right };
    enum class CursorShape : u8 { Arrow = 0, ResizeEW, ResizeNS, IBeam, Hand };

    struct ButtonStyle
    {
        Color fillTop{ Theme::bgSurface };
        Color fillBot{ Color::hex(0x131722) };
        Color hoverTop{ Theme::bgSurfaceHover };
        Color hoverBot{ Theme::bgSurface };
        Color activeCol{ Theme::accentAmberDk };
        Color border{ Theme::borderSubtle };
        Color textCol{ Theme::textPrimary };
        f32   radius{ 5.0f };
        FontId font{ FontId::Regular };
        bool  disabled{ false };

        static ButtonStyle accent(Color c) noexcept
        {
            ButtonStyle s{};
            s.fillTop   = c;
            s.fillBot   = c.brighten(0.78f);
            s.hoverTop  = c.brighten(1.14f);
            s.hoverBot  = c.brighten(0.90f);
            s.activeCol = c.brighten(0.70f);
            s.border    = c.brighten(1.25f).withAlpha(0.6f);
            s.textCol   = Color::hex(0xFFFFFF);
            s.font      = FontId::Bold;
            return s;
        }
        static ButtonStyle ghost() noexcept
        {
            ButtonStyle s{};
            s.fillTop  = Theme::transparent;
            s.fillBot  = Theme::transparent;
            s.hoverTop = Theme::bgSurfaceHover;
            s.hoverBot = Theme::bgSurfaceHover;
            s.border   = Theme::transparent;
            return s;
        }
    };

    struct UiVertex
    {
        f32 pos[2];
        f32 uv[2];
        f32 color[4];
        f32 color2[4];
        f32 rect[4];
        f32 params[4];
        f32 borderCol[4];
        u32 flags;
    };

    // Native DirectX 12 Hardware-Accelerated Studio UI Framework (Zero External UI Dependencies!)
    class AcheronUI final : NonCopyable
    {
    public:
        AcheronUI(rhi::D3D12Device& device, HWND hwnd,
                  DXGI_FORMAT backBufferFormat = DXGI_FORMAT_R8G8B8A8_UNORM);
        ~AcheronUI();

        bool handleWin32Message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

        void beginFrame(u32 screenW, u32 screenH, f32 dt, f32 elapsedTime);
        void endFrame();
        void render(ID3D12GraphicsCommandList* cmdList, u32 frameSlot);

        // Input capture queries for 3D viewport isolation
        [[nodiscard]] bool wantsCaptureMouse() const noexcept;
        [[nodiscard]] bool wantsCaptureKeyboard() const noexcept;
        void registerPanelRect(Rect r);

        // Input state accessors (for custom canvases like Conduit/Prism/Sequencer/ViewCube)
        [[nodiscard]] Vec2 mousePos() const noexcept { return m_mousePos; }
        [[nodiscard]] Vec2 mouseDelta() const noexcept { return m_mouseDelta; }
        [[nodiscard]] f32  wheelDelta() const noexcept { return m_wheelDelta; }
        [[nodiscard]] bool mouseDown(int btn) const noexcept { return btn >= 0 && btn < 3 && m_mouseDown[btn]; }
        [[nodiscard]] bool mousePressed(int btn) const noexcept { return btn >= 0 && btn < 3 && m_mousePressed[btn]; }
        [[nodiscard]] bool mouseReleased(int btn) const noexcept { return btn >= 0 && btn < 3 && m_mouseReleased[btn]; }
        [[nodiscard]] bool mouseDoubleClicked() const noexcept { return m_mouseDblClick; }
        [[nodiscard]] bool keyDown(int vk) const noexcept { return vk >= 0 && vk < 256 && m_keysDown[vk]; }
        [[nodiscard]] bool keyPressed(int vk) const noexcept { return vk >= 0 && vk < 256 && m_keysPressed[vk]; }
        [[nodiscard]] bool ctrlDown() const noexcept { return keyDown(VK_CONTROL); }
        [[nodiscard]] bool shiftDown() const noexcept { return keyDown(VK_SHIFT); }
        [[nodiscard]] bool altDown() const noexcept { return keyDown(VK_MENU); }
        [[nodiscard]] f32  screenWidth() const noexcept { return m_screenW; }
        [[nodiscard]] f32  screenHeight() const noexcept { return m_screenH; }
        [[nodiscard]] f32  elapsedTime() const noexcept { return m_elapsedTime; }
        [[nodiscard]] const FontAtlas& fonts() const noexcept { return m_fonts; }

        // ID & Layer & Clip Stack
        void pushId(std::string_view s);
        void pushId(u64 v);
        void popId();
        [[nodiscard]] u64 makeId(std::string_view label) const noexcept;

        void setLayer(DrawLayer layer);
        [[nodiscard]] DrawLayer currentLayer() const noexcept { return m_layer; }
        void pushClipRect(Rect r, bool intersectCurrent = true);
        void popClipRect();
        [[nodiscard]] Rect currentClipRect() const noexcept;
        [[nodiscard]] bool isHovered(Rect r) const noexcept;
        void setCursor(CursorShape shape) noexcept { m_desiredCursor = shape; }

        // Deferred Popup & Tooltip Management
        void openPopup(u64 id, Vec2 anchor);
        void closePopup(u64 id);
        void closeAllPopups();
        [[nodiscard]] bool isPopupOpen(u64 id) const noexcept { return m_openPopupId == id; }
        [[nodiscard]] bool hasOpenPopup() const noexcept { return m_openPopupId != 0; }
        [[nodiscard]] Vec2 popupAnchor() const noexcept { return m_popupAnchor; }
        void setTooltip(std::string_view text);
        void deferPopupDraw(std::function<void()> fn) { m_deferredPopups.push_back(std::move(fn)); }

        // Active/Focus state
        [[nodiscard]] u64 activeId() const noexcept { return m_activeId; }
        [[nodiscard]] u64 focusedInputId() const noexcept { return m_focusedInputId; }
        void setActiveId(u64 id) noexcept { m_activeId = id; }
        void clearFocus() noexcept { m_focusedInputId = 0; }

        // =====================================================================
        // Hardware-Accelerated DirectX 12 SDF Drawing Primitives
        // =====================================================================
        void drawRect(Rect r, Color fill, f32 radius = 0.0f, Color border = Theme::transparent, f32 borderW = 0.0f, f32 shadowBlur = 0.0f);
        void drawRectGrad(Rect r, Color top, Color bot, f32 radius = 0.0f, Color border = Theme::transparent, f32 borderW = 0.0f, f32 shadowBlur = 0.0f);
        void drawCircle(Vec2 center, f32 radius, Color fill, Color border = Theme::transparent, f32 borderW = 0.0f, f32 glow = 0.0f);
        void drawImage(Rect r, u32 bindlessTexIdx, f32 radius = 4.0f, Color tint = { 1, 1, 1, 1 }, Color border = Theme::transparent, f32 borderW = 0.0f);
        void drawTriangle(Vec2 a, Vec2 b, Vec2 c, Color col);
        void drawLine(Vec2 a, Vec2 b, f32 thickness, Color col);
        void drawBezierWire(Vec2 p0, Vec2 p1, Vec2 p2, Vec2 p3, f32 thickness, Color col, bool glow = false);
        void drawChevron(Vec2 center, f32 size, bool expanded, Color col);
        void drawCheckmark(Vec2 center, f32 size, Color col);
        void drawPlayIcon(Vec2 center, f32 size, Color col);
        void drawStopIcon(Vec2 center, f32 size, Color col);
        void drawPauseIcon(Vec2 center, f32 size, Color col);

        void drawText(Vec2 pos, std::string_view text, FontId font = FontId::Regular, Color col = Theme::textPrimary);
        void drawTextAligned(Rect r, std::string_view text, FontId font = FontId::Regular, Color col = Theme::textPrimary, TextAlign align = TextAlign::Left, f32 padX = 6.0f);
        void drawTextClipped(Rect r, std::string_view text, FontId font = FontId::Regular, Color col = Theme::textPrimary, f32 padX = 4.0f);

        void drawProgressBar(Rect r, f32 fraction, std::string_view overlay, Color barCol = Theme::accentAmber);
        void drawSparklineArea(Rect r, const f32* samples, usize count, usize offset, f32 maxVal, Color lineCol, Color fillCol);

        // =====================================================================
        // Studio Interactive Widgets
        // =====================================================================
        bool button(std::string_view idLabel, Rect r, std::string_view text, const ButtonStyle& style = {});
        bool toggleButton(std::string_view idLabel, Rect r, std::string_view text, bool active, Color activeAccent = Theme::accentAmber);
        bool checkbox(std::string_view idLabel, Rect r, std::string_view label, bool& value);
        bool sliderFloat(std::string_view idLabel, Rect r, std::string_view label, f32& val, f32 minV, f32 maxV, const char* fmt = "%.2f");
        bool dragFloat(std::string_view idLabel, Rect r, std::string_view label, f32& val, f32 speed, f32 minV, f32 maxV, const char* fmt = "%.2f");
        bool vec3Control(std::string_view idLabel, Rect r, std::string_view label, Vec3& v, f32 speed = 0.05f, f32 resetVal = 0.0f);
        bool textInput(std::string_view idLabel, Rect r, std::string& text, std::string_view placeholder = "", FontId font = FontId::Regular);
        bool codeEditor(std::string_view idLabel, Rect r, std::string& text, bool syntaxHighlight, bool* outCtrlS = nullptr);
        bool comboBox(std::string_view idLabel, Rect r, std::string_view label, const std::vector<std::string>& items, i32& selectedIdx);
        bool colorSwatch3(std::string_view idLabel, Rect r, std::string_view label, Vec3& rgb);
        bool colorSwatch4(std::string_view idLabel, Rect r, std::string_view label, Vec4& rgba);
        bool collapsingHeader(std::string_view idLabel, Rect r, std::string_view title, bool defaultOpen = true, Color accent = Theme::accentCyan);

        // Scrollable Container (returns scroll Y offset to subtract from child Y coords)
        f32  beginScrollArea(std::string_view idLabel, Rect viewportRect, f32 contentHeight);
        void endScrollArea();

        // Resizable Panel Splitters
        bool splitterVertical(std::string_view idLabel, f32 x, f32 y, f32 h, f32& widthRef, f32 minW, f32 maxW, bool invertDelta = false);
        bool splitterHorizontal(std::string_view idLabel, f32 x, f32 y, f32 w, f32& heightRef, f32 minH, f32 maxH, bool invertDelta = true);

        // Persistent widget helpers
        bool& collapseState(u64 id, bool defaultVal = true);
        f32&  scrollState(u64 id);

    private:
        struct DrawCmd
        {
            u32 vertexOffset{ 0 };
            u32 vertexCount{ 0 };
            Rect clipRect{};
        };

        struct LayerBuffer
        {
            std::vector<UiVertex> vertices;
            std::vector<DrawCmd> cmds;
            void clear() { vertices.clear(); cmds.clear(); }
        };

        struct ScrollCtx
        {
            u64 id{ 0 };
            Rect rect{};
            f32 contentH{ 0.0f };
        };

        void initPipeline();
        void emitQuad(const UiVertex& v0, const UiVertex& v1, const UiVertex& v2, const UiVertex& v3);
        void emitTri(const UiVertex& v0, const UiVertex& v1, const UiVertex& v2);
        void drawHsvColorPickerPopup(u64 popupId, Vec2 anchor, Vec3& rgb, f32* optAlpha);
        std::string getClipboardText() const;
        void setClipboardText(const std::string& text) const;

        rhi::D3D12Device& m_device;
        HWND m_hwnd{ nullptr };
        DXGI_FORMAT m_backBufferFormat{ DXGI_FORMAT_R8G8B8A8_UNORM };
        rhi::D3D12ShaderCompiler m_compiler;
        FontAtlas m_fonts;

        rhi::ComPtr<ID3D12RootSignature> m_rootSignature;
        rhi::ComPtr<ID3D12PipelineState> m_pso;

        static constexpr u32 kMaxVerticesPerFrame = 180000;
        std::array<rhi::ComPtr<ID3D12Resource>, kFramesInFlight> m_vbSlots;
        std::array<UiVertex*, kFramesInFlight> m_vbMapped{};

        std::array<LayerBuffer, static_cast<usize>(DrawLayer::Count)> m_layers{};
        DrawLayer m_layer{ DrawLayer::Base };
        std::vector<Rect> m_clipStack;
        std::vector<u64> m_idStack;
        std::vector<Rect> m_panelRects;
        std::vector<ScrollCtx> m_scrollStack;
        std::vector<std::function<void()>> m_deferredPopups;

        // Win32 Input Buffers
        Vec2 m_mousePos{ 0.0f, 0.0f };
        Vec2 m_prevMousePos{ 0.0f, 0.0f };
        Vec2 m_mouseDelta{ 0.0f, 0.0f };
        f32  m_wheelAccum{ 0.0f };
        f32  m_wheelDelta{ 0.0f };
        bool m_mouseDown[3]{};
        bool m_mousePressed[3]{};
        bool m_mouseReleased[3]{};
        bool m_mouseDblClick{ false };
        bool m_nextMousePressed[3]{};
        bool m_nextMouseReleased[3]{};
        bool m_nextMouseDblClick{ false };

        bool m_keysDown[256]{};
        bool m_keysPressed[256]{};
        bool m_nextKeysPressed[256]{};
        std::string m_charInput;
        std::string m_nextCharInput;

        f32 m_screenW{ 1600.0f };
        f32 m_screenH{ 920.0f };
        f32 m_dt{ 0.016f };
        f32 m_elapsedTime{ 0.0f };

        u64 m_activeId{ 0 };
        u64 m_focusedInputId{ 0 };
        usize m_textCaret{ 0 };
        usize m_textSelStart{ 0 };
        std::string m_inlineNumEditBuf;
        u64 m_inlineNumEditId{ 0 };
        f32 m_dragStartVal{ 0.0f };
        f32 m_dragStartMouseX{ 0.0f };

        u64  m_openPopupId{ 0 };
        Vec2 m_popupAnchor{ 0.0f, 0.0f };
        Rect m_activePopupRect{};
        bool m_popupOpenedThisFrame{ false };
        f32  m_pickerHue{ 0.55f };
        f32  m_pickerSat{ 0.75f };
        f32  m_pickerVal{ 0.90f };
        u64  m_pickerColorId{ 0 };

        std::string m_tooltipText;
        CursorShape m_desiredCursor{ CursorShape::Arrow };

        std::unordered_map<u64, bool> m_collapseStates;
        std::unordered_map<u64, f32>  m_scrollOffsets;
        std::unordered_map<u64, f32>  m_codeScrollY;
    };
}
