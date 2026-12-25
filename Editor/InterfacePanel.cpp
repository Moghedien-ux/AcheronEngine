// The "Interface" tab (T24.4): the widgets as a tree, the interface as it will look with handles to move and resize, and the
// properties of what is selected. "Try It" gives it the mouse and the keyboard. Docs/Gameplay/Phase24.md, section T24.4.
#include "EditorApp.h"
#include "GraphCanvas.h"
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Game/GameScreens.h>
#include <Acheron/UI/Interface.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <set>

namespace acheron::editor
{
    using achui::Kind;
    using ui::Rect;

    namespace
    {
        struct Screen { const char* name; f32 w, h; };
        constexpr Screen kScreens[] = { { "1280 x 720", 1280, 720 }, { "1920 x 1080", 1920, 1080 }, { "2560 x 1440", 2560, 1440 }, { "3840 x 2160", 3840, 2160 }, { "2560 x 1080 (21:9)", 2560, 1080 }, { "1440 x 1080 (4:3)", 1440, 1080 }, { "1280 x 800 (16:10)", 1280, 800 } };

        // The fields a kind has of its own. type: s text, n number, i whole number, b yes or no, c choice, t picture, f interface, e entity, o options
        struct Field { Kind kind; const char* label; const char* key; char type; f32 usual, lo, hi; const char* choices; const char* tip; };
        constexpr Field kFields[] = {
            { Kind::Text, "Text", "text", 's', 0, 0, 0, "", "What it says. A binding on \"text\" replaces it." },
            { Kind::Text, "Format", "format", 's', 0, 0, 0, "", "{} is the value of the binding: {} ms" },
            { Kind::Text, "Decimals", "decimals", 'i', -1, -1, 6, "", "-1: as many as the number needs" },
            { Kind::Text, "Align", "align", 'c', 0, 0, 0, "left,center,right", "" },
            { Kind::Text, "Wrap", "wrap", 'b', 0, 0, 0, "", "Several lines when it is too long for one" },
            { Kind::Text, "Shorten", "shorten", 'b', 0, 0, 0, "", "Ends with ... when it does not fit" },
            { Kind::Button, "Label", "label", 's', 0, 0, 0, "", "" },
            { Kind::Button, "Align", "align", 'c', 0, 0, 0, "center,left,right", "" },
            { Kind::Bar, "Value", "value", 'n', 100, -1e6f, 1e6f, "", "" },
            { Kind::Bar, "Max", "max", 'n', 100, -1e6f, 1e6f, "", "" },
            { Kind::Bar, "Min", "min", 'n', 0, -1e6f, 1e6f, "", "" },
            { Kind::Bar, "Fill From", "fillFrom", 'c', 0, 0, 0, "left,right,top,bottom", "" },
            { Kind::Bar, "Show Text", "showText", 'b', 0, 0, 0, "", "The value as a number" },
            { Kind::Bar, "Late Part", "delayed", 'n', 0.35f, 0, 10, "", "Seconds until what was lost disappears" },
            { Kind::CheckBox, "Label", "label", 's', 0, 0, 0, "", "" },
            { Kind::CheckBox, "Checked", "checked", 'b', 0, 0, 0, "", "" },
            { Kind::Slider, "Label", "label", 's', 0, 0, 0, "", "" },
            { Kind::Slider, "Value", "value", 'n', 0, -1e6f, 1e6f, "", "" },
            { Kind::Slider, "Min", "min", 'n', 0, -1e6f, 1e6f, "", "" },
            { Kind::Slider, "Max", "max", 'n', 1, -1e6f, 1e6f, "", "" },
            { Kind::Slider, "Step", "step", 'n', 0, 0, 1e6f, "", "0: without steps" },
            { Kind::Slider, "Decimals", "decimals", 'i', -1, -1, 6, "", "" },
            { Kind::Slider, "After It", "suffix", 's', 0, 0, 0, "", "Such as %" },
            { Kind::Slider, "Show Text", "showText", 'b', 1, 0, 0, "", "The value as a number" },
            { Kind::Slider, "Label Width", "labelWidth", 'n', 0.45f, 0, 0.95f, "", "Part of the whole width" },
            { Kind::Choice, "Label", "label", 's', 0, 0, 0, "", "" },
            { Kind::Choice, "Options", "options", 'o', 0, 0, 0, "", "With commas between them" },
            { Kind::Choice, "Chosen", "index", 'i', 0, 0, 1000, "", "The first one is 0" },
            { Kind::Choice, "Label Width", "labelWidth", 'n', 0.45f, 0, 0.95f, "", "Part of the whole width" },
            { Kind::Image, "Picture", "texture", 't', 0, 0, 0, "", "Without one it is a plain colour" },
            { Kind::Thing, "Shows", "thing", 'm', 0, 0, 0, "", "A mesh or a class of the project; entity:Name or entity:player is a character of the running game, as it stands there now" },
            { Kind::Thing, "Material", "material", 's', 0, 0, 0, "", "For a mesh: Content/Materials/x.achmat" },
            { Kind::Thing, "Turned", "turn", 'n', 0, -360, 360, "", "Degrees" },
            { Kind::Thing, "From Above", "tilt", 'n', 10, -80, 80, "", "Degrees: how far from above it is seen" },
            { Kind::Thing, "Nearer", "zoom", 'n', 1, 0.2f, 8, "", "1: all of it can be seen, however it is turned" },
            { Kind::Thing, "Light", "light", 'n', 1, 0, 10, "", "" },
            { Kind::Thing, "Turns by Itself", "turnSpeed", 'n', 0, -720, 720, "", "Degrees a second. Every turn is a picture of its own; one that stands still costs nothing" },
            { Kind::Thing, "Player Turns It", "drag", 'b', 1, 0, 0, "", "With the mouse or the right stick" },
            { Kind::Map, "Follows", "follow", 'e', 0, 0, 0, "", "An entity such as player, that stays in the middle. Empty: the whole map stands still" },
            { Kind::Map, "Metres Across", "metres", 'n', 0, 0, 1e6f, "", "0: all of the map" },
            { Kind::Map, "Nearest", "nearest", 'n', 40, 1, 1e6f, "", "Metres across, as close as the player can go" },
            { Kind::Map, "Player Moves It", "drag", 'b', 0, 0, 0, "", "Mouse and wheel, right stick and triggers; a click is told as chosen or clicked" },
            { Kind::Map, "Turns with the View", "turns", 'b', 0, 0, 0, "", "Up is where the camera looks; else north" },
            { Kind::Map, "Shows Players", "players", 'b', 1, 0, 0, "", "" },
            { Kind::Map, "Shows Marks", "marks", 'b', 1, 0, 0, "", "Entities with a Map Mark" },
            { Kind::Map, "Kinds of Marks", "kinds", 's', 0, 0, 0, "", "Goal, Shop: only these. Empty: all" },
            { Kind::Map, "Names Them", "names", 'b', 0, 0, 0, "", "Else only the one under the mouse" },
            { Kind::Nested, "File", "file", 'f', 0, 0, 0, "", "Another interface, shown here" },
            { Kind::Marker, "Entity", "target", 'e', 0, 0, 0, "", "What it follows on the screen" },
            { Kind::Marker, "Height", "height", 'n', 0, -100, 100, "", "Metres above it" },
            { Kind::Marker, "Farthest", "farthest", 'n', 0, 0, 1e6f, "", "Metres; 0: from any distance" },
            { Kind::Marker, "Arrow at the Edge", "arrow", 'b', 1, 0, 0, "", "When it is outside of the picture" },
            { Kind::Marker, "Hide Outside", "hideOutside", 'b', 0, 0, 0, "", "Instead of staying at the edge" },
            { Kind::Marker, "Hide behind Walls", "hideBehindWalls", 'b', 0, 0, 0, "", "" },
            { Kind::List, "List", "list", 's', 0, 0, 0, "", "The name scripts use: setUiList(\"items\", ...). In the menu: controls, saves, slots" },
            { Kind::List, "Columns", "columns", 'i', 1, 1, 64, "", "" },
            { Kind::Grid, "Columns", "columns", 'i', 2, 1, 64, "", "" },
            { Kind::Row, "Align", "align", 'c', 0, 0, 0, "left,center,right", "" },
            { Kind::Column, "Align", "align", 'c', 0, 0, 0, "top,center,bottom", "" },
            { Kind::Panel, "Cut Off Children", "clip", 'b', 0, 0, 0, "", "What reaches out of it is not seen" } };

        // What a widget shows can come from somewhere else.
        [[nodiscard]] std::vector<std::string> targetsOf(Kind k)
        {
            std::vector<std::string> t{ "visible", "enabled", "opacity", "x", "y", "color" };
            const auto add = [&](std::initializer_list<const char*> more) { t.insert(t.begin(), more.begin(), more.end()); };
            switch (k)
            {
                case Kind::Text: add({ "text" }); break;
                case Kind::Button: add({ "text", "selected" }); break;
                case Kind::Bar: add({ "value", "max", "min" }); break;
                case Kind::Slider: add({ "value", "text", "min", "max" }); break;
                case Kind::CheckBox: add({ "checked", "text" }); break;
                case Kind::Choice: add({ "index", "text" }); break;
                case Kind::Image: add({ "texture" }); break;
                case Kind::Thing: add({ "thing", "turn", "zoom" }); break;
                case Kind::Map: add({ "zoom" }); break;
                default: break;
            }
            return t;
        }

        [[nodiscard]] bool flows(Kind k) { return k == Kind::Row || k == Kind::Column || k == Kind::Grid || k == Kind::Scroll || k == Kind::List; }
        [[nodiscard]] JsonValue pairOf(f32 a, f32 b) { return JsonValue(JsonValue::Array{ JsonValue(a), JsonValue(b) }); }
        [[nodiscard]] JsonValue quadOf(const std::array<f32, 4>& v) { return JsonValue(JsonValue::Array{ JsonValue(v[0]), JsonValue(v[1]), JsonValue(v[2]), JsonValue(v[3]) }); }

