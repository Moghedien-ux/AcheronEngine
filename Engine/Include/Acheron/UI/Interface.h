#pragma once
// =====================================================================================
// Acheron Interface (T24.4): a widget tree stored as a versioned JSON asset (.achui),
// styles from a shared style sheet (.achstyle), bindings to entity properties and facts,
// events, focus, animation, and the editor model behind the "Interface" tab.
//
//   achui::Screens screens;                       // a game has one in game::GameSession
//   screens.host.assets = &assets;
//   screens.open("Content/Interface/Hud.achui");
//   screens.update(&input, dt, fonts);
//   screens.draw(ui);
//
// Docs/Gameplay/Phase24.md, section T24.4.
// =====================================================================================

#include <Acheron/Core/Json.h>
#include <Acheron/Core/Types.h>
#include <Acheron/Game/Facts.h>
#include <Acheron/Math/Math.h>
#include <Acheron/Render/ThingWish.h>
#include <Acheron/UI/Ui.h>
#include <array>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace acheron
{
    namespace content { class AssetDatabase; }
    namespace entity { class EntityRuntime; }
    namespace world { class Scene; }
}

namespace acheron::achui
{
    inline constexpr std::string_view kExtension      = ".achui";
    inline constexpr std::string_view kStyleExtension = ".achstyle";
    inline constexpr u32 kFormatVersion = 1;
    inline constexpr u32 kMaxDepth      = 64;  // of nested widgets; deeper files are a placeholder
    inline constexpr u32 kMaxNesting    = 256; // brackets in the text, before the JSON parser itself is a risk

    // ---- widgets ----------------------------------------------------------------------
    // T26.15: what a Map widget shows, for the runtime's users and tests
    struct MapView { DVec3 middle{}; f32 metres{ 0 }, angle{ 0 }; u32 marks{ 0 }; std::string under; };  // width in m, radians to the east of north; `under`: the mark at the mouse

    enum class Kind : u8
    {
        Panel, Row, Column, Grid, Overlay, Scroll,
        Image, Text, Button, Bar, CheckBox, Slider, Choice, List, Spacer, Marker, Nested,
        Thing,  // T26.9: a mesh, a class or a character of the game in 3D
        Map,    // T26.15: the level from above (World/WorldMap.h)
        Count
    };
    [[nodiscard]] const char* kindName(Kind k) noexcept;
    [[nodiscard]] bool kindFromName(std::string_view name, Kind& out) noexcept;
    [[nodiscard]] bool isContainer(Kind k) noexcept;
    [[nodiscard]] bool isFocusable(Kind k) noexcept;

    // "#rrggbb", "#rrggbbaa", [r,g,b] or [r,g,b,a] (0..255); 0 when unreadable.
    [[nodiscard]] u32 parseColor(const JsonValue& value, u32 fallback = 0);
    [[nodiscard]] JsonValue colorJson(u32 color);

    // ---- styles -----------------------------------------------------------------------
    struct Style
    {
        std::string name;
        JsonValue raw;
        // Packed like ui::rgba (red in the lowest byte).
        u32 background{ ui::rgba(30, 31, 35) }, hovered{ ui::rgba(44, 46, 53) }, pressed{ ui::rgba(40, 42, 48) }, disabled{ ui::rgba(34, 34, 34) };
        u32 focused{ ui::rgba(232, 128, 36) };   // the frame around what the keys and the gamepad act on
        u32 selected{ ui::rgba(150, 82, 26) };   // the background while its binding "selected" is true
        u32 text{ ui::rgba(222, 224, 230) }, border{ ui::rgba(18, 18, 21) };
        u32 fill{ ui::rgba(232, 128, 36) }, fillDelay{ ui::rgba(255, 255, 255, 102) };
        f32 borderWidth{ 1.0f }, fontSize{ 18.0f }, spacing{ 6.0f }, radius{ 0.0f };
        std::array<f32, 4> padding{ 8.0f, 8.0f, 8.0f, 8.0f };  // left, top, right, bottom
        void read(const std::string& name, const JsonValue& json);
        void override(const JsonValue& widget);  // the same keys in a widget; its text colour is "textColor"
        [[nodiscard]] JsonValue write() const;
    };

    struct StyleSheet
    {
        std::string path, name;
        JsonValue raw;
        std::map<std::string, Style, std::less<>> styles;
        std::vector<std::string> errors;
        [[nodiscard]] static StyleSheet parse(std::string_view text, const std::string& path);
        [[nodiscard]] std::string write() const;
    };

