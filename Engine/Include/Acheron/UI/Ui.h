#pragma once
// =====================================================================================
// AcheronUI — immediate-mode UI toolkit for the editor and in-game tools (from scratch).
//
//   ui.beginPanel("Inspector", rect);
//   if (ui.button("Add Component")) ...;
//   ui.dragFloat3("Position", t.position, 0.05f);
//   ui.endPanel();
//
// Each frame produces a DrawData (vertices, indices, clip-rect commands) that
// UiRenderer turns into one GPU pass. Widgets keep no retained state beyond ids
// (hover/active/focus) and per-id storage (scroll offsets, tree open flags).
// =====================================================================================

#include <Acheron/Math/Math.h>
#include <Acheron/Platform/AppWindow.h>
#include <array>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace acheron::ui
{
    struct Rect
    {
        f32 x{ 0 }, y{ 0 }, w{ 0 }, h{ 0 };
        [[nodiscard]] f32 right() const noexcept { return x + w; }
        [[nodiscard]] f32 bottom() const noexcept { return y + h; }
        [[nodiscard]] bool contains(f32 px, f32 py) const noexcept { return px >= x && py >= y && px < x + w && py < y + h; }
        [[nodiscard]] Rect intersect(const Rect& o) const noexcept
        {
            const f32 l = (std::max)(x, o.x), t = (std::max)(y, o.y);
            const f32 r = (std::min)(right(), o.right()), b = (std::min)(bottom(), o.bottom());
            return { l, t, (std::max)(0.0f, r - l), (std::max)(0.0f, b - t) };
        }
        [[nodiscard]] Rect shrink(f32 d) const noexcept { return { x + d, y + d, (std::max)(0.0f, w - 2 * d), (std::max)(0.0f, h - 2 * d) }; }
    };

    // Colours are RGBA8 packed (R in the low byte), display-encoded.
    [[nodiscard]] constexpr u32 rgba(u32 r, u32 g, u32 b, u32 a = 255) noexcept { return r | (g << 8) | (b << 16) | (a << 24); }
    [[nodiscard]] constexpr u32 withAlpha(u32 c, u32 a) noexcept { return (c & 0x00FFFFFFu) | (a << 24); }

    struct Style
    {
        f32 scale{ 1.0f };
        f32 fontSize{ 15.0f };
        f32 padding{ 8.0f };
        f32 itemSpacing{ 4.0f };
        f32 framePadding{ 4.0f };
        f32 indent{ 16.0f };
        f32 scrollbarWidth{ 10.0f };
        f32 labelWidthRatio{ 0.38f };  // property rows: label column share

        u32 text           = rgba(222, 224, 230);
        u32 textDim        = rgba(140, 145, 155);
        u32 windowBg       = rgba(30, 31, 35);
        u32 panelBg        = rgba(36, 37, 42);
        u32 headerBg       = rgba(24, 25, 28);
        u32 border         = rgba(18, 18, 21);
        u32 frameBg        = rgba(22, 23, 26);
        u32 frameHover     = rgba(44, 46, 53);
        u32 button         = rgba(52, 54, 62);
        u32 buttonHover    = rgba(66, 69, 80);
        u32 buttonActive   = rgba(40, 42, 48);
        u32 accent         = rgba(232, 128, 36);
        u32 accentDim      = rgba(150, 82, 26);
        u32 selection      = rgba(70, 92, 140);
        u32 selectionHover = rgba(56, 60, 72);
        u32 checkMark      = rgba(240, 150, 60);
        u32 axisX          = rgba(214, 70, 70);
        u32 axisY          = rgba(110, 180, 70);
        u32 axisZ          = rgba(70, 120, 220);
        u32 popupBg        = rgba(40, 41, 47);
        u32 tooltipBg      = rgba(16, 16, 18, 240);
    };

    struct DrawVertex
    {
        Vec2 pos;
        Vec2 uv;
        u32 color;
        u32 texture;  // bindless SRV, kInvalidIndex = solid, font atlas handled by the renderer
    };

    struct DrawCommand
    {
        Rect clip;
        u32 indexOffset{ 0 };
        u32 indexCount{ 0 };
    };

    struct DrawList
    {
        std::vector<DrawVertex> vertices;
        std::vector<u32> indices;
        std::vector<DrawCommand> commands;
        std::vector<Rect> clipStack;

        void clear();
        void pushClip(const Rect& r, bool intersectWithCurrent = true);
        void popClip();
        [[nodiscard]] const Rect& clip() const { return clipStack.back(); }

        void rectFilled(const Rect& r, u32 color);
        void rect(const Rect& r, u32 color, f32 thickness = 1.0f);
        void gradientV(const Rect& r, u32 top, u32 bottom);
        void line(Vec2 a, Vec2 b, u32 color, f32 thickness = 1.0f);
        void triangle(Vec2 a, Vec2 b, Vec2 c, u32 color);
        void circleFilled(Vec2 center, f32 radius, u32 color, u32 segments = 20);
        // Round corners with soft edges; without a radius the same as rectFilled and rect.
        void roundedFilled(const Rect& r, f32 radius, u32 color);
        void roundedRect(const Rect& r, f32 radius, u32 color, f32 thickness = 1.0f);
        void image(const Rect& r, u32 texture, Vec2 uv0 = { 0, 0 }, Vec2 uv1 = { 1, 1 }, u32 tint = 0xFFFFFFFFu);
        void glyphQuad(const Rect& r, Vec2 uv0, Vec2 uv1, u32 color, u32 texture);
        // Everything drawn with exactly the clip `from` gets another one: for vertices that are moved after they were made.
        void reclip(const Rect& from, const Rect& to);

    private:
        void ensureCommand();
        void ring(const Rect& r, f32 radius, u32 color, u32 perCorner);
    };

    // DrawVertex::texture of glyphs: the atlas and this mark; kInvalidIndex has it too but means no texture.
    inline constexpr u32 kFontTexture = 0x80000000u, kSmoothFont = 0x40000000u;  // smooth: not in its own size or turned

    inline constexpr u32 kColorPicture = 0x10000000u;  // T26.9: of an sRGB texture: reading it gives light, the screen wants display values
    inline constexpr u32 kSquarePixels = 0x20000000u;  // T25.7: of a picture: its pixels stay squares
    inline constexpr u32 kMipmapped = 0x40000000u;  // of a picture: smaller than it is from its mip maps

    inline constexpr u32 kFinestShift = 24;  // of a picture, 4 bits: its finest mip map that is loaded

    // The character that begins at `i`, which then stands behind it.
    [[nodiscard]] u32 nextCodepoint(std::string_view utf8, usize& i);

    struct Glyph
    {
        f32 x0, y0, x1, y1;  // quad relative to pen (y relative to line top)
        f32 u0, v0, u1, v1;
        f32 advance;
    };

    // Grayscale-antialiased bitmap font rasterized with GDI (GetGlyphOutline) at runtime.
    class Font
    {
    public:
        bool build(const wchar_t* face, f32 pixelHeight);
        // T25.10: letters that are not there yet, of any script Windows has a typeface for. True: the atlas is another one.
        bool add(std::span<const u32> letters);
        [[nodiscard]] static bool standard(u32 codepoint) noexcept;  // build() has made it
        [[nodiscard]] const Glyph& glyph(u32 codepoint) const;
        [[nodiscard]] f32 lineHeight() const noexcept { return m_lineHeight; }
        [[nodiscard]] f32 measure(std::string_view utf8) const;
        [[nodiscard]] usize fitChars(std::string_view utf8, f32 maxWidth) const;  // byte count that fits

        std::vector<u8> atlas;  // R8 coverage
        u32 atlasWidth{ 0 }, atlasHeight{ 0 };
        u32 textureSrv{ kInvalidIndex };  // with kFontTexture

    private:
        bool draw(std::span<const u32> letters);
        std::wstring m_face;
        f32 m_pixels{ 0.0f }, m_ascent{ 0.0f };
        u32 m_penX{ 1 }, m_penY{ 1 }, m_rowHeight{ 0 };  // where the atlas goes on
        std::unordered_map<u32, Glyph> m_glyphs;
        Glyph m_fallback{};
        f32 m_lineHeight{ 16.0f };
    };

    enum class Icon : u8 { Play, Pause, Stop, ArrowRight, ArrowDown, Check, Plus, Cross, Cube, Light, Camera, Folder, Eye, Translate, Rotate, Scale, Lock };

    // Per-frame result state of the previous item (for tooltips / context menus).
    struct ItemState
    {
        u32 id{ 0 };
        Rect rect{};
        bool hovered{ false };
        bool active{ false };
        bool clicked{ false };
        bool doubleClicked{ false };
        bool rightClicked{ false };
    };

    class Context
    {
    public:
        Context();

        void setFont(Font* font) noexcept { m_font = font; }
        [[nodiscard]] Font& font() noexcept { return *m_font; }
        [[nodiscard]] Style& style() noexcept { return m_style; }

        void beginFrame(const platform::InputState& input, f32 width, f32 height, f32 dt);
        void endFrame();
        [[nodiscard]] const DrawList& mainList() const noexcept { return m_main; }
        [[nodiscard]] const DrawList& overlayList() const noexcept { return m_overlay; }
        [[nodiscard]] platform::CursorShape cursorShape() const noexcept { return m_cursor; }
        [[nodiscard]] bool wantsKeyboard() const noexcept { return m_focusId != 0; }
        [[nodiscard]] bool isMouseOverPopup() const noexcept { return m_hoverPopup != 0; }
        [[nodiscard]] f32 time() const noexcept { return m_time; }

        // ---- ids ----------------------------------------------------------------------
        [[nodiscard]] u32 id(std::string_view label) const;
        // For scripted input: remembers where the widget of each label was drawn. Other things can be named with mark().
        void recordLabels(bool on) noexcept { m_recordLabels = on; }
        void mark(std::string_view label, const Rect& r);
        [[nodiscard]] std::optional<Vec2> whereIs(std::string_view label) const;  // the middle of it, in the last frame
        void pushId(std::string_view s);
        void pushId(u64 v);
        void popId();

        // ---- panels / layout ---------------------------------------------------------
        void beginPanel(std::string_view name, const Rect& rect, bool scrollable = true, u32 background = 0);
        void endPanel();
        bool beginChild(std::string_view name, Vec2 size, bool border = true);  // size.y <= 0 => fill
        void endChild();
        [[nodiscard]] Rect contentRegion() const;  // remaining area from cursor
        [[nodiscard]] f32 availableWidth() const;
        [[nodiscard]] Vec2 cursor() const noexcept { return m_cursorPos; }
        void setCursor(Vec2 p) noexcept { m_cursorPos = p; }
        Rect allocate(f32 width, f32 height);  // reserves layout space
        void sameLine(f32 spacing = -1.0f);
        void leaveRight(f32 width) { panel().right = width; }  // widgets of the full width end before it; 0: to the edge again
        void spacing(f32 amount = -1.0f);
        void separator();
        void indent(f32 amount = -1.0f);
        void unindent(f32 amount = -1.0f);
        [[nodiscard]] f32 frameHeight() const noexcept;
        [[nodiscard]] DrawList& draw() noexcept { return *m_list; }

        // ---- widgets -------------------------------------------------------------------
        void text(std::string_view s, u32 color = 0);
        void textWrapped(std::string_view s, u32 color = 0);  // breaks at spaces
        template <typename... A>
        void textf(std::format_string<A...> f, A&&... a) { text(std::format(f, std::forward<A>(a)...)); }
        void textDim(std::string_view s) { text(s, m_style.textDim); }
        void heading(std::string_view s);
        bool button(std::string_view label, Vec2 size = { 0, 0 });
        bool iconButton(std::string_view id, Icon icon, bool active = false, std::string_view tooltipText = {}, f32 size = 0);
        bool checkbox(std::string_view label, bool& v);
        bool dragFloat(std::string_view label, f32& v, f32 speed = 0.1f, f32 min = 0, f32 max = 0, const char* fmt = "{:.3f}");
        bool dragFloat3(std::string_view label, Vec3& v, f32 speed = 0.1f, f32 min = 0, f32 max = 0);
        bool dragDouble3(std::string_view label, DVec3& v, f32 speed = 0.1f, f32 min = 0, f32 max = 0);  // T10.1: positions
        bool dragInt(std::string_view label, i32& v, f32 speed = 0.2f, i32 min = 0, i32 max = 0);
        bool sliderFloat(std::string_view label, f32& v, f32 min, f32 max, u32 decimals = 3);
        bool inputText(std::string_view label, std::string& v, bool full = false);
        bool searchText(std::string_view label, std::string& v, bool full = false);  // follows every key; true when it changed
        bool colorEdit(std::string_view label, Vec3& rgb);
        bool combo(std::string_view label, i32& current, std::span<const std::string> items);
        bool selectable(std::string_view label, bool selected, f32 height = 0, bool fullWidth = true);
        // Tree node: returns true when open. `clicked` reports a click on the row.
        bool treeNode(std::string_view label, u32 nodeId, bool selected, bool leaf, bool& clicked, bool defaultOpen = false, Icon icon = Icon::Cube);
        void treePop();
        bool collapsingHeader(std::string_view label, bool defaultOpen = true, bool* removeRequested = nullptr);
        void image(u32 texture, Vec2 size, Vec2 uv0 = { 0, 0 }, Vec2 uv1 = { 1, 1 });
        void progressBar(f32 fraction, std::string_view overlay = {});
        void plotLines(std::string_view label, std::span<const f32> values, f32 minV, f32 maxV, f32 height);
        void icon(Icon i, const Rect& r, u32 color);

        // Property row: label in the left column, then calls the editor widget in the right.
        void propertyLabel(std::string_view label);

        // ---- containers ------------------------------------------------------------------
        // "Material Graph|Material": the second name is shown when there is no room for all the first ones.
        bool tabBar(std::string_view id, std::span<const std::string> tabs, i32& active);
        bool splitter(std::string_view id, const Rect& r, bool vertical, f32& value, f32 minV, f32 maxV);

        // ---- menus & popups ---------------------------------------------------------------
        bool beginMenuBar(const Rect& r);
        void endMenuBar();
        bool beginMenu(std::string_view label);
        void endMenu();
        bool beginSubMenu(std::string_view label);  // an entry that opens another list beside it
        void endSubMenu() { endPopup(); }
        bool menuItem(std::string_view label, std::string_view shortcut = {}, bool checked = false, bool enabled = true);
        void openPopup(std::string_view id);
        bool beginPopup(std::string_view id, f32 width = 0);
        bool beginContextPopup(std::string_view id);  // opens on right-click of the last item
        void endPopup();
        void closeCurrentPopup();
        void tooltip(std::string_view text);  // for the last item

        [[nodiscard]] const ItemState& lastItem() const noexcept { return m_last; }
        [[nodiscard]] const platform::InputState& input() const noexcept { return *m_input; }
        [[nodiscard]] bool isHovering(const Rect& r) const;  // honours clipping and popups
        void setKeyboardFocus(u32 id) noexcept { m_focusId = id; }
        void focusText(std::string_view label, std::string_view text, bool selected = false);  // of an input field that is about to be drawn
        // What is being typed into a field; null when it does not have the keyboard.
        [[nodiscard]] const std::string* typing(std::string_view label) const { return m_focusId == id(label) ? &m_editBuffer : nullptr; }
        [[nodiscard]] bool anyItemActive() const noexcept { return m_activeId != 0; }

        // Text drawing helpers
        void drawText(DrawList& list, Vec2 pos, std::string_view s, u32 color, f32 clipRight = 1e9f, f32 scale = 1.0f);
        [[nodiscard]] f32 textWidth(std::string_view s) const { return m_font->measure(s); }

    private:
        struct PanelState
        {
            Rect rect, inner;
            Vec2 startCursor;
            f32 right{ 0 };
            f32 scroll{ 0 };
            f32 contentHeight{ 0 };
            bool scrollable{ true };
            u32 id{ 0 };
            f32 indent{ 0 };
            f32 lineHeight{ 0 };
            f32 prevLineY{ 0 };
            f32 prevLineRight{ 0 };
            f32 sameLineSpacing{ -1 };
            Vec2 savedCursor{};
            DrawList* savedList{ nullptr };
            u32 savedPopup{ 0 };
            bool isPopup{ false };
        };
        struct PopupState
        {
            u32 id{ 0 };
            Vec2 pos{};
            Rect rect{};
            bool isMenu{ false };
            u32 frame{ 0 };
        };

        bool behavior(u32 id, const Rect& r, bool& hovered, bool& held, bool allowOverlap = false);
        void setLastItem(u32 id, const Rect& r, bool hovered, bool clicked);
        bool dragScalar(u32 id, const Rect& r, f64& value, f32 speed, f64 mn, f64 mx, bool isInt, const char* fmt, u32 accent);
        bool textEdit(u32 id, const Rect& r, std::string& value, bool selectAllOnFocus);
        void beginPopupList(const Rect& r, u32 key);
        void endPopupList();
        [[nodiscard]] f32& storage(u32 id, f32 def);
        [[nodiscard]] PanelState& panel() { return m_panels.back(); }

        Style m_style{};
        Font* m_font{ nullptr };
        const platform::InputState* m_input{ nullptr };
        DrawList m_main, m_overlay;
        DrawList* m_list{ &m_main };
        f32 m_width{ 0 }, m_height{ 0 }, m_time{ 0 };
        u32 m_frame{ 0 };

        std::vector<u32> m_idStack;
        bool m_recordLabels{ false };
        mutable std::unordered_map<u32, std::string> m_labels;  // by id, of this frame
        std::unordered_map<std::string, Rect> m_places, m_lastPlaces;
        std::vector<PanelState> m_panels;
        Vec2 m_cursorPos{};
        bool m_sameLine{ false };

        u32 m_hotId{ 0 }, m_activeId{ 0 }, m_focusId{ 0 };
        Rect m_focusRect{};
        bool m_focusSeen{ false };
        bool m_activeIdSeen{ false };
        bool m_activeIdIsDrag{ false };
        Vec2 m_activeStart{};
        f64 m_dragValueStart{ 0 };
        f32 m_dragAccum{ 0 };
        std::string m_editBuffer;
        usize m_caret{ 0 };
        bool m_selectAll{ false };
        u32 m_editingId{ 0 };     // drag widget switched to text entry
        u32 m_editCommitId{ 0 };

        std::vector<PopupState> m_popups;        // open popup stack
        std::vector<std::pair<u32, Rect>> m_popupRectsPrev;  // for hover blocking
        u32 m_currentPopup{ 0 };
        u32 m_hoverPopup{ 0 };    // the topmost one below the mouse
        bool m_inMenuBar{ false };
        Vec2 m_menuBarCursor{};
        Rect m_menuBarRect{};
        u32 m_openMenu{ 0 };
        bool m_menuJustOpened{ false };
        u32 m_openPopupRequest{ 0 };
        bool m_closePopupRequest{ false };

        std::unordered_map<u32, f32> m_storage;
        ItemState m_last{};
        platform::CursorShape m_cursor{ platform::CursorShape::Arrow };
        std::string m_tooltip;
        Vec2 m_tooltipPos{};
    };
}