        // "fact.coins" and "Player.health" in "= fact.coins * 2 + Player.health"
        void namesIn(std::string_view source, std::set<std::string>& out)
        {
            const bool expression = source.starts_with("=");
            for (usize i = expression ? 1 : 0; i < source.size();)
            {
                const auto part = [&](char c) { return std::isalnum(static_cast<u8>(c)) || c == '_' || c == '.' || (!expression && c == ' '); };
                if (source[i] == '"') { i = source.find('"', i + 1); if (i == std::string_view::npos) return; ++i; continue; }
                if (!part(source[i])) { ++i; continue; }
                const usize from = i;
                while (i < source.size() && part(source[i])) ++i;
                const std::string_view word = source.substr(from, i - from);
                if (word.find('.') != std::string_view::npos && !std::isdigit(static_cast<u8>(word[0])) && !word.starts_with("row.") && !word.starts_with("key.") && word != "marker.distance") out.insert(std::string(word));
            }
        }

        [[nodiscard]] game::FactValue readValue(const std::string& text)
        {
            if (text == "true" || text == "false") return text == "true";
            char* end = nullptr;
            const f64 n = std::strtod(text.c_str(), &end);
            if (!text.empty() && end == text.c_str() + text.size() && std::isfinite(n)) return n;
            return text;
        }
    }

    struct EditorApp::InterfaceEdit
    {
        struct File
        {
            u64 id{ 0 };
            std::string path, problem;  // problem: it cannot be read; then it is only looked at, never written
            bool style{ false };
            achui::EditorModel model;
            achui::StyleSheet sheet;
            std::string styleName;
            std::vector<std::string> undo, redo;  // of a style sheet
            bool kept{ false };                   // the change of this mouse press is a step already
            std::string saved;
            bool dirty{ false }, stale{ true }, askClose{ false };
            achui::Runtime preview;
            std::map<std::string, game::FactValue> values;  // tried out: its parameters

            [[nodiscard]] std::string text() const { return style ? sheet.write() : model.save(); }
        };
        explicit InterfaceEdit(std::function<void(ui::Font&)> upload) : fonts(std::move(upload)) {}

        std::map<std::string, std::unique_ptr<File>> files;
        std::string open;
        achui::Host host;
        achui::Fonts fonts;
        game::Facts facts, settings;
        std::string status;
        i32 screen{ 1 };
        bool tryOut{ false }, large{ true }, hasKeys{ false }, behind{ false }, wasTrying{ false };
        std::vector<std::string> sources, textures, things, interfaces, sheets, entities, actions;  // to choose from
        // the picture
        bool fit{ true }, panning{ false };
        f32 zoom{ 1.0f };
        Vec2 pan{};
        enum class Drag : u8 { None, Press, Move, Resize, Order } drag{ Drag::None };
        i32 handle{ -1 };
        u32 under{ 0 }, before{ 0 };  // what a click without a move selects; where a dragged one goes in its row
        Rect start{}, inside{};
        Vec2 mouse{}, last{};
        // the tree
        u32 treeDrag{ 0 }, treeInto{ 0 }, treeBefore{ 0 };
        Vec2 treeMouse{};
        bool treeMoves{ false }, treeOk{ false };

        [[nodiscard]] File* now() { const auto it = files.find(open); return it == files.end() ? nullptr : it->second.get(); }
        void touched(File& f)
        {
            f.dirty = f.text() != f.saved;
            f.askClose = false;
            for (auto& [path, other] : files) other->stale = true;  // others can show it
        }
        void keep(File& f)  // before every change of a style sheet
        {
            if (std::exchange(f.kept, true)) return;
            f.undo.push_back(f.sheet.write());
            f.redo.clear();
        }
        void step(File& f, bool redo)
        {
            if (!f.style) { if (redo ? f.model.redo() : f.model.undo()) touched(f); return; }
            auto& from = redo ? f.redo : f.undo;
            auto& to = redo ? f.undo : f.redo;
            if (from.empty()) return;
            to.push_back(f.sheet.write());
            f.sheet = achui::StyleSheet::parse(from.back(), f.path);
            from.pop_back();
            touched(f);
        }
    };

    bool EditorApp::interfaceHasKeys() const { return m_bottomTab == kInterfaceTab && m_interfaceEdit && m_interfaceEdit->hasKeys; }
    bool EditorApp::interfaceIsLarge() const { return m_bottomTab == kInterfaceTab && m_interfaceEdit && m_interfaceEdit->large && !m_interfaceEdit->open.empty(); }

    // T26.9: what the preview shows is drawn like in the game.
    void EditorApp::interfaceWishes(std::vector<render::ThingWish>& things, std::vector<u64>& seen)
    {
        if (m_bottomTab != kInterfaceTab || !m_interfaceEdit) return;
        if (const InterfaceEdit::File* f = m_interfaceEdit->now()) f->preview.live(things, seen);
    }

    // ---- files -----------------------------------------------------------------------------------------------------------
    void EditorApp::openInterface(u64 assetId)
    {
        if (!m_interfaceEdit) m_interfaceEdit = std::make_shared<InterfaceEdit>([this](ui::Font& f) { m_uiRenderer->uploadFont(f); });
        InterfaceEdit& e = *m_interfaceEdit;
        const content::ScriptAsset* asset = m_assets->script(assetId);
        if (!asset) return;
        m_bottomTab = kInterfaceTab;
        e.open = asset->path;
        e.fit = true;
        e.hasKeys = false;
        std::unique_ptr<InterfaceEdit::File>& slot = e.files[asset->path];
        if (!slot)  // one that is open already keeps its changes
        {
            slot = std::make_unique<InterfaceEdit::File>();
            InterfaceEdit::File& f = *slot;
            f.id = assetId;
            f.path = asset->path;
            f.style = achui::isStylePath(f.path);
            if (f.style)
            {
                f.sheet = achui::StyleSheet::parse(asset->source, f.path);
                if (!f.sheet.raw.isObject()) f.problem = f.sheet.errors.empty() ? "This is no style sheet." : f.sheet.errors.front();
                if (!f.sheet.styles.empty()) f.styleName = f.sheet.styles.begin()->first;
            }
            else
            {
                std::string why;
                (void)f.model.load(asset->source, f.path, why);
                if (!f.model.document().raw["root"].isObject()) f.problem = why.empty() ? "This is no interface." : why;
            }
            f.saved = f.text();
        }
        // What there is to choose from.
        e.facts = game::Facts{};
        e.facts.declare(m_game->project.facts);
        m_game->ui().showSettings(e.settings);
        e.settings.set("canLoad", true);  // so that these pages can be seen too
        e.settings.set("playerSaves", true);
        e.sources = { "title", "fps", "time", "marker.distance", "row.index" };
        for (const auto& [name, f] : e.facts.all()) e.sources.push_back("fact." + name);
        for (const auto& [name, f] : e.settings.all()) e.sources.push_back("setting." + name);
        for (const auto& a : m_game->project.input.actions()) e.sources.push_back("key." + a.name);
        e.entities.clear();
        m_scene.registry().each<world::NameComponent>([&](EntityId id, const world::NameComponent& n) {
            e.entities.push_back(n.name);
            if (world::AttributesComponent* a = world::attributesOf(m_scene, id))
            {
                if (a->run.attributes.empty()) (void)world::readAttributes(*a);
                for (const auto& x : a->run.attributes) { e.sources.push_back(n.name + "." + x.name); e.sources.push_back(n.name + "." + x.name + ".max"); }
            }
        });
        std::sort(e.entities.begin(), e.entities.end());
        e.textures.clear();
        e.things.clear();  // T26.9
        for (const u64 id : m_assets->entityClasses()) e.things.push_back(m_assets->pathOf(id));
        for (const u64 id : m_assets->meshes()) if (const std::string p = m_assets->pathOf(id); !p.starts_with("generated://")) e.things.push_back(p);
        for (const std::string& n : e.entities) e.things.push_back("entity:" + n);
        e.interfaces.clear();
        e.sheets.clear();
        for (const u64 id : m_assets->textures()) e.textures.push_back(m_assets->pathOf(id));
        for (const u64 id : m_assets->scripts())
        {
            const std::string path = m_assets->pathOf(id);
            if (achui::isInterfacePath(path)) e.interfaces.push_back(path);
            else if (achui::isStylePath(path)) e.sheets.push_back(path);
        }
        e.actions = { "close", "back", "quit", "restart", "play:open", "set:fact.name=1", "toggle:fact.name", "message:Player.name(1)", "level:Content/Scenes/Name.achscene", "load:slot1", "save:slot1", "standardKeys" };
        for (const std::string& p : e.interfaces) e.actions.push_back("open:" + std::filesystem::path(p).stem().string());
    }

    void EditorApp::createInterfaceAsset(bool styleSheet)
    {
        const std::string extension(styleSheet ? achui::kStyleExtension : achui::kExtension);
        const std::filesystem::path folder = std::filesystem::path(m_assets->contentRoot()) / "Content/Interface";
        std::error_code ec;
        std::string name;
        for (u32 i = 1; name.empty() || std::filesystem::exists(folder / (name + extension), ec); ++i) name = std::format("{}{}", styleSheet ? "Style" : "Interface", i);
        const std::string path = "Content/Interface/" + name + extension;
        if (!graphWriteFileAtomic((folder / (name + extension)).string(), styleSheet ? achui::newStyleText() : achui::newDocumentText(name))) { notify(std::format("Cannot write {}", path)); return; }
        if (const u64 id = m_assets->resolve(path, reflect::AssetKind::Script)) openInterface(id);
        else notify(std::format("Cannot read {}", path));
    }

    void EditorApp::saveInterfaces()
    {
        if (!m_interfaceEdit) return;
        for (auto& [path, f] : m_interfaceEdit->files)
        {
            if (!f->dirty || !f->problem.empty()) continue;
            content::ScriptAsset* asset = m_assets->script(f->id);
            const std::string text = f->text();
            const std::string disk = asset && !asset->filePath.empty() ? asset->filePath : (std::filesystem::path(m_assets->contentRoot()) / path).string();
            if (!graphWriteFileAtomic(disk, text)) { notify(std::format("Cannot write {}", path)); ACH_LOG_WARN("Interface", "Cannot write '{}'.", disk); continue; }
            if (asset) asset->source = text;
            f->saved = text;
            f->dirty = false;
            notify(std::format("Saved {}", path));
        }
    }