    // ---- document ---------------------------------------------------------------------
    struct Widget
    {
        u32 id{ 0 };
        Kind kind{ Kind::Panel };
        std::string name;
        JsonValue raw;  // as read; unknown fields are kept when saving
        std::vector<Widget> children;

        // layout
        Vec2 anchorsMin{ 0, 0 }, anchorsMax{ 0, 0 };  // 0..1 of the parent, right = 1, bottom = 1
        std::array<f32, 4> offsets{ 0, 0, 0, 0 };      // left, top, right, bottom
        Vec2 pivot{ 0, 0 };
        Vec2 size{ 0, 0 };         // 0 = from the anchors (or the content)
        Vec2 translate{ 0, 0 }, scale{ 1, 1 };
        f32 rotation{ 0 }, opacity{ 1 };
        bool visible{ true }, enabled{ true };
        std::string style;

        std::map<std::string, std::string, std::less<>> bindings;  // target -> source
        std::map<std::string, std::string, std::less<>> events;    // trigger -> action

        // Set when it is shown: which style table (of a nested file) and which widget of the opened file it belongs to.
        u32 styles{ 0 }, owner{ 0 };

        [[nodiscard]] const JsonValue& field(std::string_view key) const noexcept { return raw[key]; }
        [[nodiscard]] std::string fieldText(std::string_view key, std::string fallback = {}) const;
        [[nodiscard]] f32 fieldNumber(std::string_view key, f32 fallback = 0.0f) const;

        [[nodiscard]] Widget* find(u32 widgetId) noexcept;
        [[nodiscard]] const Widget* find(u32 widgetId) const noexcept;
        [[nodiscard]] Widget* findByName(std::string_view widgetName) noexcept;
        // Depth first, parents before children. Returning false in `visit` stops.
        void walk(const std::function<bool(Widget&, u32 depth)>& visit, u32 depth = 0);
        void walk(const std::function<bool(const Widget&, u32 depth)>& visit, u32 depth = 0) const;
    };

    struct Document
    {
        std::string path, name;
        JsonValue raw;
        Vec2 reference{ 1920, 1080 };
        Vec2 safeArea{ 0, 0 };
        std::string styleSheet;
        bool pausesGame{ false }, takesInput{ false }, showsMouse{ false };
        bool subtitle{ false };    // T25.10: what is said; the player chooses how large
        bool closeOnBack{ true };  // Escape and B close it, when it takes the input
        std::map<std::string, Style, std::less<>> styles;  // of the document itself, on top of its style sheet
        Widget root;
        std::vector<std::string> errors;
        u32 nextId{ 1 };

        [[nodiscard]] static Document parse(std::string_view text, const std::string& path, std::string* error = nullptr);
        [[nodiscard]] std::string write() const;
        [[nodiscard]] u32 widgetCount() const;
        [[nodiscard]] Widget* find(u32 widgetId) noexcept;
        [[nodiscard]] const Widget* find(u32 widgetId) const noexcept;
        [[nodiscard]] Widget* findByName(std::string_view widgetName) noexcept;
        [[nodiscard]] std::vector<std::string> collectErrors() const;
    };

    [[nodiscard]] JsonValue defaultWidget(Kind kind, const std::string& name, u32 id);
    [[nodiscard]] std::string newDocumentText(const std::string& name);
    [[nodiscard]] std::string newStyleText();

    // ---- runtime ----------------------------------------------------------------------
    // One typeface in every size that is asked for, so that text is sharp at each of them. `upload` gives an atlas to the
    // graphics card (ui::UiRenderer::uploadFont); without it text can be measured but not seen.
    class Fonts : NonCopyable
    {
    public:
        explicit Fonts(std::function<void(ui::Font&)> upload = {}, std::wstring face = L"Segoe UI") : m_upload(std::move(upload)), m_face(std::move(face)) {}
        struct Sized
        {
            const ui::Font* font{ nullptr };
            f32 scale{ 1.0f };
            [[nodiscard]] f32 lineHeight() const { return font->lineHeight() * scale; }
            [[nodiscard]] f32 measure(std::string_view s) const { return font->measure(s) * scale; }
        };
        [[nodiscard]] Sized at(f32 pixels);
        void need(std::string_view text);  // T25.10: the next at() has its letters, whatever script they are of
        [[nodiscard]] usize sizes() const noexcept { return m_fonts.size(); }