    // ---- small parts -----------------------------------------------------------------------------------------------------
    bool EditorApp::pickText(std::string_view id, const std::vector<std::string>& choices, std::string& out)
    {
        const f32 s = m_ui.style().scale;
        bool chosen = false;
        m_ui.pushId(id);
        const bool opened = m_ui.button("...##pick", { 26.0f * s, 0 });
        if (opened) { m_ui.openPopup("##list"); m_pickSearch.clear(); }
        if (m_ui.beginPopup("##list", 340.0f * s))
        {
            if (opened) m_ui.focusText("##find", "");
            (void)m_ui.searchText("##find", m_pickSearch, true);
            u32 shown = 0;
            for (const std::string& c : choices)
            {
                if (!graphContainsNoCase(c, m_pickSearch)) continue;
                if (++shown > 16) { m_ui.textDim("..."); break; }
                if (m_ui.selectable(c, c == out)) { out = c; chosen = true; m_ui.closeCurrentPopup(); break; }
            }
            if (shown == 0) m_ui.textDim("Nothing with this name");
            m_ui.endPopup();
        }
        m_ui.popId();
        return chosen;
    }

    bool EditorApp::editUiColor(const char* label, u32& color)
    {
        const f32 s = m_ui.style().scale;
        bool changed = false;
        m_ui.pushId(label);
        if (*label != '#') m_ui.propertyLabel(label);
        const Rect box = m_ui.allocate(34.0f * s, m_ui.frameHeight());
        // Half on light, half on dark: that shows how transparent it is.
        m_ui.draw().rectFilled(box, ui::rgba(40, 40, 44));
        m_ui.draw().rectFilled({ box.x + box.w * 0.5f, box.y, box.w * 0.5f, box.h }, ui::rgba(190, 190, 190));
        m_ui.draw().rectFilled(box, color);
        m_ui.draw().rect(box, m_ui.style().border);
        if (m_ui.isHovering(box) && m_ui.input().mousePressed[0]) m_ui.openPopup("##mix");
        m_ui.sameLine(4);
        std::string hex = achui::colorJson(color).asString();
        if (m_ui.inputText("##hex", hex, true)) { const u32 c = achui::parseColor(JsonValue(hex), color); changed = c != color; color = c; }
        if (m_ui.beginPopup("##mix", 280.0f * s))
        {
            static constexpr const char* kParts[] = { "Red", "Green", "Blue", "Opaque" };
            for (u32 i = 0; i < 4; ++i)
            {
                f32 v = static_cast<f32>((color >> (i * 8)) & 0xFFu);
                if (!m_ui.sliderFloat(kParts[i], v, 0, 255, 0)) continue;
                color = (color & ~(0xFFu << (i * 8))) | (static_cast<u32>(std::clamp(std::lround(v), 0l, 255l)) << (i * 8));
                changed = true;
            }
            m_ui.endPopup();
        }
        m_ui.popId();
        return changed;
    }

    // ---- the panel -------------------------------------------------------------------------------------------------------
    void EditorApp::drawInterfacePanel(const Rect&)
    {
        InterfaceEdit::File* now = m_interfaceEdit ? m_interfaceEdit->now() : nullptr;
        if (!now)
        {
            m_ui.textDim("The HUD and the menus of a game are files of Content/Interface. Double-click one in the Content Browser, or make a new one.");
            if (m_ui.button("New Interface")) createInterfaceAsset(false);
            m_ui.sameLine();
            if (m_ui.button("New Style Sheet")) createInterfaceAsset(true);
            for (const u64 id : m_assets->scripts())
                if (const std::string path = m_assets->pathOf(id); achui::isInterfacePath(path) && m_ui.selectable(path, false)) { openInterface(id); return; }
            return;
        }
        InterfaceEdit& e = *m_interfaceEdit;
        InterfaceEdit::File& f = *now;
        const platform::InputState& in = m_window->input();
        const f32 s = m_ui.style().scale;
        if (in.mousePressed[0] || in.mousePressed[1]) e.hasKeys = false;  // until the click turns out to be into the tree or the picture

        // Everything while the mouse is held is one step to undo.
        if (in.mousePressed[0]) f.model.beginGesture();
        if (!in.mouseDown[0]) { f.model.endGesture(); f.kept = false; }

        // ---- what is open, and the tools ----
        {
            std::vector<std::string> names, paths;
            i32 active = 0;
            for (const auto& [path, file] : e.files)
            {
                if (path == e.open) active = static_cast<i32>(names.size());
                names.push_back(std::filesystem::path(path).filename().string() + (file->dirty ? " *" : ""));
                paths.push_back(path);
            }
            const i32 was = active;
            m_ui.tabBar("##interfaceFiles", names, active);
            if (active != was) { openInterface(e.files[paths[static_cast<usize>(active)]]->id); return; }
        }
        if (m_ui.button("Save##interface")) saveInterfaces();
        m_ui.tooltip("Ctrl+S. All open interfaces and style sheets with changes; also done when the scene is saved.");
        m_ui.sameLine(4);
        const bool canUndo = f.style ? !f.undo.empty() : f.model.canUndo(), canRedo = f.style ? !f.redo.empty() : f.model.canRedo();
        if (m_ui.button("Undo##interface") && canUndo) e.step(f, false);
        m_ui.tooltip(canUndo ? "Ctrl+Z  " + (f.style ? std::string("Change style") : f.model.undoLabel()) : "Nothing to undo");
        m_ui.sameLine(4);
        if (m_ui.button("Redo##interface") && canRedo) e.step(f, true);
        m_ui.tooltip(canRedo ? "Ctrl+Y  " + (f.style ? std::string("Change style") : f.model.redoLabel()) : "Nothing to redo");
        m_ui.sameLine(12);
        if (m_ui.button(e.tryOut ? "Edit##try" : "Try It##try")) { e.tryOut = !e.tryOut; e.hasKeys = e.tryOut; f.stale = true; }
        m_ui.tooltip("The mouse, the keys and the gamepad use the interface, as in the game. Its actions are shown here and not done.");
        m_ui.sameLine(12);
        if (m_ui.button("Fit##interface")) e.fit = true;
        m_ui.tooltip("The whole screen. Wheel: zoom. Right or middle button: move.");
        m_ui.sameLine(4);
        if (m_ui.button("1:1##interface")) { e.fit = false; e.zoom = 1; e.pan = {}; }
        m_ui.sameLine(12);
        if (m_ui.button(e.behind ? "Plain Background" : "Scene Behind It")) e.behind = !e.behind;
        m_ui.sameLine(4);
        if (m_ui.button(e.large ? "Small##interface" : "Large##interface")) e.large = !e.large;
        m_ui.sameLine(12);
        const bool closing = m_ui.button(f.askClose ? "Close without Saving" : "Close##interface");
        if (closing && f.dirty && !f.askClose) { f.askClose = true; notify("It has changes that are not saved"); }
        else if (closing)
        {
            e.files.erase(e.open);
            e.open = e.files.empty() ? std::string() : e.files.begin()->first;
            e.hasKeys = false;
            return;
        }
        m_ui.sameLine(12);
        {
            static const std::vector<std::string> screens = [] { std::vector<std::string> n; for (const Screen& x : kScreens) n.push_back(x.name); return n; }();
            m_ui.combo("##interfaceScreen", e.screen, screens);
        }

        const Rect body = m_ui.contentRegion();
        const f32 gap = 4.0f * s, treeW = (std::min)(230.0f * s, body.w * 0.22f), propW = (std::min)(330.0f * s, body.w * 0.32f);
        const Rect tree{ body.x, body.y, treeW, body.h }, prop{ body.right() - propW, body.y, propW, body.h };
        const Rect canvas{ tree.right() + gap, body.y, (std::max)(60.0f, prop.x - tree.right() - gap * 2), body.h };
        if (!f.problem.empty())
        {
            m_ui.textWrapped(f.problem, ui::rgba(255, 130, 110));
            m_ui.textWrapped("It is not changed here, so that nothing of it gets lost. Repair the text of the file, then open it again.", m_ui.style().textDim);
            return;
        }
        if (f.style) drawInterfaceStyles(e, tree, prop);
        else drawInterfaceTree(e, tree);
        drawInterfaceCanvas(e, canvas);
        if (!f.style) drawInterfaceProperties(e, prop);

        // ---- keys ----
        if (!e.hasKeys || m_ui.wantsKeyboard() || m_flying) return;
        if (in.ctrl && in.pressed('S')) saveInterfaces();
        if (e.tryOut) return;
        if (in.ctrl && in.pressed('Z')) { e.step(f, in.shift); return; }
        if (in.ctrl && in.pressed('Y')) { e.step(f, true); return; }
        if (f.style) return;
        const u32 id = f.model.selected();
        u32 made = 0;
        bool changed = false;
        if (in.pressed(VK_DELETE)) changed = f.model.remove(id);
        else if (in.ctrl && in.pressed('D')) changed = f.model.duplicate(id, made);
        else if (in.ctrl && in.pressed('C')) (void)f.model.copy(id);
        else if (in.ctrl && in.pressed('X')) changed = f.model.copy(id) && f.model.remove(id);
        else if (in.ctrl && in.pressed('V')) { if (const achui::Widget* h = f.model.holder(id)) changed = f.model.paste(h->id, made); }
        else if (in.pressed(VK_ESCAPE)) { if (const achui::Widget* p = f.model.parent(id)) f.model.select(p->id); }
        else
        {
            const i32 dx = (in.pressed(VK_RIGHT) ? 1 : 0) - (in.pressed(VK_LEFT) ? 1 : 0), dy = (in.pressed(VK_DOWN) ? 1 : 0) - (in.pressed(VK_UP) ? 1 : 0);
            const achui::Widget* p = dx || dy ? f.model.parent(id) : nullptr;
            const achui::Placed* at = p ? f.preview.placedOf(id) : nullptr;
            if (p && flows(p->kind))  // one place on in its row
            {
                const auto& c = p->children;
                const usize i = static_cast<usize>(std::find_if(c.begin(), c.end(), [&](const achui::Widget& w) { return w.id == id; }) - c.begin());
                if (dx + dy < 0 && i > 0) changed = f.model.move(id, p->id, c[i - 1].id);
                else if (dx + dy > 0 && i + 1 < c.size()) changed = f.model.move(id, p->id, i + 2 < c.size() ? c[i + 2].id : 0);
            }
            else if (at && f.preview.layoutScale() > 0)
            {
                const f32 k = 1.0f / f.preview.layoutScale(), by = in.shift ? 10.0f : 1.0f;
                const Rect inside = f.preview.insideOf(p->id);
                changed = f.model.setRect(id, { (at->layout.x - inside.x) * k + static_cast<f32>(dx) * by, (at->layout.y - inside.y) * k + static_cast<f32>(dy) * by, at->layout.w * k, at->layout.h * k },
                                          inside.w * k, inside.h * k, { at->layout.w * k, at->layout.h * k });
            }
        }
        if (changed) e.touched(f);
    }

    // ---- the tree --------------------------------------------------------------------------------------------------------
    void EditorApp::drawInterfaceTree(InterfaceEdit& e, const Rect& r)
    {
        InterfaceEdit::File& f = *e.now();
        const platform::InputState& in = m_window->input();
        const ui::Style& st = m_ui.style();
        m_ui.beginPanel("##interfaceTree", r, true, st.panelBg);
        if (m_ui.button("+ Add##widget", { m_ui.availableWidth(), 0 })) m_ui.openPopup("##addWidget");
        if (m_ui.beginPopup("##addWidget", 200.0f * st.scale))
        {
            for (u32 i = 0; i < static_cast<u32>(Kind::Count); ++i)
            {
                const Kind k = static_cast<Kind>(i);
                std::string name = achui::kindName(k);
                name[0] = static_cast<char>(std::toupper(static_cast<u8>(name[0])));
                if (!m_ui.selectable(name + "##add", false)) continue;
                const achui::Widget* h = f.model.holder(f.model.selected());
                if (const u32 id = f.model.add(k, h ? h->id : f.model.document().root.id)) { f.model.select(id); e.touched(f); }
                m_ui.closeCurrentPopup();
            }
            m_ui.endPopup();
        }

        if (!in.mouseDown[0] && !in.mouseReleased[0]) { e.treeDrag = 0; e.treeMoves = false; }
        if (e.treeDrag && !e.treeMoves && (Vec2{ in.mouseX, in.mouseY } - e.treeMouse).length() > 5.0f * st.scale) e.treeMoves = true;
        e.treeOk = false;
        u32 chosen = 0;
        const std::function<void(const achui::Widget&, const achui::Widget*, u32)> show = [&](const achui::Widget& w, const achui::Widget* parent, u32 next) {
            bool clicked = false;
            const bool open = m_ui.treeNode(std::format("{}   {}", w.name.empty() ? "(no name)" : w.name, achui::kindName(w.kind)), w.id, f.model.selected() == w.id, w.children.empty(), clicked, true);
            const Rect row = m_ui.lastItem().rect;
            const bool over = m_ui.isHovering(row);
            if (clicked) chosen = w.id;
            if (over && in.mousePressed[0]) { e.treeDrag = w.id; e.treeMouse = { in.mouseX, in.mouseY }; }
            if (e.treeMoves && over)
            {
                const f32 part = (in.mouseY - row.y) / (std::max)(1.0f, row.h);
                const bool holds = achui::isContainer(w.kind);
                if (!parent || (holds && part > 0.25f && part < 0.75f)) { e.treeInto = w.id; e.treeBefore = 0; m_ui.draw().rect(row, st.accent, 2.0f); }
                else
                {
                    const bool first = part < 0.5f;
                    e.treeInto = parent->id;
                    e.treeBefore = first ? w.id : next;
                    m_ui.draw().rectFilled({ row.x, (first ? row.y : row.bottom()) - 1.0f, row.w, 2.0f * st.scale }, st.accent);
                }
                e.treeOk = true;
            }
            if (!open) return;
            for (usize i = 0; i < w.children.size(); ++i) show(w.children[i], &w, i + 1 < w.children.size() ? w.children[i + 1].id : 0);
            m_ui.treePop();
        };
        m_ui.pushId(e.open);
        show(f.model.document().root, nullptr, 0);
        m_ui.popId();
        if (r.contains(in.mouseX, in.mouseY) && in.mousePressed[0]) e.hasKeys = true;
        if (chosen) f.model.select(chosen);
        if (e.treeMoves && in.mouseReleased[0])
        {
            if (e.treeOk && e.treeBefore != e.treeDrag && f.model.move(e.treeDrag, e.treeInto, e.treeBefore)) { f.model.select(e.treeDrag); e.touched(f); }
            e.treeDrag = 0;
            e.treeMoves = false;
        }
        m_ui.endPanel();
    }

    // ---- the picture -----------------------------------------------------------------------------------------------------
    void EditorApp::refreshInterface(InterfaceEdit& e, const Rect& view)
    {
        InterfaceEdit::File& f = *e.now();
        achui::Host& h = e.host;
        const ViewportPane& pane = m_viewports[0];
        h.scene    = &m_scene;
        h.assets   = m_assets.get();
        h.facts    = &e.facts;
        h.settings = &e.settings;
        h.input    = &m_window->input();
        h.time     = m_ui.time();
        h.title    = m_game->project.name;
        h.camera   = { pane.camera.position, pane.camera.forward(), pane.camera.up(), pane.camera.fovDegrees * kDegToRad };
        if (m_dt > 0) h.fps += (1.0f / m_dt - h.fps) * (std::min)(1.0f, m_dt * 4.0f);
        h.action   = [&e](const std::string& action, u32) { e.status = "Action: " + action; };
        f.preview.resize(view.w, view.h, 1.0f);
        f.preview.setOrigin(view.x, view.y);
        if (f.preview.isOver()) f.stale = true;  // closed while it was tried out: there it is again
        if (!std::exchange(f.stale, false)) return;

        f.preview.setSource([this, &e](const std::string& path) -> std::optional<std::string> {
            if (const auto it = e.files.find(path); it != e.files.end() && it->second->problem.empty()) return it->second->text();  // with what is not saved yet
            const u64 id = m_assets->resolve(path, reflect::AssetKind::Script);
            const content::ScriptAsset* s = id ? m_assets->script(id) : nullptr;
            return s ? std::optional<std::string>(s->source) : std::nullopt;
        });
        f.preview.setHost(&h);
        std::string text = f.text(), why;
        if (f.style)  // one of each that shows something
        {
            JsonValue::Array all;
            const auto add = [&](Kind k, std::initializer_list<std::pair<const char*, JsonValue>> fields) {
                JsonValue::Object o{ { "type", JsonValue(achui::kindName(k)) }, { "style", JsonValue(f.styleName) }, { "size", pairOf(520, k == Kind::Bar ? 28.0f : 0.0f) } };
                for (const auto& [key, v] : fields) o[key] = v;
                all.push_back(JsonValue(std::move(o)));
            };
            add(Kind::Text, { { "text", JsonValue("The quick brown fox, 0123456789") } });
            add(Kind::Button, { { "label", JsonValue("Button") } });
            add(Kind::Button, { { "label", JsonValue("Selected") }, { "bindings", JsonValue(JsonValue::Object{ { "selected", JsonValue("= true") } }) } });
            add(Kind::Button, { { "label", JsonValue("Disabled") }, { "enabled", JsonValue(false) } });
            add(Kind::Bar, { { "value", JsonValue(65.0f) }, { "showText", JsonValue(true) } });
            add(Kind::CheckBox, { { "label", JsonValue("Check box") }, { "checked", JsonValue(true) } });
            add(Kind::Slider, { { "label", JsonValue("Slider") }, { "value", JsonValue(0.6f) } });
            add(Kind::Choice, { { "label", JsonValue("Choice") }, { "options", JsonValue(JsonValue::Array{ JsonValue("One"), JsonValue("Two") }) } });
            const auto place = [&](const char* type, JsonValue::Array children) {
                return JsonValue(JsonValue::Object{ { "type", JsonValue(type) }, { "anchors", quadOf({ 0.5f, 0.5f, 0.5f, 0.5f }) }, { "pivot", pairOf(0.5f, 0.5f) }, { "background", JsonValue("#00000000") }, { "borderWidth", JsonValue(0.0f) }, { "spacing", JsonValue(16.0f) }, { "children", JsonValue(std::move(children)) } });
            };
            text = json::write(JsonValue(JsonValue::Object{ { "format", JsonValue("AcheronInterface") }, { "version", JsonValue(1) }, { "reference", pairOf(960, 540) }, { "styleSheet", JsonValue(f.path) }, { "takesInput", JsonValue(true) }, { "root", place("column", std::move(all)) } }));
        }
        (void)f.preview.loadText(text, f.style ? "Content/Interface/Sample.achui" : f.path, why);
        for (const auto& [name, v] : f.values) f.preview.setParameter(name, v);

        // What an entity would say that is not in this scene.
        h.pretend.clear();
        f.preview.update(nullptr, 0.0f, e.fonts);
        std::set<std::string> names;
        for (const achui::BindingInfo& b : f.preview.bindings()) if (!b.ok && b.error.find("there is no entity") != std::string::npos) namesIn(b.source, names);
        for (const std::string& n : names)
            if (!n.starts_with("fact.") && !n.starts_with("setting.") && !n.starts_with("param."))
                if (const usize dot = n.find('.'); !m_scene.isValid(m_scene.findByName(n.substr(0, dot)))) h.pretend[n] = n.ends_with(".max") ? 100.0 : 75.0;
        if (!e.tryOut) f.preview.update(nullptr, 60.0f, e.fonts);  // past its opening
    }