    private:
        std::function<void(ui::Font&)> m_upload;
        std::wstring m_face;
        struct Made { std::unique_ptr<ui::Font> font; usize letters{ 0 }; };  // how many of m_letters it has
        std::map<i32, Made> m_fonts;
        std::vector<u32> m_letters;                 // besides those every font has
        std::unordered_set<u32> m_known;
    };

    // What a list shows: rows of named values. A template inside of the list reads them as "row.name".
    struct Row
    {
        std::vector<std::pair<std::string, game::FactValue>> values;
        [[nodiscard]] const game::FactValue* find(std::string_view name) const noexcept;
    };
    struct RowList { std::vector<Row> rows; u64 revision{ 1 }; };

    struct Camera
    {
        DVec3 position{};
        Vec3 forward{ 0, 0, 1 }, up{ 0, 1, 0 };
        f32 fovY{ 1.0f };  // radians
        ui::Rect part{ 0, 0, 1, 1 };  // T25.7: of the screen, that this one fills
    };

    // The world around an interface: what bindings read and where actions go.
    struct Host
    {
        game::Facts* facts{ nullptr };
        game::Facts* settings{ nullptr };  // of the program: "setting.vsync"; whoever owns them hears of changes with Facts::changed
        world::Scene* scene{ nullptr };
        content::AssetDatabase* assets{ nullptr };
        entity::EntityRuntime* entities{ nullptr };
        const platform::InputState* input{ nullptr };  // for the names of keys
        f32 fps{ 60.0f };
        f64 time{ 0.0 };
        std::string title;
        Camera camera;
        std::vector<Camera> more;     // T25.7: of the other players. A mark is shown in the picture its target is seen in best
        std::map<std::string, RowList, std::less<>> lists;
        std::map<std::string, std::vector<std::string>, std::less<>> choices;  // T25.10: "optionsFrom" of a choice
        f32 textScale{ 1.0f }, subtitleScale{ 1.0f };  // T25.10: the player's; the second one also counts in files with "subtitle": true
        std::map<std::string, game::FactValue, std::less<>> pretend;  // of the editor: "Player.health" when there is no such entity
        void setList(std::string_view name, std::vector<Row> rows);
        // Actions the interface does not do itself (see Docs/Gameplay/Phase24.md). Text in {} is replaced already.
        std::function<void(const std::string& action, u32 widgetId)> action;
    };

    inline constexpr u32 kNoRow = kInvalidIndex;

    // Where a widget is on the screen, after its transform.
    struct Placed
    {
        u32 widgetId{ 0 };
        u32 row{ kNoRow };     // of a list's template
        u32 owner{ 0 };        // the widget of the opened file it belongs to: a nested interface stands for all of its own
        Kind kind{ Kind::Panel };
        ui::Rect rect{};
        ui::Rect clip{};
        bool drawn{ true };    // it and everything around it is visible
        ui::Rect layout{};     // before its transform
    };

    struct BindingInfo
    {
        u32 widgetId{ 0 };
        std::string widgetName;
        std::string target;
        std::string source;
        bool ok{ true };
        std::string error;
        bool broken{ false };  // it cannot be read at all; else what it names may come later
    };

    class Runtime
    {
    public:
        Runtime();
        ~Runtime();
        Runtime(Runtime&&) noexcept;
        Runtime& operator=(Runtime&&) noexcept;

        // Reads through `read` (the asset database by default), so nested files and style sheets work.
        void setSource(std::function<std::optional<std::string>(const std::string&)> read);
        void setHost(Host* host);
        [[nodiscard]] Host* host() const noexcept;

        // False: it is no interface at all. Smaller faults are in errors(); what can be shown is shown.
        bool load(content::AssetDatabase& assets, const std::string& path, std::string& error);
        bool loadText(std::string_view text, const std::string& path, std::string& error);

        void resize(f32 width, f32 height, f32 dpiScale);
        void setOrigin(f32 x, f32 y);  // where the screen begins, when it is drawn into a part of a window
        [[nodiscard]] f32 layoutScale() const noexcept;
        // `input` null: it is seen but another screen has the keys and the mouse.
        void update(const platform::InputState* input, f32 dt, Fonts& fonts);
        void draw(ui::Context& ui);
        void live(std::vector<render::ThingWish>& things, std::vector<u64>& seen) const;  // see Screens::live

        void open();
        void close();  // after its "close" animation it is over
        [[nodiscard]] bool isOpen() const noexcept;
        [[nodiscard]] bool isOver() const noexcept;
        bool play(std::string_view track);  // false: there is no such animation