    void EditorApp::drawInterfaceCanvas(InterfaceEdit& e, const Rect& r)
    {
        InterfaceEdit::File& f = *e.now();
        const platform::InputState& in = m_window->input();
        const ui::Style& st = m_ui.style();
        const f32 s = st.scale;
        const Screen& screen = kScreens[static_cast<usize>(std::clamp(e.screen, 0, static_cast<i32>(std::size(kScreens)) - 1))];
        const Vec2 mouse{ in.mouseX, in.mouseY };
        const bool hovered = m_ui.isHovering(r) && !m_ui.anyItemActive(), trying = e.tryOut || f.style;
        const auto rectOf = [&] { return Rect{ std::round(r.x + r.w * 0.5f + e.pan.x - screen.w * e.zoom * 0.5f), std::round(r.y + r.h * 0.5f + e.pan.y - screen.h * e.zoom * 0.5f), screen.w * e.zoom, screen.h * e.zoom }; };

        if (e.fit) { e.pan = {}; e.zoom = (std::max)(0.02f, (std::min)((r.w - 24 * s) / screen.w, (r.h - 24 * s) / screen.h)); }
        const bool scrolls = in.shift || e.tryOut;  // then the wheel is for the interface
        if (hovered && in.wheel != 0 && !scrolls)
        {
            const Rect was = rectOf();
            const f32 z = std::clamp(e.zoom * std::pow(1.15f, in.wheel), 0.05f, 8.0f), k = z / e.zoom;
            const Vec2 middle{ mouse.x + (was.x + was.w * 0.5f - mouse.x) * k, mouse.y + (was.y + was.h * 0.5f - mouse.y) * k };
            e.pan = { middle.x - r.x - r.w * 0.5f, middle.y - r.y - r.h * 0.5f };
            e.zoom = z;
            e.fit = false;
        }
        if (hovered && (in.mousePressed[1] || in.mousePressed[2])) e.panning = true;
        if (!in.mouseDown[1] && !in.mouseDown[2]) e.panning = false;
        if (const Vec2 by = mouse - e.last; e.panning && (by.x != 0 || by.y != 0)) { e.pan = e.pan + by; e.fit = false; }
        e.last = mouse;
        if (hovered && (in.mousePressed[0] || in.mousePressed[1])) e.hasKeys = true;

        const Rect view = rectOf();
        ui::DrawList& dl = m_ui.draw();
        dl.pushClip(r);
        dl.rectFilled(r, ui::rgba(17, 17, 20));
        dl.rectFilled(view, ui::rgba(46, 48, 56));
        if (e.behind && !m_options.noWorld && m_viewports[0].texture.isValid()) dl.image(view, m_device->get(m_viewports[0].texture).srv);
        refreshInterface(e, view);
        achui::Runtime& p = f.preview;
        platform::InputState wheel;
        const platform::InputState* given = trying && (e.hasKeys || hovered) && !m_ui.wantsKeyboard() ? &in : nullptr;
        if (!trying && hovered && in.shift && in.wheel != 0) { wheel.mouseX = in.mouseX; wheel.mouseY = in.mouseY; wheel.wheel = in.wheel; given = &wheel; }
        p.update(given, m_dt, e.fonts);
        dl.pushClip(view);
        p.draw(m_ui);
        dl.popClip();
        dl.rect({ view.x - 1, view.y - 1, view.w + 2, view.h + 2 }, st.border);

        achui::EditorModel& model = f.model;
        const f32 scale = (std::max)(1e-4f, p.layoutScale()), k = 1.0f / scale;
        std::string caption;
        if (!trying)
        {
            for (const achui::Placed& w : p.placed()) if (w.drawn && w.owner == w.widgetId) if (const achui::Widget* d = model.document().find(w.widgetId)) m_ui.mark(d->name, w.rect);
            const u32 root = model.document().root.id;
            const achui::Placed* at = p.placedOf(model.selected());
            const achui::Widget* parent = model.parent(model.selected());
            const auto handlesOf = [&](const Rect& w) {
                // Of a small one they stand around it, so that it can be seen and pulled.
                const f32 out = (std::min)(w.w, w.h) < 40.0f * s ? 6.0f * s : 0.0f;
                const Rect b{ w.x - out, w.y - out, w.w + out * 2, w.h + out * 2 };
                return std::array<Vec2, 8>{ { { b.x, b.y }, { b.x + b.w * 0.5f, b.y }, { b.right(), b.y }, { b.right(), b.y + b.h * 0.5f }, { b.right(), b.bottom() }, { b.x + b.w * 0.5f, b.bottom() }, { b.x, b.bottom() }, { b.x, b.y + b.h * 0.5f } } };
            };
            // In a row only its size is its own. No room for the middle ones: only the corners.
            const auto usable = [&](i32 i, const achui::Widget* in, const Rect& b) {
                if (!in || (flows(in->kind) && (i < 3 || i > 5))) return false;
                return (i != 1 && i != 5) || b.w > 30.0f * s ? (i != 3 && i != 7) || b.h > 30.0f * s || flows(in->kind) : false;
            };

            // The deepest one there; a nested interface is one widget.
            u32 hit = 0;
            if (hovered && view.contains(mouse.x, mouse.y))
                for (const achui::Placed& w : p.placed()) if (w.drawn && w.rect.contains(mouse.x, mouse.y) && w.clip.contains(mouse.x, mouse.y)) hit = w.owner;

            if (hovered && in.mousePressed[0])
            {
                e.mouse = mouse;
                e.handle = -1;
                e.under = 0;
                if (at) for (i32 i = 0; i < 8; ++i) if (usable(i, parent, at->rect) && (handlesOf(at->rect)[static_cast<usize>(i)] - mouse).length() < 7.0f * s) e.handle = i;
                if (e.handle >= 0) e.drag = InterfaceEdit::Drag::Resize;
                else
                {
                    // Pulling at what is selected moves it, also where a child of it is; only a click goes deeper.
                    if (at && model.selected() != root && at->rect.contains(mouse.x, mouse.y)) e.under = hit;
                    else model.select(hit ? hit : root);
                    e.drag = InterfaceEdit::Drag::Press;
                    at = p.placedOf(model.selected());
                    parent = model.parent(model.selected());
                }
                if (at) e.start = at->layout;
                if (parent) e.inside = p.insideOf(parent->id);
            }

            using Drag = InterfaceEdit::Drag;
            const Vec2 moved = mouse - e.mouse;
            if (e.drag == Drag::Press && in.mouseDown[0] && moved.length() > 4.0f * s && parent && at) e.drag = flows(parent->kind) ? Drag::Order : Drag::Move;
            f32 lineX = -1, lineY = -1;
            if ((e.drag == Drag::Move || e.drag == Drag::Resize) && in.mouseDown[0] && parent && at)
            {
                Rect to = e.start;
                const bool left = e.handle == 0 || e.handle == 6 || e.handle == 7, right = e.handle >= 2 && e.handle <= 4, top = e.handle >= 0 && e.handle <= 2, bottom = e.handle >= 4 && e.handle <= 6;
                const bool moves = e.drag == Drag::Move;
                Vec2 d = moved;
                if (moves && in.shift) { if (std::abs(d.x) > std::abs(d.y)) d.y = 0; else d.x = 0; }
                // Edges and middles of its parent and its neighbours catch it; not while Alt is held.
                if (!in.alt && !flows(parent->kind))
                {
                    std::vector<Rect> others{ e.inside };
                    for (const achui::Widget& c : parent->children) if (c.id != model.selected()) if (const achui::Placed* o = p.placedOf(c.id); o && o->drawn) others.push_back(o->layout);
                    const auto snap = [&](f32& by, f32 lo, f32 size, bool a, bool m, bool b, bool horizontal, f32& line) {
                        f32 best = 6.0f * s;
                        const f32 want = by;
                        for (const Rect& o : others)
                            for (const f32 there : horizontal ? std::array<f32, 3>{ o.x, o.x + o.w * 0.5f, o.right() } : std::array<f32, 3>{ o.y, o.y + o.h * 0.5f, o.bottom() })
                            {
                                const f32 mine[3] = { lo, lo + size * 0.5f, lo + size };
                                const bool may[3] = { a, m, b };
                                for (u32 i = 0; i < 3; ++i) if (may[i] && std::abs(mine[i] + want - there) < best) { best = std::abs(mine[i] + want - there); by = there - mine[i]; line = there; }
                            }
                    };
                    if (d.x != 0) snap(d.x, to.x, to.w, moves || left, moves, moves || right, true, lineX);
                    if (d.y != 0) snap(d.y, to.y, to.h, moves || top, moves, moves || bottom, false, lineY);
                }
                if (moves) { to.x += d.x; to.y += d.y; }
                else
                {
                    if (left) { const f32 by = (std::min)(d.x, to.w - scale); to.x += by; to.w -= by; }
                    if (top) { const f32 by = (std::min)(d.y, to.h - scale); to.y += by; to.h -= by; }
                    if (right) to.w = (std::max)(scale, to.w + d.x);
                    if (bottom) to.h = (std::max)(scale, to.h + d.y);
                }
                const auto whole = [](f32 v) { return std::round(v); };
                bool changed = false;
                if (flows(parent->kind))
                {
                    const Vec2 own = model.document().find(model.selected())->size;
                    changed = model.setField(model.selected(), "size", pairOf(right ? whole(to.w * k) : own.x, bottom ? whole(to.h * k) : own.y));
                }
                else
                {
                    const Rect local{ whole((to.x - e.inside.x) * k), whole((to.y - e.inside.y) * k), moves ? e.start.w * k : whole(to.w * k), moves ? e.start.h * k : whole(to.h * k) };
                    changed = model.setRect(model.selected(), local, e.inside.w * k, e.inside.h * k, { e.start.w * k, e.start.h * k });
                    caption = moves ? std::format("{:.0f}, {:.0f}", local.x, local.y) : std::format("{:.0f} x {:.0f}", local.w, local.h);
                }
                if (changed) e.touched(f);
            }
            if (e.drag == Drag::Order && parent && at)
            {
                const bool across = parent->kind == Kind::Row, grid = parent->kind == Kind::Grid;
                e.before = 0;
                Rect last{};
                bool found = false;
                for (const achui::Widget& c : parent->children)
                {
                    const achui::Placed* o = p.placedOf(c.id);
                    if (!o || !o->drawn) continue;
                    last = o->rect;
                    const bool past = across ? mouse.x > o->rect.x + o->rect.w * 0.5f : grid ? (mouse.y > o->rect.bottom() || (mouse.y > o->rect.y && mouse.x > o->rect.x + o->rect.w * 0.5f)) : mouse.y > o->rect.y + o->rect.h * 0.5f;
                    if (!past) { e.before = c.id; found = true; break; }
                }
                const f32 t = 3.0f * s;
                if (across || grid) dl.rectFilled({ (found ? last.x : last.right()) - t * 0.5f, last.y, t, last.h }, st.accent);
                else dl.rectFilled({ last.x, (found ? last.y : last.bottom()) - t * 0.5f, last.w, t }, st.accent);
            }
            if (!in.mouseDown[0])
            {
                if (e.drag == Drag::Press && e.under) model.select(e.under);
                if (e.drag == Drag::Order && parent && e.before != model.selected() && model.move(model.selected(), parent->id, e.before)) e.touched(f);
                e.drag = Drag::None;
            }

            // ---- frames ----
            if (hit && hit != model.selected() && e.drag == Drag::None) if (const achui::Placed* o = p.placedOf(hit)) dl.rect(o->rect, ui::rgba(255, 255, 255, 110));
            if (parent) if (const achui::Placed* o = p.placedOf(parent->id)) dl.rect(o->rect, ui::rgba(120, 160, 230, 120));
            at = p.placedOf(model.selected());
            if (at)
            {
                dl.rect(at->rect, at->drawn ? st.accent : ui::rgba(232, 128, 36, 110), 2.0f);
                parent = model.parent(model.selected());
                const auto h = handlesOf(at->rect);
                for (i32 i = 0; i < 8; ++i) if (usable(i, parent, at->rect))
                {
                    const Vec2 c = h[static_cast<usize>(i)];
                    dl.rectFilled({ c.x - 4 * s, c.y - 4 * s, 8 * s, 8 * s }, ui::rgba(20, 20, 22));
                    dl.rectFilled({ c.x - 3 * s, c.y - 3 * s, 6 * s, 6 * s }, ui::rgba(255, 255, 255));
                }
                m_ui.mark("handle:right", { h[3].x - 1, h[3].y - 1, 2, 2 });
                m_ui.mark("handle:corner", { h[4].x - 1, h[4].y - 1, 2, 2 });
            }
            if (lineX >= 0) dl.line({ lineX, r.y }, { lineX, r.bottom() }, ui::rgba(255, 80, 200));
            if (lineY >= 0) dl.line({ r.x, lineY }, { r.right(), lineY }, ui::rgba(255, 80, 200));
            if (!caption.empty() && at) m_ui.drawText(dl, { at->rect.x, at->rect.bottom() + 6 * s }, caption, ui::rgba(255, 255, 255));
        }

        // ---- what is wrong with it, and what it did ----
        std::vector<std::string> wrong = p.errors();
        for (const achui::BindingInfo& b : p.bindings()) if (!b.ok) wrong.push_back(b.error);
        const f32 lh = m_font.lineHeight() + 2;
        f32 y = r.bottom() - 6 * s;
        const auto line = [&](const std::string& text, u32 color) {
            y -= lh;
            dl.rectFilled({ r.x, y - 1, (std::min)(r.w, m_ui.textWidth(text) + 16 * s), lh }, ui::rgba(12, 12, 14, 220));
            m_ui.drawText(dl, { r.x + 8 * s, y }, text, color, r.right() - 4);
        };
        if (wrong.size() > 6) line(std::format("... and {} more", wrong.size() - 6), st.textDim);
        for (usize i = (std::min<usize>)(wrong.size(), 6); i-- > 0;) line(wrong[i], ui::rgba(255, 170, 90));
        if (trying && !e.status.empty()) line(e.status, st.accent);
        const achui::Runtime::Stats& stats = p.stats();
        m_ui.drawText(dl, { r.x + 8 * s, r.y + 5 * s }, std::format("{:.0f} %   {} widgets, {} bindings   {:.3f} ms", e.zoom * 100.0f, stats.widgets, stats.bindings, stats.updateMs + stats.drawMs), st.textDim, r.right());
        dl.popClip();
        m_ui.mark("canvas", r);
    }

    // ---- the properties --------------------------------------------------------------------------------------------------
    void EditorApp::drawInterfaceProperties(InterfaceEdit& e, const Rect& r)
    {
        InterfaceEdit::File& f = *e.now();
        achui::EditorModel& model = f.model;
        const ui::Style& st = m_ui.style();
        const f32 s = st.scale, pick = 30.0f * s;
        m_ui.beginPanel("##interfaceProperties", r, true, st.panelBg);
        const u32 id = model.selected();
        const achui::Widget* found = model.document().find(id);
        bool changed = false;
        // A text with a list to choose from behind it.
        const auto choose = [&](const char* label, std::string& v, const std::vector<std::string>& from) {
            m_ui.propertyLabel(label);
            m_ui.pushId(label);
            m_ui.leaveRight(pick);
            bool c = m_ui.inputText("##value", v, true);
            m_ui.leaveRight(0);
            m_ui.sameLine(4);
            c = pickText("##from", from, v) || c;
            m_ui.popId();
            return c;
        };
        m_ui.pushId(e.open);
        m_ui.pushId(static_cast<u64>(id));
        if (found)
        {
            const achui::Widget w = *found;  // changes below replace it
            const achui::Placed* at = f.preview.placedOf(id);
            const f32 k = 1.0f / (std::max)(1e-4f, f.preview.layoutScale());
            const Vec2 size = at ? Vec2{ at->layout.w * k, at->layout.h * k } : Vec2{ 100, 40 };
            const auto set = [&](const char* key, JsonValue v) { changed = model.setField(id, key, std::move(v)) || changed; };

            std::string name = w.name;
            if (m_ui.inputText("Name", name)) changed = model.rename(id, name) || changed;
            m_ui.propertyLabel("Kind");
            m_ui.textDim(achui::kindName(w.kind));
            bool visible = w.visible, enabled = w.enabled;
            if (m_ui.checkbox("Visible", visible)) set("visible", JsonValue(visible));
            if (achui::isFocusable(w.kind) && m_ui.checkbox("Enabled", enabled)) set("enabled", JsonValue(enabled));

            for (const Field& x : kFields)
            {
                if (x.kind != w.kind) continue;
                const JsonValue& now = w.raw[x.key];
                std::string text = now.asString();
                f32 number = now.asFloat(x.usual);
                i32 whole = now.asInt(static_cast<i32>(x.usual));
                switch (x.type)
                {
                    case 's': if (m_ui.inputText(x.label, text)) set(x.key, JsonValue(text)); break;
                    case 'n': if (m_ui.dragFloat(x.label, number, x.hi <= 1 ? 0.01f : (x.hi <= 10 ? 0.02f : 0.5f), x.lo, x.hi, "{:.2f}")) set(x.key, JsonValue(number)); break;
                    case 'i': if (m_ui.dragInt(x.label, whole, 0.1f, static_cast<i32>(x.lo), static_cast<i32>(x.hi))) set(x.key, JsonValue(whole)); break;
                    case 'b': { bool b = now.asBool(x.usual != 0); if (m_ui.checkbox(x.label, b)) set(x.key, JsonValue(b)); break; }
                    case 'c':
                    {
                        std::vector<std::string> all;
                        for (std::string_view rest = x.choices; !rest.empty();) { const usize c = rest.find(','); all.emplace_back(rest.substr(0, c)); rest = c == std::string_view::npos ? std::string_view{} : rest.substr(c + 1); }
                        i32 i = static_cast<i32>(std::find(all.begin(), all.end(), text) - all.begin());
                        if (i >= static_cast<i32>(all.size())) i = 0;
                        if (m_ui.combo(x.label, i, all)) set(x.key, JsonValue(all[static_cast<usize>(i)]));
                        break;
                    }
                    case 't': if (choose(x.label, text, e.textures)) set(x.key, JsonValue(text)); break;
                    case 'f': if (choose(x.label, text, e.interfaces)) set(x.key, JsonValue(text)); break;
                    case 'm': if (m_ui.inputText(x.label, text)) set(x.key, JsonValue(text)); if (choose("##thing", text, e.things)) set(x.key, JsonValue(text)); break;
                    case 'e': if (choose(x.label, text, e.entities)) set(x.key, JsonValue(text)); break;
                    case 'o':
                    {
                        std::string all;
                        for (const JsonValue& o : now.asArray()) all += (all.empty() ? "" : ", ") + o.asString();
                        if (!m_ui.inputText(x.label, all)) break;
                        JsonValue::Array out;
                        for (std::string_view rest = all; !rest.empty();)
                        {
                            const usize c = rest.find(',');
                            std::string_view one = rest.substr(0, c);
                            while (!one.empty() && one.front() == ' ') one.remove_prefix(1);
                            while (!one.empty() && one.back() == ' ') one.remove_suffix(1);
                            if (!one.empty()) out.push_back(JsonValue(std::string(one)));
                            rest = c == std::string_view::npos ? std::string_view{} : rest.substr(c + 1);
                        }
                        set(x.key, JsonValue(std::move(out)));
                        break;
                    }
                    default: break;
                }
                if (*x.tip) m_ui.tooltip(x.tip);
            }
            if (w.kind == Kind::Image)
            {
                std::array<f32, 4> nine{};
                for (usize i = 0; i < 4; ++i) nine[i] = w.raw["nineSlice"][i].asFloat();
                static constexpr const char* kSides[] = { "Fixed Left", "Fixed Top", "Fixed Right", "Fixed Bottom" };
                bool c = false;
                for (usize i = 0; i < 4; ++i) { c = m_ui.dragFloat(kSides[i], nine[i], 0.25f, 0, 10000, "{:.0f}") || c; m_ui.tooltip("Pixels of the picture's edge that are not stretched"); }
                if (c) set("nineSlice", quadOf(nine));
            }

            // ---- place ----
            const achui::Widget* parent = model.parent(id);
            const bool inRow = parent && flows(parent->kind);
            if (m_ui.collapsingHeader("Place"))
            {
                if (!inRow)
                {
                    static constexpr const char* kPlaces[] = { "Top Left", "Top", "Top Right", "Left", "Middle", "Right", "Bottom Left", "Bottom", "Bottom Right" };
                    const f32 bw = (m_ui.availableWidth() - 8) / 3.0f;
                    for (i32 i = 0; i < 9; ++i)
                    {
                        if (i % 3) m_ui.sameLine(4);
                        if (m_ui.button(kPlaces[i], { bw, 0 })) changed = model.setAnchorPreset(id, i, size) || changed;
                    }
                    if (m_ui.button("Fill All of It", { m_ui.availableWidth(), 0 })) changed = model.setAnchorPreset(id, 9, size) || changed;
                }
                else m_ui.textWrapped(std::format("Its {} gives it its place. Drag it to change the order.", achui::kindName(parent->kind)), st.textDim);
                std::array<f32, 4> o = w.offsets, a{ w.anchorsMin.x, w.anchorsMin.y, w.anchorsMax.x, w.anchorsMax.y };
                Vec2 sz = w.size, pivot = w.pivot;
                bool c = false;
                if (!inRow)
                {
                    c = m_ui.dragFloat("X", o[0], 0.5f, -1e5f, 1e5f, "{:.0f}");
                    m_ui.tooltip("From its anchor to its pivot");
                    c = m_ui.dragFloat("Y", o[1], 0.5f, -1e5f, 1e5f, "{:.0f}") || c;
                    if (a[2] > a[0]) { c = m_ui.dragFloat("Right Edge", o[2], 0.5f, -1e5f, 1e5f, "{:.0f}") || c; }
                    else o[2] += o[0] - w.offsets[0];
                    if (a[3] > a[1]) { c = m_ui.dragFloat("Bottom Edge", o[3], 0.5f, -1e5f, 1e5f, "{:.0f}") || c; }
                    else o[3] += o[1] - w.offsets[1];
                    if (c) set("offsets", quadOf(o));
                }
                c = m_ui.dragFloat("Width", sz.x, 0.5f, 0, 1e5f, "{:.0f}");
                m_ui.tooltip("0: between its anchors, or as large as what is in it");
                c = m_ui.dragFloat("Height", sz.y, 0.5f, 0, 1e5f, "{:.0f}") || c;
                if (c) set("size", pairOf(sz.x, sz.y));
                m_ui.propertyLabel("Now");
                m_ui.textDim(std::format("{:.0f} x {:.0f}", size.x, size.y));
                if (inRow)
                {
                    bool fillX = a[2] > a[0], fillY = a[3] > a[1];
                    if (m_ui.checkbox("Share the Width", fillX)) { a[0] = 0; a[2] = fillX ? 1.0f : 0.0f; set("anchors", quadOf(a)); }
                    m_ui.tooltip("Takes its part of the room that is left");
                    if (m_ui.checkbox("Share the Height", fillY)) { a[1] = 0; a[3] = fillY ? 1.0f : 0.0f; set("anchors", quadOf(a)); }
                    static constexpr const char* kSpans[] = { "Width Part", "Height Part" };
                    for (usize i = 0; i < 2; ++i)
                    {
                        f32 part = a[i + 2] - a[i];
                        if (part > 0 && m_ui.dragFloat(kSpans[i], part, 0.01f, 0.01f, 100, "{:.2f}")) { a[i + 2] = a[i] + part; set("anchors", quadOf(a)); }
                    }
                }
                else
                {
                    static constexpr const char* kAnchors[] = { "Anchor Left", "Anchor Top", "Anchor Right", "Anchor Bottom" };
                    c = false;
                    for (usize i = 0; i < 4; ++i) { c = m_ui.sliderFloat(kAnchors[i], a[i], 0, 1, 2) || c; m_ui.tooltip("Where in its parent: 0 is left or top, 1 is right or bottom"); }
                    if (c) { a[2] = (std::max)(a[0], a[2]); a[3] = (std::max)(a[1], a[3]); set("anchors", quadOf(a)); }
                    c = m_ui.sliderFloat("Pivot X", pivot.x, 0, 1, 2);
                    c = m_ui.sliderFloat("Pivot Y", pivot.y, 0, 1, 2) || c;
                    if (c) set("pivot", pairOf(pivot.x, pivot.y));
                }
                f32 turn = w.rotation;
                Vec2 grow = w.scale;
                const auto setTransform = [&](const char* key, JsonValue v) {
                    JsonValue::Object o = w.raw["transform"].asObject();
                    o[key] = std::move(v);
                    set("transform", JsonValue(std::move(o))); };
                if (m_ui.dragFloat("Rotation", turn, 0.5f, -360, 360, "{:.0f}")) setTransform("rotation", JsonValue(turn));
                if (m_ui.dragFloat("Scale", grow.x, 0.01f, 0.01f, 20, "{:.2f}")) setTransform("scale", pairOf(grow.x, grow.x));
            }

            // ---- look ----
            if (m_ui.collapsingHeader("Look"))
            {
                std::string style = w.style;
                if (choose("Style", style, f.preview.styleNames())) set("style", JsonValue(style));
                m_ui.tooltip("Of the style sheet. Without one: the style with the name of its kind.");
                f32 opacity = w.opacity;
                if (m_ui.sliderFloat("Opacity", opacity, 0, 1, 2)) set("opacity", JsonValue(opacity));
                if (w.kind == Kind::Map) { u32 c = achui::parseColor(w.raw["unseen"], ui::rgba(18, 20, 24, 255)); if (editUiColor("The Unknown", c)) set("unseen", achui::colorJson(c)); }  // T26.15
                if (w.kind == Kind::Image) { u32 tint = achui::parseColor(w.raw["tint"], 0xFFFFFFFFu); if (editUiColor("Tint", tint)) set("tint", achui::colorJson(tint)); }
                if (const achui::Style* now = f.preview.styleOf(id))
                {
                    const achui::Style look = *now;
                    const bool acts = achui::isFocusable(w.kind), fills = w.kind == Kind::Bar || w.kind == Kind::CheckBox || w.kind == Kind::Slider || w.kind == Kind::Choice;
                    const auto own = [&](const char* key) {  // of this widget, not of its style: can be given back
                        if (!w.raw.contains(key)) return;
                        m_ui.sameLine(4);
                        if (m_ui.button(std::format("x##{}", key), { 22.0f * s, 0 })) changed = model.removeField(id, key) || changed;
                        m_ui.tooltip("Back to its style");
                    };
                    const auto color = [&](const char* label, const char* key, u32 c) {
                        m_ui.leaveRight(w.raw.contains(key) ? 26.0f * s : 0.0f);
                        const bool edited = editUiColor(label, c);
                        m_ui.leaveRight(0);
                        if (edited) set(key, achui::colorJson(c)); else own(key);
                    };
                    const auto number = [&](const char* label, const char* key, f32 v, f32 hi) {
                        m_ui.leaveRight(w.raw.contains(key) ? 26.0f * s : 0.0f);
                        const bool edited = m_ui.dragFloat(label, v, 0.25f, 0, hi, "{:.1f}");
                        m_ui.leaveRight(0);
                        if (edited) set(key, JsonValue(v)); else own(key);
                    };
                    color("Background", "background", look.background);
                    if (w.kind == Kind::Text || acts || w.kind == Kind::Bar) { color("Text Colour", "textColor", look.text); number("Text Size", "fontSize", look.fontSize, 300); }
                    if (fills) color("Fill", "fill", look.fill);
                    if (w.kind == Kind::Bar) color("Lost Part", "fillDelay", look.fillDelay);
                    if (acts) { color("Under the Mouse", "hovered", look.hovered); color("Pressed", "pressed", look.pressed); color("Selected", "selected", look.selected); color("Disabled", "disabled", look.disabled); color("Focus Frame", "focused", look.focused); }
                    color("Border", "border", look.border);
                    number("Border Width", "borderWidth", look.borderWidth, 20);
                    number("Round Corners", "radius", look.radius, 1000);
                    if (!w.children.empty() || achui::isContainer(w.kind)) number("Spacing", "spacing", look.spacing, 1000);
                    std::array<f32, 4> pad = look.padding;
                    static constexpr const char* kPads[] = { "Inside Left", "Inside Top", "Inside Right", "Inside Bottom" };
                    bool c = false;
                    for (usize i = 0; i < 4; ++i) c = m_ui.dragFloat(kPads[i], pad[i], 0.25f, 0, 1000, "{:.0f}") || c;
                    if (c) set("padding", quadOf(pad));
                }
            }

            // ---- bindings and events ----
            const auto table = [&](const char* title, const std::map<std::string, std::string, std::less<>>& entries, const std::vector<std::string>& keys, const std::vector<std::string>& from, bool binds) {
                if (!m_ui.collapsingHeader(title)) return;
                m_ui.pushId(title);
                for (const auto& [key, value] : entries)
                {
                    std::string v = value;
                    m_ui.pushId(key);
                    m_ui.propertyLabel(key);
                    m_ui.leaveRight(pick + 26.0f * s);
                    bool c = m_ui.inputText("##value", v, true);
                    m_ui.leaveRight(0);
                    m_ui.sameLine(4);
                    c = pickText("##from", from, v) || c;
                    m_ui.sameLine(4);
                    if (m_ui.button("x##remove", { 22.0f * s, 0 })) changed = (binds ? model.removeBinding(id, key) : model.removeEvent(id, key)) || changed;
                    else if (c && v != value) changed = (binds ? model.setBinding(id, key, v) : model.setEvent(id, key, v)) || changed;
                    if (binds) for (const achui::BindingInfo& b : f.preview.bindings()) if (b.widgetId == id && b.target == key && !b.ok) m_ui.textWrapped(b.error, ui::rgba(255, 170, 90));
                    m_ui.popId();
                }
                if (m_ui.button(binds ? "+ Binding" : "+ Event")) m_ui.openPopup("##add");
                if (m_ui.beginPopup("##add", 180.0f * s))
                {
                    for (const std::string& key : keys)
                    {
                        if (entries.contains(key) || !m_ui.selectable(key, false)) continue;
                        if (binds) changed = model.setBinding(id, key, key == "text" ? "title" : (key == "visible" || key == "enabled" || key == "selected" || key == "checked" ? "= true" : (key == "color" ? "= \"#ffffff\"" : (key == "max" ? "= 100" : "= 1")))) || changed;
                        else changed = model.setEvent(id, key, "close") || changed;
                        m_ui.closeCurrentPopup();
                    }
                    m_ui.endPopup();
                }
                m_ui.popId();
            };
            std::vector<std::string> from = e.sources;
            for (const auto& [name2, fact] : f.preview.parameters().all()) from.push_back("param." + name2);
            table("Bindings", w.bindings, targetsOf(w.kind), from, true);
            table("Events", w.events, id == model.document().root.id ? std::vector<std::string>{ "opened", "closed", "clicked", "hovered", "unhovered" } : std::vector<std::string>{ "clicked", "chosen", "changed", "focused", "hovered", "unhovered" }, e.actions, false);
        }

        // ---- the values to try it with ----
        if (m_ui.collapsingHeader("Values to Try"))
        {
            std::set<std::string> names;
            for (const achui::BindingInfo& b : f.preview.bindings()) namesIn(b.source, names);
            for (const std::string& n : names)
            {
                const usize dot = n.find('.');
                const std::string kind = n.substr(0, dot), name = n.substr(dot + 1);
                game::Facts* store = kind == "fact" ? &e.facts : (kind == "setting" ? &e.settings : (kind == "param" ? &f.preview.parameters() : nullptr));
                const auto pretend = e.host.pretend.find(n);
                if (!store && pretend == e.host.pretend.end()) continue;  // the scene has it
                const game::FactValue* now = store ? store->find(name) : &pretend->second;
                game::FactValue v = now ? *now : game::FactValue(std::string());
                bool c = false;
                if (bool* b = std::get_if<bool>(&v)) c = m_ui.checkbox(n, *b);
                else if (f64* d = std::get_if<f64>(&v)) { f32 x = static_cast<f32>(*d); c = m_ui.dragFloat(n, x, 0.1f, -1e6f, 1e6f, "{:.2f}"); *d = x; }
                else { std::string t = std::get<std::string>(v); c = m_ui.inputText(n, t); if (c) v = readValue(t); }
                if (!c) continue;
                if (!store) pretend->second = v;
                else store->set(name, v);
                if (kind == "param") f.values[name] = v;
            }
            if (names.empty()) m_ui.textDim("Nothing in it comes from outside.");
        }

        // ---- the whole interface ----
        const achui::Document& doc = model.document();
        const auto setDoc = [&](const char* key, JsonValue v) { changed = model.setDocumentField(key, std::move(v)) || changed; };
        if (m_ui.collapsingHeader("The Whole Interface", id == doc.root.id))
        {
            bool pauses = doc.pausesGame, takes = doc.takesInput, shows = doc.showsMouse, back = doc.closeOnBack;
            Vec2 reference = doc.reference, safe = doc.safeArea;
            std::string sheet = doc.styleSheet;
            if (choose("Style Sheet", sheet, e.sheets)) setDoc("styleSheet", JsonValue(sheet));
            if (m_ui.checkbox("Pauses the Game", pauses)) setDoc("pausesGame", JsonValue(pauses));
            if (m_ui.checkbox("Takes the Input", takes)) setDoc("takesInput", JsonValue(takes));
            m_ui.tooltip("The game gets no keys and no mouse while it is open");
            if (m_ui.checkbox("Shows the Mouse", shows)) setDoc("showsMouse", JsonValue(shows));
            if (m_ui.checkbox("Esc Closes It", back)) setDoc("closeOnBack", JsonValue(back));
            bool c = m_ui.dragFloat("Made for Width", reference.x, 1, 64, 16384, "{:.0f}");
            m_ui.tooltip("All sizes are pixels of such a screen; on others everything grows or shrinks with it");
            c = m_ui.dragFloat("Made for Height", reference.y, 1, 64, 16384, "{:.0f}") || c;
            if (c) setDoc("reference", pairOf(reference.x, reference.y));
            c = m_ui.dragFloat("Edge Left, Right", safe.x, 0.5f, 0, 4000, "{:.0f}");
            c = m_ui.dragFloat("Edge Top, Bottom", safe.y, 0.5f, 0, 4000, "{:.0f}") || c;
            if (c) setDoc("safeArea", pairOf(safe.x, safe.y));
        }
        if (m_ui.collapsingHeader("Animations", id == doc.root.id))
        {
            const JsonValue all = doc.raw["animations"];
            JsonValue::Object out = all.asObject();
            bool c = false;
            for (const auto& [name, was] : all.asObject())
            {
                JsonValue::Object a = was.asObject();
                bool removed = false, edited = false;
                m_ui.pushId(name);
                if (m_ui.collapsingHeader(name, true, &removed))
                {
                    if (m_ui.button("Play##animation")) (void)f.preview.play(name);
                    f32 time = was["time"].asFloat(0.2f);
                    if (m_ui.dragFloat("Seconds", time, 0.01f, 0, 60, "{:.2f}")) { a["time"] = JsonValue(time); edited = true; }
                    static const std::vector<std::string> kEases{ "out", "in", "inOut", "linear", "back" };
                    i32 ease = static_cast<i32>(std::find(kEases.begin(), kEases.end(), was["ease"].asString()) - kEases.begin()) % static_cast<i32>(kEases.size());
                    if (m_ui.combo("Course", ease, kEases)) { a["ease"] = JsonValue(kEases[static_cast<usize>(ease)]); edited = true; }
                    std::string widget = was["widget"].asString();
                    if (m_ui.inputText("Widget", widget)) { if (widget.empty()) a.erase("widget"); else a["widget"] = JsonValue(widget); edited = true; }
                    m_ui.tooltip("Its name; empty: all of the interface");
                    struct Pair { const char* first; const char* second; const char* key; f32 usual, speed; };
                    static constexpr Pair kPairs[] = { { "Opacity from", "Opacity to", "opacity", 1, 0.01f }, { "Scale from", "Scale to", "scale", 1, 0.01f }, { "Turn from", "Turn to", "rotation", 0, 1 } };
                    for (const Pair& p : kPairs)
                    {
                        f32 x = was[p.key][usize(0)].asFloat(p.usual), y = was[p.key][usize(1)].asFloat(p.usual);
                        const bool one = m_ui.dragFloat(p.first, x, p.speed, -36000, 36000, "{:.2f}"), two = m_ui.dragFloat(p.second, y, p.speed, -36000, 36000, "{:.2f}");
                        if (one || two) { a[p.key] = pairOf(x, y); edited = true; }
                    }
                    static constexpr const char* kMoves[] = { "X from", "Y from", "X to", "Y to" };
                    f32 move[4]{};
                    bool m = false;
                    for (usize i = 0; i < 4; ++i) { move[i] = was["offset"][i / 2][i % 2].asFloat(); m = m_ui.dragFloat(kMoves[i], move[i], 0.5f, -1e5f, 1e5f, "{:.0f}") || m; }
                    if (m) { a["offset"] = JsonValue(JsonValue::Array{ pairOf(move[0], move[1]), pairOf(move[2], move[3]) }); edited = true; }
                }
                m_ui.popId();
                if (removed) { out.erase(name); c = true; }
                else if (edited) { out[name] = JsonValue(std::move(a)); c = true; }
            }
            if (m_ui.button("+ Animation")) m_ui.openPopup("##animation");
            if (m_ui.beginPopup("##animation", 200.0f * s))
            {
                m_ui.textDim("open and close play by themselves");
                std::vector<std::string> names{ "open", "close" };
                for (u32 i = 1; i < 100 && names.size() < 3; ++i) if (!out.contains(std::format("animation{}", i))) names.push_back(std::format("animation{}", i));
                for (const std::string& n : names)
                {
                    if (out.contains(n) || !m_ui.selectable(n, false)) continue;
                    out[n] = JsonValue(JsonValue::Object{ { "time", JsonValue(0.2f) }, { "ease", JsonValue(n == "close" ? "in" : "out") }, { "opacity", n == "close" ? pairOf(1, 0) : pairOf(0, 1) } });
                    c = true;
                    m_ui.closeCurrentPopup();
                }
                m_ui.endPopup();
            }
            if (c) setDoc("animations", JsonValue(std::move(out)));
        }
        m_ui.popId();
        m_ui.popId();
        if (changed) e.touched(f);
        m_ui.endPanel();
    }