        [[nodiscard]] Document& document() noexcept;
        [[nodiscard]] const Document& document() const noexcept;
        [[nodiscard]] const std::vector<Placed>& placed() const;
        [[nodiscard]] const Placed* placedOf(u32 widgetId, u32 row = kNoRow) const;
        [[nodiscard]] ui::Rect insideOf(u32 widgetId, u32 row = kNoRow) const;  // where its children are; 0: the screen without its safe area
        [[nodiscard]] const Style* styleOf(u32 widgetId) const;                // with everything its style and its own fields say
        [[nodiscard]] std::vector<std::string> styleNames() const;
        [[nodiscard]] const std::vector<BindingInfo>& bindings() const noexcept;
        [[nodiscard]] const std::vector<std::string>& errors() const noexcept;
        [[nodiscard]] u32 focused() const noexcept;
        [[nodiscard]] u32 focusedRow() const noexcept;
        void focus(u32 widgetId, u32 row = kNoRow);
        // What a widget shows now (after bindings): for the editor's live values and for tests.
        [[nodiscard]] std::string valueText(u32 widgetId, u32 row = kNoRow) const;
        [[nodiscard]] f32 valueNumber(u32 widgetId, u32 row = kNoRow) const;
        [[nodiscard]] bool valueFlag(u32 widgetId, u32 row = kNoRow) const;
        [[nodiscard]] i32 valueIndex(u32 widgetId, u32 row = kNoRow) const;
        [[nodiscard]] MapView mapView(u32 widgetId) const;                   // T26.15
        [[nodiscard]] Vec2 onMap(u32 widgetId, f64 x, f64 z) const;           // where on the screen a place of the world is

        // "param.name" of its bindings.
        [[nodiscard]] game::Facts& parameters() noexcept;
        void setParameter(std::string_view name, game::FactValue value);
        void setParameter(std::string_view name, f32 value) { setParameter(name, game::FactValue(static_cast<f64>(value))); }

        struct Stats
        {
            u32 widgets{ 0 }, bindings{ 0 }, errors{ 0 };
            u32 layouts{ 0 }, evaluated{ 0 };  // since it was loaded: what was worked out again
            f64 updateMs{ 0 }, drawMs{ 0 };
        };
        [[nodiscard]] const Stats& stats() const noexcept;

    private:
        struct Impl;
        std::unique_ptr<Impl> m_impl;
    };

    // The screens of a game, one above the other: HUD, menu, a question over the menu. The files say whether they pause the
    // game, take the input or show the mouse; the highest one that takes the input is the only one that gets it.
    class Screens
    {
    public:
        Host host;
        std::function<std::optional<std::string>(const std::string&)> read;  // instead of the asset database

        // Opens a file, or the same one again if it is closing. Null: it cannot be read; the reason was logged.
        // Allowed at any time, also in an action of one of them.
        Runtime* open(const std::string& path);
        Runtime* openText(const std::string& path, std::string_view text);  // the same from a text, under this path
        bool close(std::string_view path);  // "" = the highest one that takes input
        void clear();
        [[nodiscard]] Runtime* find(std::string_view path) noexcept;  // null: it is not open. "Hud" finds "Content/Interface/Hud.achui"
        [[nodiscard]] usize size() const noexcept { return m_entries.size(); }
        struct Totals { u32 widgets{ 0 }, bindings{ 0 }; };
        [[nodiscard]] Totals totals() const noexcept;
        [[nodiscard]] bool pausesGame() const noexcept;
        [[nodiscard]] bool takesInput() const noexcept;
        [[nodiscard]] bool showsMouse() const noexcept;
        void resize(f32 width, f32 height, f32 dpiScale) { m_width = width; m_height = height; m_dpi = dpiScale; }
        void setOrigin(f32 x, f32 y) { m_x = x; m_y = y; }
        void update(const platform::InputState* input, f32 dt, Fonts& fonts);
        void draw(ui::Context& ui);
        // T26.9: what they show that has to be drawn first, and the live textures in their pictures.
        void live(std::vector<render::ThingWish>& things, std::vector<u64>& seen) const;

    private:
        struct Entry { std::unique_ptr<Runtime> runtime; std::string path; bool told{ false }; };
        [[nodiscard]] Runtime* top() const noexcept;
        std::vector<Entry> m_entries;
        f32 m_width{ 1280 }, m_height{ 720 }, m_dpi{ 1 }, m_x{ 0 }, m_y{ 0 };
    };