    // ---- a style sheet ---------------------------------------------------------------------------------------------------
    void EditorApp::drawInterfaceStyles(InterfaceEdit& e, const Rect& list, const Rect& properties)
    {
        InterfaceEdit::File& f = *e.now();
        const ui::Style& st = m_ui.style();
        auto& styles = f.sheet.styles;
        m_ui.beginPanel("##styleList", list, true, st.panelBg);
        if (m_ui.button("+ Style", { m_ui.availableWidth(), 0 }))
        {
            std::string name = "Style1";
            for (u32 i = 2; styles.contains(name); ++i) name = std::format("Style{}", i);
            e.keep(f);
            achui::Style made = styles.contains(f.styleName) ? styles.find(f.styleName)->second : achui::Style{};  // like the selected one
            made.name = name;
            styles.emplace(name, std::move(made));
            f.styleName = name;
            e.touched(f);
        }
        for (const auto& [name, style] : styles) if (m_ui.selectable(name, name == f.styleName)) { f.styleName = name; f.stale = true; }
        m_ui.textWrapped("A style with the name of a kind, such as Button, is for all of that kind without a style of their own.", st.textDim);
        m_ui.endPanel();

        m_ui.beginPanel("##styleProperties", properties, true, st.panelBg);
        const auto it = styles.find(f.styleName);
        if (it == styles.end()) m_ui.textDim("Choose a style.");
        else
        {
            m_ui.pushId(e.open + f.styleName);
            achui::Style x = it->second;
            std::string name = x.name;
            const bool renamed = m_ui.inputText("Name", name) && !name.empty() && !styles.contains(name);
            bool c = false;
            struct Color { const char* label; u32 achui::Style::* at; };
            static constexpr Color kColors[] = { { "Background", &achui::Style::background }, { "Text", &achui::Style::text }, { "Fill", &achui::Style::fill }, { "Lost Part", &achui::Style::fillDelay }, { "Under the Mouse", &achui::Style::hovered },
                { "Pressed", &achui::Style::pressed }, { "Selected", &achui::Style::selected }, { "Disabled", &achui::Style::disabled }, { "Focus Frame", &achui::Style::focused }, { "Border", &achui::Style::border } };
            for (const Color& k : kColors) c = editUiColor(k.label, x.*k.at) || c;
            c = m_ui.dragFloat("Text Size", x.fontSize, 0.25f, 1, 300, "{:.1f}") || c;
            c = m_ui.dragFloat("Border Width", x.borderWidth, 0.1f, 0, 20, "{:.1f}") || c;
            c = m_ui.dragFloat("Round Corners", x.radius, 0.25f, 0, 1000, "{:.1f}") || c;
            c = m_ui.dragFloat("Spacing", x.spacing, 0.25f, 0, 1000, "{:.1f}") || c;
            static constexpr const char* kPads[] = { "Inside Left", "Inside Top", "Inside Right", "Inside Bottom" };
            for (usize i = 0; i < 4; ++i) c = m_ui.dragFloat(kPads[i], x.padding[i], 0.25f, 0, 1000, "{:.0f}") || c;
            const bool remove = m_ui.button("Remove This Style");
            m_ui.popId();
            if (c || renamed || remove)
            {
                e.keep(f);
                if (remove || renamed) styles.erase(f.styleName);
                if (renamed) { x.name = name; f.styleName = name; }
                if (!remove) styles.insert_or_assign(f.styleName, std::move(x));
                else f.styleName = styles.empty() ? std::string() : styles.begin()->first;
                e.touched(f);
            }
        }
        m_ui.endPanel();
    }
}