    // "Hud" -> "Content/Interface/Hud.achui"; a path stays what it is.
    [[nodiscard]] std::string interfacePath(std::string_view name);

    // ---- editor model -----------------------------------------------------------------
    // Every change goes through an action that remembers the document before it, so undo covers all of them.
    // Everything between beginGesture() and endGesture() (the mouse is held) is one step, and none if nothing changed.
    class EditorModel
    {
    public:
        bool load(std::string_view text, const std::string& path, std::string& error);
        void reset(Document document);

        [[nodiscard]] const Document& document() const noexcept { return m_doc; }
        [[nodiscard]] Document& document() noexcept { return m_doc; }
        [[nodiscard]] Widget* parent(u32 widgetId) noexcept;
        [[nodiscard]] Widget* holder(u32 widgetId) noexcept;  // itself if it can have children, or the nearest around it that can
        [[nodiscard]] u32 selected() const noexcept { return m_selected; }
        void select(u32 widgetId) noexcept { m_selected = widgetId; }

        void beginGesture() noexcept { m_gesture = true; m_gestureKept = false; }
        void endGesture() noexcept { m_gesture = false; }
        [[nodiscard]] bool canUndo() const noexcept { return !m_undo.empty(); }
        [[nodiscard]] bool canRedo() const noexcept { return !m_redo.empty(); }
        [[nodiscard]] const std::string& undoLabel() const noexcept;
        [[nodiscard]] const std::string& redoLabel() const noexcept;
        bool undo();
        bool redo();

        u32 add(Kind kind, u32 parent);
        bool remove(u32 widgetId);
        bool rename(u32 widgetId, const std::string& name);
        bool move(u32 widgetId, u32 newParent, u32 before);  // before: a child of newParent; 0 = at the end
        bool setField(u32 widgetId, const std::string& key, JsonValue value);
        bool removeField(u32 widgetId, const std::string& key);
        bool setBinding(u32 widgetId, const std::string& target, const std::string& source);
        bool removeBinding(u32 widgetId, const std::string& target);
        bool setEvent(u32 widgetId, const std::string& trigger, const std::string& action);
        bool removeEvent(u32 widgetId, const std::string& trigger);
        // 0..8: a point of the parent, row by row from the top left; 9: all of it. `size`: how large it is now, which it keeps.
        bool setAnchorPreset(u32 widgetId, i32 preset, Vec2 size);
        // `rect` is from the inside of its parent, in reference pixels. `now`: its size, so that one that is as large as its content stays so when it only moves.
        bool setRect(u32 widgetId, const ui::Rect& rect, f32 parentW, f32 parentH, Vec2 now = { -1, -1 });
        bool duplicate(u32 widgetId, u32& out);
        bool copy(u32 widgetId);
        bool paste(u32 parent, u32& out);
        [[nodiscard]] bool hasClipboard() const noexcept { return m_clipboard.has_value(); }
        bool setDocumentField(const std::string& key, JsonValue value);
        [[nodiscard]] std::string save() const;

    private:
        void snapshot(const char* label);
        void restore(const std::string& json, u32 selected);

        Document m_doc;
        u32 m_selected{ 0 };
        struct Step { std::string label, json; u32 selected{ 0 }; };
        std::vector<Step> m_undo, m_redo;
        bool m_gesture{ false }, m_gestureKept{ false };
        std::optional<std::string> m_clipboard;
    };

    // ---- files ------------------------------------------------------------------------
    // Registers every .achui/.achstyle under Content/Interface as a text asset (Script kind).
    u32 scanInterfaceFolder(content::AssetDatabase& assets);
    [[nodiscard]] bool isInterfacePath(std::string_view path) noexcept;
    [[nodiscard]] bool isStylePath(std::string_view path) noexcept;
    // The pictures all interfaces name, so that a package takes them along.
    [[nodiscard]] std::vector<u64> interfaceTextures(content::AssetDatabase& assets);

    // ---- self-test --------------------------------------------------------------------
    // Layout against a slow reference solver on random trees, bindings, focus, events,
    // editor undo, save/load, and damaged files. Empty = passed.
    [[nodiscard]] std::string checkInterface(std::string& report);
    [[nodiscard]] std::string checkInterfaceRules(std::string& report);
    [[nodiscard]] std::string checkInterfaceFlow(std::string& report);
}
