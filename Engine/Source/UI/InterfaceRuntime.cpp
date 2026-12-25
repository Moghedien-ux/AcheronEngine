// Shows an interface (T24.4): bindings, layout, focus, events, animations and drawing. The file itself is Interface.cpp.
//
// The widget tree becomes one array of nodes, parents before children, with everything decided that does not change. Per
// frame only what a binding reports as different is worked out again; the layout only when a visible size changed.
#include <Acheron/UI/Interface.h>
#include <Acheron/Game/Texts.h>

#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Content/TextureStreamer.h>
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Entity/EntityRuntime.h>
#include <Acheron/Physics/SimPhysics.h>
#include <Acheron/Platform/InputMap.h>
#include <Acheron/Script/Expression.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/Scene.h>
#include <Acheron/World/WorldMap.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <unordered_map>
#include <unordered_set>

namespace acheron::achui
{
    using script::Value;
    using script::ValueKind;

    namespace
    {
        constexpr usize kMaxWidgets = 10000;  // of a screen with everything it nests
        constexpr usize kMaxRows    = 500;    // of a list
        constexpr u32 kNone = kInvalidIndex;

        [[nodiscard]] f64 nowMs() { return std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

        [[nodiscard]] std::string cleanPath(std::string p)
        {
            std::replace(p.begin(), p.end(), '\\', '/');
            while (p.starts_with("./")) p.erase(0, 2);
            return p;
        }

        [[nodiscard]] Value toValue(const game::FactValue& v) { return std::visit([](const auto& x) { return Value(x); }, v); }
        [[nodiscard]] bool sameAs(const Value& v, const game::FactValue& f)
        {
            if (const auto* s = std::get_if<std::string>(&f)) return v.isString() && v.string() == *s;
            if (const auto* b = std::get_if<bool>(&f)) return v.kind() == ValueKind::Bool && v.boolean() == *b;
            return v.isNumber() && v.number() == std::get<f64>(f);
        }
        [[nodiscard]] game::FactValue parsedValue(const std::string& s)
        {
            if (s == "true" || s == "yes") return true;
            if (s == "false" || s == "no") return false;
            char* end = nullptr;
            const f64 n = std::strtod(s.c_str(), &end);
            return !s.empty() && end == s.c_str() + s.size() ? game::FactValue(n) : game::FactValue(s);
        }
        [[nodiscard]] game::FactValue fromJson(const JsonValue& j) { return game::factFromJson(j); }

        void writeNumber(std::string& out, f64 v, i32 decimals)
        {
            if (decimals < 0) decimals = std::abs(v - std::round(v)) < 1e-6 ? 0 : 2;
            std::format_to(std::back_inserter(out), "{:.{}f}", v, (std::min)(decimals, 6));
        }

        // A turn, a scale and a shift of points on the screen.
        struct Affine
        {
            f32 a{ 1 }, b{ 0 }, c{ 0 }, d{ 1 }, x{ 0 }, y{ 0 };  // x' = a x + c y + x
            [[nodiscard]] Vec2 point(Vec2 p) const { return { a * p.x + c * p.y + x, b * p.x + d * p.y + y }; }
            [[nodiscard]] Affine after(const Affine& o) const  // first o, then this
            {
                return { a * o.a + c * o.b, b * o.a + d * o.b, a * o.c + c * o.d, b * o.c + d * o.d, a * o.x + c * o.y + x, b * o.x + d * o.y + y };
            }
            [[nodiscard]] bool back(Vec2 p, Vec2& out) const
            {
                const f32 det = a * d - b * c;
                if (std::abs(det) < 1e-9f) return false;
                p.x -= x; p.y -= y;
                out = { (d * p.x - c * p.y) / det, (a * p.y - b * p.x) / det };
                return true;
            }
            [[nodiscard]] ui::Rect bounds(const ui::Rect& r) const
            {
                const Vec2 p[4] = { point({ r.x, r.y }), point({ r.right(), r.y }), point({ r.x, r.bottom() }), point({ r.right(), r.bottom() }) };
                Vec2 lo = p[0], hi = p[0];
                for (const Vec2& q : p) { lo = { (std::min)(lo.x, q.x), (std::min)(lo.y, q.y) }; hi = { (std::max)(hi.x, q.x), (std::max)(hi.y, q.y) }; }
                return { lo.x, lo.y, hi.x - lo.x, hi.y - lo.y };
            }
        };

        [[nodiscard]] u32 mixColor(u32 a, u32 b, f32 t)
        {
            u32 out = 0;
            for (u32 s = 0; s < 32; s += 8)
            {
                const f32 x = static_cast<f32>((a >> s) & 0xFF), y = static_cast<f32>((b >> s) & 0xFF);
                out |= static_cast<u32>(std::clamp(x + (y - x) * t + 0.5f, 0.0f, 255.0f)) << s;
            }
            return out;
        }
        [[nodiscard]] u32 timesColor(u32 a, u32 b)
        {
            if (b == 0xFFFFFFFFu) return a;
            u32 out = 0;
            for (u32 s = 0; s < 32; s += 8) out |= (((a >> s) & 0xFF) * ((b >> s) & 0xFF) / 255u) << s;
            return out;
        }
        [[nodiscard]] u32 fade(u32 c, f32 alpha) { return alpha >= 0.999f ? c : ui::withAlpha(c, static_cast<u32>(static_cast<f32>(c >> 24) * (std::max)(alpha, 0.0f) + 0.5f)); }

        void drawGlyphs(ui::DrawList& dl, const Fonts::Sized& f, Vec2 at, std::string_view s, u32 color)
        {
            if ((color >> 24) == 0) return;
            const u32 atlas = f.font->textureSrv == kInvalidIndex ? kInvalidIndex : f.font->textureSrv | (f.scale == 1.0f ? 0u : ui::kSmoothFont);
            if (atlas == kInvalidIndex) return;
            f32 x = std::round(at.x);
            const f32 y = std::round(at.y);
            for (usize i = 0; i < s.size();)
            {
                const ui::Glyph& g = f.font->glyph(ui::nextCodepoint(s, i));
                if (g.x1 > g.x0) dl.glyphQuad({ x + g.x0 * f.scale, y + g.y0 * f.scale, (g.x1 - g.x0) * f.scale, (g.y1 - g.y0) * f.scale }, { g.u0, g.v0 }, { g.u1, g.v1 }, color, atlas);
                x += g.advance * f.scale;
            }
        }

        // Pieces of a text that fit into `width`: broken at spaces and new lines, a longer word anywhere.
        void breakLines(const Fonts::Sized& f, std::string_view text, f32 width, std::vector<std::pair<u32, u32>>& out)
        {
            out.clear();
            usize start = 0;
            while (start <= text.size())
            {
                const usize end = (std::min)(text.find('\n', start), text.size());
                usize from = start;
                do
                {
                    usize fits = from, space = std::string_view::npos, i = from;
                    f32 w = 0;
                    while (i < end)
                    {
                        if (text[i] == ' ') space = i;
                        const usize at = i;
                        const u32 c = ui::nextCodepoint(text, i);
                        // T25.10: Chinese and Japanese are written without spaces; a line does not begin with their full stops
                        if (at > from && ((c >= 0x3040 && c < 0xA000) || (c >= 0xF900 && c < 0xFB00) || (c >= 0xFF10 && c < 0xFF61 && c != 0xFF1A && c != 0xFF1B && c != 0xFF1F && c != 0xFF5D))) space = at;
                        w += f.font->glyph(c).advance * f.scale;
                        if (w > width && text[at] != ' ' && at > from) break;
                        fits = i;
                    }
                    if (fits < end && space != std::string_view::npos && space > from) fits = space;
                    if (fits == from && from < end) { i = from; (void)ui::nextCodepoint(text, i); fits = i; }
                    usize last = fits;
                    while (last > from && text[last - 1] == ' ') --last;
                    out.push_back({ static_cast<u32>(from), static_cast<u32>(last - from) });
                    from = fits;
                    while (from < end && text[from] == ' ') ++from;
                } while (from < end);
                start = end + 1;
            }
        }

        [[nodiscard]] const Style& plainStyle(Kind k)
        {
            static const std::array<Style, static_cast<usize>(Kind::Count)> styles = [] {
                std::array<Style, static_cast<usize>(Kind::Count)> a{};
                for (usize i = 0; i < a.size(); ++i)
                {
                    a[i].background = 0;
                    a[i].borderWidth = 0;
                    a[i].padding = { 0, 0, 0, 0 };
                    a[i].hovered = ui::rgba(255, 255, 255, 16);
                    a[i].pressed = ui::rgba(255, 255, 255, 8);
                    a[i].disabled = 0;
                }
                Style& button = a[static_cast<usize>(Kind::Button)];
                button = Style{};
                button.background = ui::rgba(52, 54, 62); button.hovered = ui::rgba(66, 69, 80); button.radius = 4; button.padding = { 12, 6, 12, 6 };
                a[static_cast<usize>(Kind::Bar)].background = ui::rgba(0, 0, 0, 128);
                return a;
            }();
            return styles[static_cast<usize>(k)];
        }

        [[nodiscard]] ecs::EntityId findEntity(const world::Scene& scene, std::string_view name)
        {
            ecs::EntityId found = ecs::kNullEntity;
            const auto same = [](char a, char b) { return std::tolower(static_cast<u8>(a)) == std::tolower(static_cast<u8>(b)); };
            constexpr std::string_view kPlayer = "player";
            if (scene.localPlayer() >= 0 && std::equal(kPlayer.begin(), kPlayer.end(), name.begin(), name.end(), same))  // T25.8: the one at this computer
            {
                scene.registry().each<world::CharacterControllerComponent>([&](ecs::EntityId e, const world::CharacterControllerComponent& cc) { if (cc.enablePlayerInput && cc.player == scene.localPlayer()) found = e; });
                if (scene.isValid(found) || scene.localPlayer() > 0) return found;  // not that of the server
            }
            const ecs::EntityId exact = scene.findByName(std::string(name));
            if (scene.isValid(exact)) return exact;
            // "player" finds "Player"
            const_cast<world::Scene&>(scene).registry().each<world::NameComponent>([&](ecs::EntityId e, const world::NameComponent& n) {
                if (found == ecs::kNullEntity && std::equal(n.name.begin(), n.name.end(), name.begin(), name.end(), same)) found = e;
            });
            return found;
        }
    }

    // ---- fonts ---------------------------------------------------------------------------
    void Fonts::need(std::string_view text)
    {
        for (usize i = 0; i < text.size();)
        {
            if (static_cast<u8>(text[i]) < 0x80) { ++i; continue; }
            const u32 c = ui::nextCodepoint(text, i);
            if (!ui::Font::standard(c) && m_known.insert(c).second) m_letters.push_back(c);
        }
    }

    Fonts::Sized Fonts::at(f32 pixels)
    {
        const f32 wanted = std::clamp(pixels, 4.0f, 400.0f);
        // Every whole size up to 40, then in steps. A size between two is drawn with the next one.
        i32 size = static_cast<i32>(std::lround(wanted));
        if (size > 40) size = (std::min)((size + 7) / 8 * 8, 128);
        const auto ready = [&](i32 key, Made& m) {
            if (m.letters < m_letters.size())
            {
                if (m.font->add(std::span(m_letters).subspan(m.letters)) && m_upload) m_upload(*m.font);
                m.letters = m_letters.size();
            }
            return Sized{ m.font.get(), key == size && size <= 40 ? 1.0f : wanted / static_cast<f32>(key) }; };
        if (const auto it = m_fonts.find(size); it != m_fonts.end()) return ready(it->first, it->second);
        if (m_fonts.size() >= 48)  // a window dragged through all sizes: enough is enough
        {
            auto it = m_fonts.lower_bound(size);
            if (it == m_fonts.end()) --it;
            return ready(it->first, it->second);
        }
        auto font = std::make_unique<ui::Font>();
        if (!font->build(m_face.c_str(), static_cast<f32>(size)) && !m_fonts.empty()) return ready(m_fonts.begin()->first, m_fonts.begin()->second);
        (void)font->add(m_letters);
        if (m_upload) m_upload(*font);
        return ready(size, m_fonts.emplace(size, Made{ std::move(font), m_letters.size() }).first->second);
    }

    const game::FactValue* Row::find(std::string_view name) const noexcept
    {
        for (const auto& [n, v] : values) if (n == name) return &v;
        return nullptr;
    }

    void Host::setList(std::string_view name, std::vector<Row> rows)
    {
        const auto it = lists.find(name);
        RowList& l = it != lists.end() ? it->second : lists[std::string(name)];
        l.rows = std::move(rows);
        ++l.revision;
    }

    // =================================================================================
    struct Runtime::Impl
    {
        enum class Target : u8 { Text, Visible, Value, Min, Max, Opacity, Enabled, Checked, Index, Color, X, Y, Selected, Thing, Turn, Zoom, Texture };

        // One thing that a binding reads.
        struct Source
        {
            enum class Kind : u8 { Fps, Time, Title, Fact, Setting, Parameter, Row, Key, Distance, Entity } kind{ Kind::Fps };
            std::string name;        // "quest.done"; of an entity what comes after its name
            std::string entityName;
            Value value;
            u64 revision{ ~0ull };
            f64 again{ 0.0 };        // when to look again for what is missing
            ecs::EntityId entity{ ecs::kNullEntity };
            bool maximum{ false };   // "health.max"
            bool wasPad{ false };
            std::unique_ptr<script::Expression> field;  // for all of an entity that is no attribute
        };

        struct Binding
        {
            u32 node{ 0 }, info{ 0 };
            Target target{ Target::Text };
            u16 first{ 0 }, count{ 0 };   // of sources
            u32 firstSource{ 0 };
            std::unique_ptr<script::Expression> expression;  // null: the one source as it is
            bool always{ false }, fresh{ true }, twoWay{ false };
            Value last;
        };

        struct Track
        {
            f32 time{ 0.2f };
            enum class Ease : u8 { Out, In, InOut, Linear, Back } ease{ Ease::Out };
            Vec2 opacity{ 1, 1 }, scale{ 1, 1 }, rotation{ 0, 0 }, offset[2]{};
            u32 tint[2]{ 0xFFFFFFFFu, 0xFFFFFFFFu };
            std::string target;
            bool hold{ false };
        };
        struct Playing { const Track* track{ nullptr }; std::string name; u32 node{ 0 }; f32 t{ 0 }; };
        struct Effect { f32 opacity{ 1 }, rotation{ 0 }; Vec2 scale{ 1, 1 }, offset{ 0, 0 }; u32 tint{ 0xFFFFFFFFu }; };

        // What survives when the nodes are made again because a list has more rows.
        struct Live
        {
            bool checked{ false }, settled{ false };
            f32 number{ 0 }, shown{ 0 }, late{ 0 }, wait{ 0 }, scroll{ 0 };
            i32 choice{ 0 };
            f32 turn{ 0 }, tilt{ 0 };  // T26.9: of a thing: by itself and by the player
            Vec2 mapMove{};            // T26.15: m, from what the map follows
            f32 mapZoom{ 1 };
        };

        struct Node
        {
            const Widget* w{ nullptr };
            Kind kind{ Kind::Panel };
            u32 id{ 0 }, row{ kNoRow }, parent{ kNone }, end{ 0 };  // end: the first node behind its children
            Style style;
            // decided when it is made
            f32 lowest{ 0 }, highest{ 1 }, step{ 0 }, labelWidth{ 0.45f }, delay{ 0.35f }, height{ 0 }, farthest{ 0 };
            i32 decimals{ -1 };
            u32 columns{ 1 };
            enum class Align : u8 { Start, Middle, End } align{ Align::Start };
            enum class From : u8 { Left, Right, Top, Bottom } from{ From::Left };
            bool wrap{ false }, shorten{ false }, showText{ false }, clips{ false }, arrow{ true }, hideBehind{ false }, hideOutside{ false };
            std::vector<std::string> options;
            std::string format, suffix;
            u64 texture{ 0 };
            std::array<f32, 4> nine{};
            std::string thing, material, thingPath;  // T26.9; thing: also the picture a binding asked for
            f32 turn{ 0 }, tilt{ 10 }, zoom{ 1 }, light{ 1 }, turnSpeed{ 0 };
            bool drags{ true };
            // T26.15: a map
            struct Mark { ecs::EntityId of{ ecs::kNullEntity }; Vec2 at{}; bool rim{ false }; };
            std::string follow, kinds;
            f32 metres{ 0 }, nearest{ 40 };
            bool turnsWithView{ false }, showsPlayers{ true }, showsMarks{ true }, names{ false };
            u32 unseen{ 0xFF000000u };
            ecs::EntityId map{ ecs::kNullEntity };
            DVec3 middle{};
            f32 across{ 0 }, mapAngle{ 0 };  // m; radians
            std::vector<Mark> marks;
            u32 under{ kNone };              // of marks
            RowList sample;        // of a list
            u64 rowsSeen{ 0 };
            // what bindings and the player change
            Live live;
            bool visible{ true }, enabled{ true }, selected{ false };
            f32 opacity{ 1 };
            Vec2 shift{};
            std::string text;
            u32 tint{ 0xFFFFFFFFu };
            // the layout
            bool measured{ false }, freshText{ true };
            f32 wantedFor{ -1 };
            Vec2 wanted{};
            ui::Rect rect{};       // before its transform
            f32 content{ 0 }, textWidth{ -1 };  // height of what a scroll holds; the width the lines are for
            std::vector<std::pair<u32, u32>> lines;
            // this frame
            bool shown{ true }, active{ true }, moved{ false }, atEdge{ false }, blocked{ false };
            f32 alpha{ 1 }, markerAlpha{ 1 }, distance{ 0 };
            Vec2 edgeWay{};
            f64 lookAgain{ 0 };
            ecs::EntityId target{ ecs::kNullEntity };
            Effect effect;
            Affine world;
            ui::Rect clip{};       // for itself and its children, on the screen
        };

        std::function<std::optional<std::string>(const std::string&)> read;
        Host* host{ nullptr };
        Document doc;
        std::vector<std::map<std::string, Style, std::less<>>> styles;  // one per file; Widget::styles says which
        std::vector<Node> nodes;
        std::vector<Source> sources;
        std::vector<Binding> bindings;
        std::vector<BindingInfo> infos;
        std::vector<std::string> errors;
        usize fileErrors{ 0 };  // the first ones, that are not told again when the nodes are made again
        std::unordered_map<std::string, std::shared_ptr<const script::Expression::Code>> compiled;
        std::map<std::string, Track, std::less<>> tracks;
        std::vector<Playing> playing;
        game::Facts parameters;
        usize widgetCount{ 0 };

        f32 width{ 0 }, height{ 0 }, scale{ 1 };
        Vec2 origin{};
        Fonts* fonts{ nullptr };
        enum class Phase : u8 { Open, Closing, Over } phase{ Phase::Over };
        bool dirty{ true }, remake{ false }, tellOpened{ false };
        f64 clock{ 0 };

        // input, by index of the nodes
        u32 focus{ kNone }, hovered{ kNone }, pressed{ kNone }, dragged{ kNone };  // dragged: a scroll by its bar
        f32 dragFrom{ 0 };
        bool byKeys{ false }, enterHeld{ true }, backHeld{ true };
        i32 heldWay{ -1 };
        f32 repeat{ 0 };
        Vec2 mouse{ -1e9f, -1e9f };

        std::vector<Placed> placed;
        bool placedFresh{ false };
        Stats stats{};

        [[nodiscard]] f32 px(f32 reference) const { return reference * scale; }
        [[nodiscard]] u32 nodeOf(u32 id, u32 row) const
        {
            for (u32 i = 0; i < nodes.size(); ++i) if (nodes[i].id == id && (nodes[i].row == row || row == kNoRow)) return i;
            return kNone;
        }

        // ---- loading ---------------------------------------------------------------------
        // A path in a file is from the project's root ("Content/Interface/X.achstyle") or from the folder of the file.
        [[nodiscard]] std::string pathFrom(const std::string& file, const std::string& relative) const
        {
            const std::string r = cleanPath(relative);
            if (r.empty() || r.find("://") != std::string::npos || (r.size() > 1 && r[1] == ':')) return r;
            const std::string beside = file.empty() ? r : (std::filesystem::path(file).parent_path() / r).lexically_normal().generic_string();
            return r.starts_with("Content/") || (read && !read(beside) && read(r)) ? r : beside;
        }

        u32 addStyles(const Document& d)
        {
            std::map<std::string, Style, std::less<>> all;
            if (!d.styleSheet.empty())
            {
                const std::string path = pathFrom(d.path, d.styleSheet);
                if (const std::optional<std::string> text = read ? read(path) : std::nullopt)
                {
                    StyleSheet sheet = StyleSheet::parse(*text, path);
                    for (std::string& e : sheet.errors) errors.push_back(std::move(e));
                    all = std::move(sheet.styles);
                }
                else errors.push_back(std::format("{}: cannot read the style sheet '{}'", d.path, path));
            }
            for (const auto& [name, s] : d.styles) all[name] = s;
            styles.push_back(std::move(all));
            return static_cast<u32>(styles.size() - 1);
        }

        // "$name" in the texts of a nested file; a text that is nothing else gets the value itself.
        static JsonValue filledIn(const JsonValue& j, const JsonValue::Object& values)
        {
            if (j.isObject())
            {
                JsonValue::Object o;
                for (const auto& [k, v] : j.asObject()) o.emplace(k, filledIn(v, values));
                return JsonValue(std::move(o));
            }
            if (j.isArray())
            {
                JsonValue::Array a;
                for (const JsonValue& v : j.asArray()) a.push_back(filledIn(v, values));
                return JsonValue(std::move(a));
            }
            if (!j.isString() || j.asString().find('$') == std::string::npos) return j;
            const std::string& s = j.asString();
            std::string out;
            for (usize i = 0; i < s.size();)
            {
                usize e = i + 1;
                if (s[i] == '$') while (e < s.size() && (std::isalnum(static_cast<u8>(s[e])) || s[e] == '_')) ++e;
                const auto it = s[i] == '$' ? values.find(std::string_view(s).substr(i + 1, e - i - 1)) : values.end();
                if (it == values.end()) { out.append(s, i, e - i); i = e; continue; }
                if (i == 0 && e == s.size()) return it->second;
                if (it->second.isString()) out += it->second.asString();
                else if (it->second.isNumber()) writeNumber(out, it->second.asNumber(), -1);
                else if (it->second.isBool()) out += it->second.asBool() ? "true" : "false";
                i = e;
            }
            return JsonValue(std::move(out));
        }

        void expand(Widget& w, const std::string& file, u32 table, std::vector<std::string>& open)
        {
            ++widgetCount;
            w.styles = table;
            for (Widget& c : w.children) expand(c, file, table, open);
            if (w.kind != Kind::Nested) return;
            w.children.clear();
            const auto fault = [&](const std::string& what) {
                errors.push_back(std::format("{}: widget '{}': {}", file, w.name, what));
                Widget note{};
                note.kind = Kind::Text;
                note.name = "Fault";
                note.raw  = JsonValue::Object{ { "text", JsonValue(w.name + ": " + what) }, { "textColor", JsonValue("#ff70c0") } };
                note.styles = table;
                w.children.push_back(std::move(note));
            };
            const std::string name = w.fieldText("file");
            if (name.empty()) { fault("no file is chosen"); return; }
            const std::string path = pathFrom(file, name);
            if (std::find(open.begin(), open.end(), path) != open.end()) { fault(std::format("'{}' contains itself, a cycle", path)); return; }
            if (open.size() >= 16) { fault("too many files in each other"); return; }
            if (widgetCount >= kMaxWidgets) { fault(std::format("more than {} widgets", kMaxWidgets)); return; }
            const std::optional<std::string> text = read ? read(path) : std::nullopt;
            if (!text) { fault(std::format("cannot read '{}'", path)); return; }
            std::string error;
            Document inner = Document::parse(*text, path, &error);
            if (!inner.raw.isObject()) { fault(error); return; }
            if (const JsonValue& given = w.raw["parameters"]; given.isObject() || inner.raw["parameters"].isObject())
            {
                JsonValue::Object values = inner.raw["parameters"].asObject();  // what they are when nobody gives them
                for (const auto& [k, v] : given.asObject()) values[k] = v;
                JsonValue::Object o = inner.raw.asObject();
                o["root"] = filledIn(inner.raw["root"], values);
                inner = Document::parse(json::write(JsonValue(std::move(o))), path);
            }
            for (std::string& e : inner.errors) errors.push_back(std::move(e));
            open.push_back(path);
            expand(inner.root, path, addStyles(inner), open);
            open.pop_back();
            w.children.push_back(std::move(inner.root));
        }

        void readTracks()
        {
            tracks.clear();
            const auto pair = [](const JsonValue& j, Vec2& out, f32 lo, f32 hi) {
                if (j.isArray() && j.size() >= 2) out = { std::clamp(j[usize(0)].asFloat(out.x), lo, hi), std::clamp(j[usize(1)].asFloat(out.y), lo, hi) };
            };
            for (const auto& [name, j] : doc.raw["animations"].asObject())
            {
                Track t{};
                t.time = std::clamp(j["time"].asFloat(0.2f), 0.0f, 60.0f);
                const std::string& ease = j["ease"].asString();
                t.ease = ease == "in" ? Track::Ease::In : ease == "inOut" ? Track::Ease::InOut : ease == "linear" ? Track::Ease::Linear : ease == "back" ? Track::Ease::Back : Track::Ease::Out;
                pair(j["opacity"], t.opacity, 0, 1);
                pair(j["scale"], t.scale, -100, 100);
                pair(j["rotation"], t.rotation, -36000, 36000);
                for (usize i = 0; i < 2; ++i) pair(j["offset"][i], t.offset[i], -100000, 100000);
                for (usize i = 0; i < 2; ++i) t.tint[i] = parseColor(j["tint"][i], 0xFFFFFFFFu);
                t.target = j["widget"].asString();
                t.hold   = j["hold"].asBool(false);
                tracks.emplace(name, std::move(t));
            }
        }

        // ---- nodes -----------------------------------------------------------------------
        [[nodiscard]] Style styleFor(const Widget& w)
        {
            const auto& table = styles[(std::min)(static_cast<usize>(w.styles), styles.size() - 1)];
            const Style* found = nullptr;
            if (!w.style.empty())
            {
                if (const auto it = table.find(w.style); it != table.end()) found = &it->second;
                else errors.push_back(std::format("widget '{}': there is no style '{}'", w.name, w.style));
            }
            if (!found)  // the style of its kind: "button" or "Button"
            {
                const std::string_view kind = kindName(w.kind);
                for (const auto& [name, s] : table) if (std::equal(name.begin(), name.end(), kind.begin(), kind.end(), [](char a, char b) { return std::tolower(static_cast<u8>(a)) == b; })) found = &s;
            }
            Style s = plainStyle(w.kind);
            if (found) s.read(found->name, found->raw);
            s.raw = {};
            s.override(w.raw);
            return s;
        }

        [[nodiscard]] const RowList* rowsOf(const Node& n) const
        {
            if (host) if (const auto it = host->lists.find(n.w->fieldText("list")); it != host->lists.end()) return &it->second;
            return &n.sample;
        }

        std::string letters;       // T25.10: that the fonts have to have
        u32 language{ 0 };         // game::texts().revision() of what is shown
        // In the language of the player.
        [[nodiscard]] std::string shown(std::string_view text)
        {
            std::string s(game::texts().get(text));
            for (const char c : s) if (static_cast<u8>(c) >= 0x80) { letters += s; break; }
            return s;
        }

        void addNode(const Widget& w, u32 parent, u32 row, bool inList)
        {
            if (nodes.size() >= kMaxWidgets) return;
            const u32 at = static_cast<u32>(nodes.size());
            Node& n = nodes.emplace_back();
            n.w = &w; n.kind = w.kind; n.id = w.id; n.row = row; n.parent = parent;
            n.style = styleFor(w);
            n.text = shown(w.fieldText("text", w.fieldText("label")));
            const bool bar = w.kind == Kind::Bar;
            n.lowest = w.fieldNumber("min", 0);
            n.highest = w.fieldNumber("max", bar ? 100.0f : 1.0f);
            n.step = (std::max)(0.0f, w.fieldNumber("step", 0));
            n.labelWidth = std::clamp(w.fieldNumber("labelWidth", 0.45f), 0.0f, 0.95f);
            n.delay = std::clamp(w.fieldNumber("delayed", 0.35f), 0.0f, 10.0f);
            n.height = w.fieldNumber("height", 0);
            n.farthest = w.fieldNumber("farthest", 0);
            n.decimals = w.field("decimals").asInt(-1);
            n.columns = static_cast<u32>(std::clamp(w.field("columns").asInt(w.kind == Kind::Grid ? 2 : 1), 1, 64));
            const std::string align = w.fieldText("align");
            n.align = align == "center" || align == "middle" ? Node::Align::Middle : (align == "right" || align == "bottom" || align == "end" ? Node::Align::End : Node::Align::Start);
            const std::string from = w.fieldText("fillFrom");
            n.from = from == "right" ? Node::From::Right : from == "top" ? Node::From::Top : from == "bottom" ? Node::From::Bottom : Node::From::Left;
            n.wrap = w.field("wrap").asBool(false);
            n.shorten = w.field("shorten").asBool(false);
            n.showText = w.field("showText").asBool(w.kind == Kind::Slider);
            n.clips = w.field("clip").asBool(w.kind == Kind::Scroll || w.kind == Kind::List);
            n.arrow = w.field("arrow").asBool(true);
            n.hideBehind = w.field("hideBehindWalls").asBool(false);
            n.hideOutside = w.field("hideOutside").asBool(false);
            n.format = shown(w.fieldText("format"));
            n.suffix = shown(w.fieldText("suffix"));
            const auto from_ = host ? host->choices.find(w.fieldText("optionsFrom")) : decltype(host->choices.begin()){};
            if (host && from_ != host->choices.end()) for (const std::string& o : from_->second) { n.options.push_back(o); letters += o; }
            else for (const JsonValue& o : w.field("options").asArray()) n.options.push_back(shown(o.asString()));
            for (usize i = 0; i < 4; ++i) n.nine[i] = std::clamp(w.field("nineSlice")[i].asFloat(), 0.0f, 10000.0f);
            n.live.checked = w.field("checked").asBool(false);
            n.live.choice = w.field("index").asInt(0);
            n.live.number = w.fieldNumber("value", bar ? n.highest : 0);
            n.visible = w.visible; n.enabled = w.enabled; n.opacity = w.opacity;
            n.tint = parseColor(w.field("tint"), 0xFFFFFFFFu);
            if (w.kind == Kind::Image)
            {
                const std::string path = w.fieldText("texture");
                if (!path.empty() && host && host->assets) n.texture = host->assets->resolve(pathFrom(doc.path, path), reflect::AssetKind::Texture);
                if (!path.empty() && !(host && host->assets && n.texture && host->assets->texture(n.texture)))
                {
                    n.texture = 0;
                    errors.push_back(std::format("widget '{}': cannot read the texture '{}'", w.name, path));
                }
                // What the scene shows decides what is streamed; an interface has to ask by itself.
                else if (n.texture) if (const u32 slot = host->assets->texture(n.texture)->streamSlot; slot != kInvalidIndex) host->assets->streamer().pinMip(slot, 0);
            }
            if (w.kind == Kind::Thing)
            {
                n.thing     = thingPath(w.fieldText("thing"));
                n.material  = thingPath(w.fieldText("material"));
                n.turn      = w.fieldNumber("turn", 0.0f);
                n.tilt      = w.fieldNumber("tilt", 10.0f);
                n.zoom      = w.fieldNumber("zoom", 1.0f);
                n.light     = w.fieldNumber("light", 1.0f);
                n.turnSpeed = w.fieldNumber("turnSpeed", 0.0f);
                n.drags     = w.field("drag").asBool(true);
                n.thingPath = std::format("live://thing/{}/{}/{}", doc.path, w.id, n.row == kNoRow ? 0u : n.row + 1);
            }
            if (w.kind == Kind::Map)
            {
                n.follow  = w.fieldText("follow");
                n.kinds   = w.fieldText("kinds");
                n.metres  = (std::max)(w.fieldNumber("metres", 0.0f), 0.0f);
                n.nearest = std::clamp(w.fieldNumber("nearest", 40.0f), 1.0f, 1e6f);
                n.zoom    = w.fieldNumber("zoom", 1.0f);
                n.drags   = w.field("drag").asBool(false);
                n.names   = w.field("names").asBool(false);
                n.turnsWithView = w.field("turns").asBool(false);
                n.showsPlayers  = w.field("players").asBool(true);
                n.showsMarks    = w.field("marks").asBool(true);
                n.unseen  = parseColor(w.field("unseen"), ui::rgba(18, 20, 24, 255));
            }
            if (w.kind == Kind::List)
            {
                for (const JsonValue& r : w.field("sample").asArray())
                {
                    Row line;
                    for (const auto& [k, v] : r.asObject()) line.values.push_back({ k, fromJson(v) });
                    n.sample.rows.push_back(std::move(line));
                }
                if (inList) errors.push_back(std::format("widget '{}': a list in a list stays empty", w.name));
                else
                {
                    const RowList* rows = rowsOf(n);
                    n.rowsSeen = rows->rows.size();
                    const u32 count = static_cast<u32>((std::min)(rows->rows.size(), kMaxRows));
                    if (rows->rows.size() > kMaxRows) errors.push_back(std::format("widget '{}': only the first {} of {} rows are shown", w.name, kMaxRows, rows->rows.size()));
                    for (u32 r = 0; r < count; ++r) for (const Widget& c : w.children) addNode(c, at, r, true);
                }
            }
            else for (const Widget& c : w.children) addNode(c, at, row, inList);
            nodes[at].end = static_cast<u32>(nodes.size());
        }

        void makeNodes()
        {
            std::unordered_map<u64, Live> before;
            const auto key = [](u32 id, u32 row) { return (static_cast<u64>(row) << 32) | id; };
            u64 focused = focus == kNone ? ~0ull : key(nodes[focus].id, nodes[focus].row);
            std::vector<std::pair<u64, usize>> moving;
            for (usize i = 0; i < playing.size(); ++i) moving.push_back({ key(nodes[playing[i].node].id, nodes[playing[i].node].row), i });
            const ui::Rect focusRect = focus == kNone ? ui::Rect{} : nodes[focus].rect;
            for (const Node& n : nodes) before.emplace(key(n.id, n.row), n.live);
            errors.resize(fileErrors);
            nodes.clear();
            if (!doc.raw.isObject()) return;
            addNode(doc.root, kNone, kNoRow, false);
            if (nodes.size() >= kMaxWidgets) errors.push_back(std::format("{}: more than {} widgets, the others are missing", doc.path, kMaxWidgets));
            focus = hovered = pressed = dragged = turned = kNone;
            std::vector<bool> found(playing.size(), false);
            for (u32 i = 0; i < nodes.size(); ++i)
            {
                const u64 k = key(nodes[i].id, nodes[i].row);
                if (const auto it = before.find(k); it != before.end()) nodes[i].live = it->second;
                if (k == focused) focus = i;
                for (const auto& [was, p] : moving) if (was == k) { playing[p].node = i; found[p] = true; }
            }
            for (usize p = playing.size(); p-- > 0;) if (!found[p]) playing.erase(playing.begin() + static_cast<std::ptrdiff_t>(p));
            if (focused != ~0ull && focus == kNone) lostAt = focusRect;  // its row is gone: the nearest one gets it
            compileBindings();
            dirty = true;
            remake = false;
            placedFresh = false;
        }
        std::optional<ui::Rect> lostAt;

        // ---- bindings --------------------------------------------------------------------
        [[nodiscard]] static std::optional<Source> readSource(const std::string& text, std::string& why)
        {
            using K = Source::Kind;
            Source s{};
            const auto rest = [&](std::string_view prefix, K kind) {
                if (!text.starts_with(prefix)) return false;
                s.kind = kind;
                s.name = text.substr(prefix.size());
                return true;
            };
            if (text == "fps") { s.kind = K::Fps; return s; }
            if (text == "time") { s.kind = K::Time; return s; }
            if (text == "title") { s.kind = K::Title; return s; }
            if (text == "marker.distance") { s.kind = K::Distance; return s; }
            if (rest("fact.", K::Fact) || rest("setting.", K::Setting) || rest("param.", K::Parameter) || rest("row.", K::Row) || rest("key.", K::Key))
            {
                if (s.name.empty()) { why = std::format("'{}' needs a name", text); return std::nullopt; }
                return s;
            }
            const usize dot = text.find('.');
            if (dot == std::string::npos || dot == 0 || dot + 1 >= text.size())
            {
                why = std::format("'{}' is none of fps, time, title, fact.name, setting.name, param.name, row.name, key.Action, Entity.value; an expression begins with =", text);
                return std::nullopt;
            }
            s.kind = K::Entity;
            s.entityName = text.substr(0, dot);
            s.name = text.substr(dot + 1);
            if (s.name.ends_with(".max")) { s.maximum = true; s.name.resize(s.name.size() - 4); }
            return s;
        }

        // The names in an expression that are sources get a variable each.
        [[nodiscard]] static std::string takeSources(std::string_view text, std::vector<std::string>& names)
        {
            std::string out;
            const auto letter = [](char c) { return std::isalpha(static_cast<u8>(c)) || c == '_'; };
            const auto part = [&](char c) { return letter(c) || std::isdigit(static_cast<u8>(c)); };
            for (usize i = 0; i < text.size();)
            {
                if (text[i] == '"')
                {
                    usize e = i + 1;
                    while (e < text.size() && text[e] != '"') e += text[e] == '\\' ? 2 : 1;
                    e = (std::min)(e + 1, text.size());
                    out += text.substr(i, e - i);
                    i = e;
                    continue;
                }
                if (std::isdigit(static_cast<u8>(text[i]))) { while (i < text.size() && (part(text[i]) || text[i] == '.')) out += text[i++]; continue; }
                if (!letter(text[i])) { out += text[i++]; continue; }
                usize e = i, lastDot = 0;
                while (e < text.size() && (part(text[e]) || (text[e] == '.' && e + 1 < text.size() && letter(text[e + 1])))) { if (text[e] == '.') lastDot = e; ++e; }
                usize after = e;
                while (after < text.size() && text[after] == ' ') ++after;
                const bool called = after < text.size() && text[after] == '(';
                std::string name(text.substr(i, (called && lastDot ? lastDot : e) - i));
                const bool isSource = name.find('.') != std::string::npos || (!called && (name == "fps" || name == "time" || name == "title"));
                if ((called && !lastDot) || !isSource) { out += text.substr(i, e - i); i = e; continue; }
                usize k = static_cast<usize>(std::find(names.begin(), names.end(), name) - names.begin());
                if (k == names.size()) names.push_back(name);
                out += std::format("in{}", k);
                i += name.size();
            }
            return out;
        }

        [[nodiscard]] std::shared_ptr<const script::Expression::Code> compile(const std::string& text, usize inputs, std::string& why)
        {
            if (const auto it = compiled.find(text); it != compiled.end()) return it->second;
            std::vector<std::string> names;
            for (usize i = 0; i < inputs; ++i) names.push_back(std::format("in{}", i));
            auto code = script::Expression::compile(text, names, why);
            if (code) compiled.emplace(text, code);
            return code;
        }

        void compileBindings()
        {
            static constexpr std::pair<const char*, Target> kTargets[] = {
                { "text", Target::Text }, { "visible", Target::Visible }, { "value", Target::Value }, { "fill", Target::Value }, { "min", Target::Min }, { "max", Target::Max }, { "opacity", Target::Opacity },
                { "enabled", Target::Enabled }, { "checked", Target::Checked }, { "index", Target::Index }, { "color", Target::Color }, { "x", Target::X }, { "y", Target::Y }, { "selected", Target::Selected },
                { "thing", Target::Thing }, { "turn", Target::Turn }, { "zoom", Target::Zoom }, { "texture", Target::Texture } };
            sources.clear();
            bindings.clear();
            infos.clear();
            for (u32 i = 0; i < nodes.size(); ++i)
            {
                const Widget& w = *nodes[i].w;
                for (const auto& [target, text] : w.bindings)
                {
                    BindingInfo info{ w.id, w.name, target, text, true, {} };
                    Binding b{};
                    b.node = i;
                    b.info = static_cast<u32>(infos.size());
                    b.firstSource = static_cast<u32>(sources.size());
                    std::string why;
                    const auto t = std::find_if(std::begin(kTargets), std::end(kTargets), [&](const auto& k) { return target == k.first; });
                    if (t == std::end(kTargets)) why = std::format("nothing of a widget is called '{}'", target);
                    else
                    {
                        b.target = t->second;
                        std::vector<std::string> names;
                        if (text.starts_with("="))
                        {
                            const std::string inner = takeSources(std::string_view(text).substr(1), names);
                            if (names.size() > 16) why = "more than 16 values in one expression";
                            else if (const auto code = compile(inner, names.size(), why))
                            {
                                b.expression = std::make_unique<script::Expression>(code);
                                b.always = script::Expression::calls(*code);
                            }
                        }
                        else names.push_back(text);
                        for (const std::string& name : names)
                        {
                            if (!why.empty()) break;
                            if (auto s = readSource(name, why)) sources.push_back(std::move(*s));
                        }
                        b.count = static_cast<u16>(sources.size() - b.firstSource);
                        const auto k = b.count == 1 && !b.expression ? sources[b.firstSource].kind : Source::Kind::Fps;
                        b.twoWay = k == Source::Kind::Fact || k == Source::Kind::Setting || k == Source::Kind::Parameter;
                    }
                    if (!why.empty())
                    {
                        info.ok = false;
                        info.broken = true;
                        info.error = std::format("widget '{}', {}: {}", w.name, target, why);
                        sources.resize(b.firstSource);
                    }
                    else bindings.push_back(std::move(b));
                    infos.push_back(std::move(info));
                }
            }
            stats.bindings = static_cast<u32>(bindings.size());
        }

        void setFault(Binding& b, const std::string& why)
        {
            BindingInfo& info = infos[b.info];
            if (info.ok != why.empty()) info.ok = why.empty();
            else if (why.empty() || info.error.ends_with(why)) return;
            info.error = why.empty() ? std::string{} : std::format("widget '{}', {}: {}", info.widgetName, info.target, why);
        }

        [[nodiscard]] script::Expression::Around around() const { return { host ? host->scene : nullptr, host ? host->assets : nullptr, host ? host->entities : nullptr, seenInput, host ? host->time : clock }; }
        const platform::InputState* seenInput{ nullptr };

        // True when its value is another one than before.
        bool poll(Source& s, Binding& b)
        {
            const auto take = [&](Value v) { if (v == s.value && !b.fresh) return false; s.value = std::move(v); return true; };
            const auto from = [&](const game::Facts* store) {
                if (!store) return take({});
                if (s.revision == store->revision() && !b.fresh) return false;
                s.revision = store->revision();
                const game::FactValue* f = store->find(s.name);
                if (f && !b.fresh && sameAs(s.value, *f)) return false;
                return take(f ? toValue(*f) : Value{});
            };
            using K = Source::Kind;
            switch (s.kind)
            {
                case K::Fps: return take(Value(host ? std::round(host->fps) : 60.0f));
                case K::Time: return take(Value(host ? host->time : clock));
                case K::Title:
                    if (!b.fresh && s.value.isString() && host && s.value.string() == host->title) return false;
                    return take(Value(host ? host->title : std::string()));
                case K::Fact: return from(host ? host->facts : nullptr);
                case K::Setting: return from(host ? host->settings : nullptr);
                case K::Parameter: return from(&parameters);
                case K::Row:
                {
                    const Node& n = nodes[b.node];
                    if (n.row == kNoRow) { setFault(b, "only the template of a list has rows"); return false; }
                    if (s.name == "index") return take(Value(n.row + 1));
                    u32 l = n.parent;
                    while (l != kNone && nodes[l].kind != Kind::List) l = nodes[l].parent;
                    const RowList* rows = l != kNone ? rowsOf(nodes[l]) : nullptr;
                    if (!rows || n.row >= rows->rows.size() || (s.revision == rows->revision && !b.fresh)) return false;
                    s.revision = rows->revision;
                    const game::FactValue* f = rows->rows[n.row].find(s.name);
                    return take(f ? toValue(*f) : Value{});
                }
                case K::Key:
                {
                    const bool pad = seenInput && seenInput->usingPad;
                    if (!b.fresh && pad == s.wasPad && clock < s.again) return false;
                    s.wasPad = pad;
                    s.again = clock + 1.0;  // the player can have chosen another one
                    return take(Value(seenInput ? seenInput->actions().prompt(s.name, pad) : platform::InputMap::standard().prompt(s.name, pad)));
                }
                case K::Distance:
                {
                    u32 m = b.node;
                    while (m != kNone && nodes[m].kind != Kind::Marker) m = nodes[m].parent;
                    if (m == kNone) { setFault(b, "only a marker and what is in it has a distance"); return false; }
                    return take(Value(std::round(nodes[m].distance)));
                }
                case K::Entity: return take(readEntity(s, b));
            }
            return false;
        }

        Value readEntity(Source& s, Binding& b)
        {
            if (host && !host->pretend.empty())
            {
                const auto it = host->pretend.find(s.entityName + "." + s.name + (s.maximum ? ".max" : ""));
                if (it != host->pretend.end()) { setFault(b, {}); return toValue(it->second); }
            }
            world::Scene* scene = host ? host->scene : nullptr;
            if (!scene) { setFault(b, "there is no scene"); return {}; }
            const auto named = [&](ecs::EntityId e) { const auto* n = scene->isValid(e) ? scene->registry().tryGet<world::NameComponent>(e) : nullptr; return n != nullptr; };
            if (!named(s.entity))
            {
                if (!b.fresh && clock < s.again) return {};
                s.again = clock + 0.5;
                s.entity = findEntity(*scene, s.entityName);
                if (!scene->isValid(s.entity)) { setFault(b, std::format("there is no entity '{}'", s.entityName)); return {}; }
            }
            // Components move when others are made: never keep a pointer to one.
            if (world::AttributesComponent* a = world::attributesOf(*scene, s.entity))
            {
                if (a->run.attributes.empty()) (void)world::readAttributes(*a);
                for (const auto& x : a->run.attributes)
                {
                    if (x.name != s.name) continue;
                    setFault(b, {});
                    return Value(s.maximum ? x.most : world::attributeValue(*a, s.name));
                }
            }
            if (s.maximum) { setFault(b, std::format("'{}' has no attribute '{}'", s.entityName, s.name)); return {}; }
            // Anything else a script can read of an entity: its properties, its variables, the fields of its components.
            std::string why;
            if (!s.field)
            {
                if (!b.fresh && clock < s.again) return {};
                s.again = clock + 5.0;
                if (const auto code = compile("in0." + s.name, 1, why)) s.field = std::make_unique<script::Expression>(code);
                else { setFault(b, why); return {}; }
            }
            s.field->set(0, Value(s.entity));
            Value v;
            if (!s.field->evaluate(around(), v))
            {
                s.field.reset();
                s.again = clock + 5.0;
                setFault(b, std::format("'{}' has no '{}'", s.entityName, s.name));
                return {};
            }
            setFault(b, {});
            return v;
        }

        void runBindings()
        {
            for (Binding& b : bindings)
            {
                bool changed = b.fresh;
                for (u32 k = 0; k < b.count; ++k)
                {
                    Source& s = sources[b.firstSource + k];
                    if (!poll(s, b)) continue;
                    changed = true;
                    if (b.expression) b.expression->set(k, s.value);
                }
                b.fresh = false;
                if (!changed && !b.always) continue;
                if (!b.expression) { apply(b, sources[b.firstSource].value); continue; }
                Value v;
                ++stats.evaluated;
                if (!b.expression->evaluate(around(), v)) { setFault(b, b.expression->error()); b.always = false; continue; }  // once is enough until a value changes
                if (changed || !(v == b.last)) { b.last = v; apply(b, v); }
            }
        }

        [[nodiscard]] static f32 numberOf(const Value& v, f32 fallback)
        {
            const f64 n = v.isString() ? std::strtod(v.string().c_str(), nullptr) : v.toNumber(fallback);
            return std::isfinite(n) ? static_cast<f32>(std::clamp(n, -1e12, 1e12)) : fallback;
        }

        [[nodiscard]] std::string thingPath(const std::string& named) const { return named.empty() || named.starts_with("entity:") ? named : pathFrom(doc.path, named); }

        void apply(const Binding& b, const Value& v)
        {
            Node& n = nodes[b.node];
            const auto show = [&](bool on) { if (n.visible != on) { n.visible = on; dirty = true; } };
            if (v.isNil())  // what it shows without a value is what the file says
            {
                if (b.target == Target::Visible) show(false);
                else if (b.target == Target::Selected) n.selected = false;
                return;
            }
            switch (b.target)
            {
                case Target::Text:
                {
                    scratch.clear();
                    if (v.isNumber()) writeNumber(scratch, v.number(), n.decimals);
                    else if (v.kind() == ValueKind::Bool) scratch = game::texts().get(v.boolean() ? "yes" : "no");
                    else if (v.isString()) scratch = game::texts().get(v.string());
                    else scratch = v.toString();
                    if (const usize at = n.format.find("{}"); at != std::string::npos) { scratch.insert(0, n.format, 0, at); scratch.append(n.format, at + 2); }
                    if (scratch == n.text) break;
                    n.text = scratch;
                    for (const char c : scratch) if (static_cast<u8>(c) >= 0x80) { letters += scratch; break; }
                    n.freshText = true;
                    if (n.measured) dirty = true;
                    break;
                }
                case Target::Visible: show(v.truthy()); break;
                case Target::Value: n.live.number = numberOf(v, n.live.number); break;
                case Target::Min: n.lowest = numberOf(v, n.lowest); break;
                case Target::Max: n.highest = numberOf(v, n.highest); break;
                case Target::Opacity: n.opacity = std::clamp(numberOf(v, 1), 0.0f, 1.0f); break;
                case Target::Enabled: n.enabled = v.truthy(); break;
                case Target::Checked: n.live.checked = v.truthy(); break;
                case Target::Index: n.live.choice = static_cast<i32>(numberOf(v, 0)); break;
                case Target::Color: n.tint = v.isString() ? parseColor(JsonValue(v.string()), n.tint) : n.tint; break;
                case Target::X: n.shift.x = numberOf(v, 0); break;
                case Target::Y: n.shift.y = numberOf(v, 0); break;
                case Target::Selected: n.selected = v.truthy(); break;
                case Target::Thing: n.thing = v.isString() ? thingPath(v.string()) : std::string(); break;
                case Target::Turn: n.turn = numberOf(v, 0); break;
                case Target::Zoom: n.zoom = numberOf(v, 1); break;
                case Target::Texture:
                    if (n.kind != Kind::Image || !v.isString() || n.thing == v.string()) break;
                    n.thing = v.string();
                    n.texture = !n.thing.empty() && host && host->assets ? host->assets->resolve(pathFrom(doc.path, n.thing), reflect::AssetKind::Texture) : 0;
                    if (n.texture) if (const content::TextureAsset* t = host->assets->texture(n.texture); t && t->streamSlot != kInvalidIndex) host->assets->streamer().pinMip(t->streamSlot, 0);
                    dirty = true;
                    break;
            }
        }
        std::string scratch;

        // ---- layout ----------------------------------------------------------------------
        [[nodiscard]] Fonts::Sized fontOf(const Node& n) const { return fonts->at(std::round(px(n.style.fontSize * textScale()))); }
        [[nodiscard]] f32 textScale() const { return host ? host->textScale * (doc.subtitle ? host->subtitleScale : 1.0f) : 1.0f; }
        f32 textScaleSeen{ 1.0f };
        [[nodiscard]] Vec2 padding(const Node& n) const { const auto& p = n.style.padding; return { px(p[0] + p[2]), px(p[1] + p[3]) }; }
        [[nodiscard]] static Vec2 span(const Widget& w) { return { w.anchorsMax.x - w.anchorsMin.x, w.anchorsMax.y - w.anchorsMin.y }; }
        template <typename F> void children(const Node& n, F&& f) { for (u32 c = static_cast<u32>(&n - nodes.data()) + 1; c < n.end; c = nodes[c].end) if (nodes[c].visible) f(nodes[c]); }

        // How large it would like to be when this much width is there; its own size where it has one.
        Vec2 wanted(Node& n, f32 available)
        {
            n.measured = true;
            const Vec2 own{ px(n.w->size.x), px(n.w->size.y) };
            if (own.x > 0 && own.y > 0) return own;
            if (own.x > 0) available = own.x;
            if (n.wantedFor == available) return n.wanted;
            const Vec2 pad = padding(n);
            const f32 inside = (std::max)(0.0f, available - pad.x), gap = px(n.style.spacing);
            const Fonts::Sized f = fontOf(n);
            const f32 line = f.lineHeight();
            const auto textWidth = [&] { return n.text.empty() ? 0.0f : std::ceil(f.measure(n.text)); };
            Vec2 size{};
            u32 count = 0;
            switch (n.kind)
            {
                case Kind::Text:
                    if (n.wrap || n.text.find('\n') != std::string::npos)
                    {
                        breakLines(f, n.text, n.wrap ? inside + 0.5f : 1e9f, n.lines);
                        n.textWidth = -1;
                        for (const auto& [at, length] : n.lines) size.x = (std::max)(size.x, std::ceil(f.measure(std::string_view(n.text).substr(at, length))));
                        size.y = line * static_cast<f32>(n.lines.size());
                    }
                    else size = { textWidth(), line };
                    break;
                case Kind::CheckBox: size = { line + px(8) + textWidth(), line }; break;
                case Kind::Slider: case Kind::Choice:
                {
                    f32 most = px(160);
                    for (const std::string& o : n.options) most = (std::max)(most, f.measure(o) + line * 2.5f);
                    size = { n.text.empty() ? most : (std::max)(most / (1.0f - n.labelWidth), (textWidth() + px(12)) / (std::max)(n.labelWidth, 0.05f)), line * 1.25f };
                    break;
                }
                case Kind::Bar: size = { px(200), px(18) }; break;
                case Kind::Image:
                {
                    const content::TextureAsset* t = n.texture ? host->assets->texture(n.texture) : nullptr;
                    size = t && t->width > 0 ? Vec2{ px(static_cast<f32>(t->width)), px(static_cast<f32>(t->height)) } : Vec2{ px(64), px(64) };
                    break;
                }
                case Kind::Spacer: size = { px(8), px(8) }; break;
                case Kind::Row:
                    children(n, [&](Node& c) { const Vec2 s = wanted(c, inside); size.x += s.x + (count++ ? gap : 0.0f); size.y = (std::max)(size.y, s.y); });
                    break;
                case Kind::Column: case Kind::Scroll:
                    children(n, [&](Node& c) { const Vec2 s = wanted(c, inside); size.y += s.y + (count++ ? gap : 0.0f); size.x = (std::max)(size.x, s.x); });
                    break;
                case Kind::Grid: case Kind::List:
                {
                    const f32 columns = static_cast<f32>(n.columns), cell = (std::max)(0.0f, inside - gap * (columns - 1)) / columns;
                    f32 rowHeight = 0, widest = 0;
                    children(n, [&](Node& c) {
                        const Vec2 s = wanted(c, cell);
                        widest = (std::max)(widest, s.x);
                        if (count % n.columns == 0) { size.y += rowHeight + (count ? gap : 0.0f); rowHeight = 0; }
                        rowHeight = (std::max)(rowHeight, s.y);
                        ++count;
                    });
                    size.y += rowHeight;
                    size.x = widest * columns + gap * (columns - 1);
                    break;
                }
                default:  // children at places of their own
                {
                    if (n.kind == Kind::Button) size = { textWidth(), line };
                    children(n, [&](Node& c) {
                        const Vec2 s = wanted(c, inside), a = span(*c.w);
                        const auto& o = c.w->offsets;
                        const bool free = n.kind != Kind::Overlay;
                        size.x = (std::max)(size.x, s.x + (free ? px(a.x > 0 ? o[0] - o[2] : std::abs(o[0])) : 0.0f));
                        size.y = (std::max)(size.y, s.y + (free ? px(a.y > 0 ? o[1] - o[3] : std::abs(o[1])) : 0.0f));
                    });
                    break;
                }
            }
            size = { size.x + pad.x, size.y + pad.y };
            if (own.x > 0) size.x = own.x;
            if (own.y > 0) size.y = own.y;
            n.wantedFor = available;
            return n.wanted = size;
        }

        // One side of a widget with a place of its own: its size, or between its anchors, or as large as its content.
        [[nodiscard]] static f32 freeSize(f32 own, f32 anchors, f32 between, f32 content) { return own > 0 ? own : (anchors > 0 || between > 0 ? (std::max)(0.0f, between) : content); }

        void arrange(Node& n, const ui::Rect& r)
        {
            const auto ok = [](f32 v) { return std::isfinite(v) ? std::clamp(v, -1e7f, 1e7f) : 0.0f; };
            n.rect = { ok(r.x), ok(r.y), (std::max)(0.0f, ok(r.w)), (std::max)(0.0f, ok(r.h)) };
            if (n.end == static_cast<u32>(&n - nodes.data()) + 1) return;
            const auto& p = n.style.padding;
            ui::Rect in{ n.rect.x + px(p[0]), n.rect.y + px(p[1]), (std::max)(0.0f, n.rect.w - px(p[0] + p[2])), (std::max)(0.0f, n.rect.h - px(p[1] + p[3])) };
            const f32 gap = px(n.style.spacing);
            const f32 before = n.align == Node::Align::Middle ? 0.5f : (n.align == Node::Align::End ? 1.0f : 0.0f);
            switch (n.kind)
            {
                case Kind::Row: case Kind::Column: case Kind::Scroll: case Kind::List: case Kind::Grid:
                {
                    if (n.kind == Kind::Scroll || n.kind == Kind::List)
                    {
                        // Room for the bar only when it is needed.
                        n.content = contentHeight(n, in.w, gap);
                        if (n.content > in.h + 0.5f) { in.w = (std::max)(0.0f, in.w - px(14)); n.content = contentHeight(n, in.w, gap); }
                        n.live.scroll = std::clamp(n.live.scroll, 0.0f, (std::max)(0.0f, n.content - in.h));
                        in.y -= std::round(n.live.scroll);
                    }
                    if (n.kind == Kind::Grid || n.kind == Kind::List)
                    {
                        const f32 columns = static_cast<f32>(n.columns), cell = (std::max)(0.0f, in.w - gap * (columns - 1)) / columns;
                        f32 y = in.y;
                        for (u32 c = static_cast<u32>(&n - nodes.data()) + 1; c < n.end;)
                        {
                            u32 line[64], count = 0;
                            f32 tall = 0;
                            for (; c < n.end && count < n.columns; c = nodes[c].end)
                                if (nodes[c].visible) { line[count++] = c; tall = (std::max)(tall, wanted(nodes[c], cell).y); }
                            for (u32 k = 0; k < count; ++k)
                            {
                                Node& child = nodes[line[k]];
                                const f32 x = in.x + static_cast<f32>(k) * (cell + gap), w = child.w->size.x > 0 ? px(child.w->size.x) : cell, h = child.w->size.y > 0 ? px(child.w->size.y) : tall;
                                arrange(child, { x + (cell - w) * child.w->anchorsMin.x, y + (tall - h) * child.w->anchorsMin.y, w, h });
                            }
                            if (count) y += tall + gap;
                        }
                        return;
                    }
                    // Along the way: own size, or a share of what is left (anchors apart), or the content. Across: the same, placed by the first anchor.
                    const bool row = n.kind == Kind::Row, endless = n.kind == Kind::Scroll;
                    const f32 length = row ? in.w : in.h, breadth = row ? in.h : in.w;
                    const auto along = [&](Vec2 v) { return row ? v.x : v.y; };
                    const auto across = [&](Vec2 v) { return row ? v.y : v.x; };
                    f32 used = 0, shares = 0;
                    u32 count = 0;
                    const auto breadthOf = [&](Node& c, f32 content) { return across(c.w->size) > 0 ? px(across(c.w->size)) : (across(span(*c.w)) > 0 ? across(span(*c.w)) * breadth : (std::min)(content, breadth)); };
                    const auto fills = [&](const Node& c) { return !endless && along(c.w->size) <= 0 && along(span(*c.w)) > 0; };
                    const auto lengthOf = [&](Node& c) { return along(c.w->size) > 0 ? px(along(c.w->size)) : along(wanted(c, row ? in.w : breadthOf(c, wanted(c, in.w).x))); };
                    children(n, [&](Node& c) {
                        used += count++ ? gap : 0.0f;
                        if (fills(c)) shares += along(span(*c.w));
                        else used += lengthOf(c);
                    });
                    const f32 left = (std::max)(0.0f, length - used);
                    f32 at = (row ? in.x : in.y) + (shares > 0 || endless ? 0.0f : left * before);
                    children(n, [&](Node& c) {
                        const f32 l = fills(c) ? left * along(span(*c.w)) / shares : lengthOf(c);
                        const f32 b = breadthOf(c, across(wanted(c, row ? l : in.w)));
                        const f32 side = (row ? in.y : in.x) + (breadth - b) * across(c.w->anchorsMin);
                        arrange(c, row ? ui::Rect{ at, side, l, b } : ui::Rect{ side, at, b, l });
                        at += l + gap;
                    });
                    return;
                }
                case Kind::Overlay:
                    children(n, [&](Node& c) {
                        const Vec2 a = span(*c.w), own = c.w->size;
                        const Vec2 s = (own.x > 0 || a.x > 0) && (own.y > 0 || a.y > 0) ? Vec2{} : wanted(c, in.w);
                        const f32 w = own.x > 0 ? px(own.x) : (a.x > 0 ? a.x * in.w : s.x), h = own.y > 0 ? px(own.y) : (a.y > 0 ? a.y * in.h : s.y);
                        arrange(c, { in.x + (a.x > 0 && own.x <= 0 ? c.w->anchorsMin.x * in.w : (in.w - w) * c.w->anchorsMin.x), in.y + (a.y > 0 && own.y <= 0 ? c.w->anchorsMin.y * in.h : (in.h - h) * c.w->anchorsMin.y), w, h });
                    });
                    return;
                default:
                    children(n, [&](Node& c) {
                        const Widget& w = *c.w;
                        const Vec2 a = span(w);
                        const f32 bx = a.x * in.w + px(w.offsets[2] - w.offsets[0]), by = a.y * in.h + px(w.offsets[3] - w.offsets[1]);
                        const bool needs = (w.size.x <= 0 && a.x <= 0 && bx <= 0) || (w.size.y <= 0 && a.y <= 0 && by <= 0);
                        const f32 width = freeSize(px(w.size.x), a.x, bx, 0);
                        const Vec2 s = needs ? wanted(c, width > 0 ? width : in.w) : Vec2{};
                        const f32 cw = freeSize(px(w.size.x), a.x, bx, s.x), ch = freeSize(px(w.size.y), a.y, by, s.y);
                        arrange(c, { in.x + w.anchorsMin.x * in.w + px(w.offsets[0]) - w.pivot.x * cw, in.y + w.anchorsMin.y * in.h + px(w.offsets[1]) - w.pivot.y * ch, cw, ch });
                    });
                    return;
            }
        }

        [[nodiscard]] f32 contentHeight(Node& n, f32 across, f32 gap)
        {
            const u32 columns = n.kind == Kind::List ? n.columns : 1;
            const f32 cell = (std::max)(0.0f, across - gap * static_cast<f32>(columns - 1)) / static_cast<f32>(columns);
            f32 total = 0, tall = 0;
            u32 count = 0;
            children(n, [&](Node& c) {
                if (count % columns == 0) { total += tall + (count ? gap : 0.0f); tall = 0; }
                const f32 w = c.w->size.x > 0 ? px(c.w->size.x) : (span(*c.w).x > 0 ? span(*c.w).x * cell : cell);
                tall = (std::max)(tall, c.w->size.y > 0 ? px(c.w->size.y) : wanted(c, w).y);
                ++count;
            });
            return total + tall;
        }

        [[nodiscard]] ui::Rect screenRect() const { return { origin.x, origin.y, width, height }; }
        // The whole screen without the margin that a television may cut off.
        [[nodiscard]] ui::Rect safeRect() const
        {
            const f32 x = (std::min)(px(doc.safeArea.x), width * 0.4f), y = (std::min)(px(doc.safeArea.y), height * 0.4f);
            return { origin.x + x, origin.y + y, width - 2 * x, height - 2 * y };
        }

        void layout()
        {
            scale = (std::min)(width / doc.reference.x, height / doc.reference.y);
            for (Node& n : nodes) { n.measured = false; n.wantedFor = -1; }
            Node& root = nodes[0];
            const Widget& w = *root.w;
            const ui::Rect in = safeRect();
            const Vec2 a = span(w);
            const f32 bx = a.x * in.w + px(w.offsets[2] - w.offsets[0]), by = a.y * in.h + px(w.offsets[3] - w.offsets[1]);
            const f32 rw = freeSize(px(w.size.x), a.x, bx, -1), rh = freeSize(px(w.size.y), a.y, by, -1);
            const Vec2 s = rw < 0 || rh < 0 ? wanted(root, rw > 0 ? rw : in.w) : Vec2{};
            const f32 cw = rw < 0 ? s.x : rw, ch = rh < 0 ? s.y : rh;
            arrange(root, { in.x + w.anchorsMin.x * in.w + px(w.offsets[0]) - w.pivot.x * cw, in.y + w.anchorsMin.y * in.h + px(w.offsets[1]) - w.pivot.y * ch, cw, ch });
            dirty = false;
            ++stats.layouts;
        }

        // ---- animation -------------------------------------------------------------------
        bool play(std::string_view name)
        {
            const auto it = tracks.find(name);
            if (it == tracks.end() || nodes.empty()) return false;
            u32 node = 0;
            if (!it->second.target.empty())
            {
                node = kNone;
                for (u32 i = 0; i < nodes.size() && node == kNone; ++i) if (nodes[i].w->name == it->second.target) node = i;
                if (node == kNone) { errors.push_back(std::format("animation '{}': there is no widget '{}'", name, it->second.target)); return false; }
            }
            std::erase_if(playing, [&](const Playing& p) { return p.track == &it->second || (p.node == node && p.track->hold); });
            playing.push_back({ &it->second, it->first, node, 0.0f });
            return true;
        }

        void animate(f32 dt)
        {
            for (Playing& p : playing) nodes[p.node].effect = {};
            std::erase_if(playing, [&](Playing& p) { p.t += dt; return p.t > p.track->time && !p.track->hold && !(phase == Phase::Closing && p.name == "close"); });
            for (const Playing& p : playing)
            {
                const Track& k = *p.track;
                const f32 x = k.time > 0 ? std::clamp(p.t / k.time, 0.0f, 1.0f) : 1.0f, y = 1.0f - x;
                const f32 t = k.ease == Track::Ease::In ? x * x : k.ease == Track::Ease::Linear ? x : k.ease == Track::Ease::InOut ? x * x * (3 - 2 * x) : k.ease == Track::Ease::Back ? 1 + 2.7f * -(y * y * y) + 1.7f * y * y : 1 - y * y;
                const auto mix = [&](Vec2 v) { return v.x + (v.y - v.x) * t; };
                Effect& e = nodes[p.node].effect;
                e.opacity *= mix(k.opacity);
                e.rotation += mix(k.rotation);
                e.scale = e.scale * mix(k.scale);
                e.offset = e.offset + k.offset[0] + (k.offset[1] - k.offset[0]) * t;
                e.tint = timesColor(e.tint, mixColor(k.tint[0], k.tint[1], t));
            }
        }

        void beginClosing()
        {
            if (phase != Phase::Open) return;
            phase = Phase::Closing;
            if (!nodes.empty()) fire(0, "closed");
            if (!play("close")) phase = Phase::Over;
        }

        // ---- the state of a frame ---------------------------------------------------------
        void placeMarker(Node& n, f32 dt, Affine& local)
        {
            const Widget& w = *n.w;
            DVec3 at{};
            bool there = false;
            if (const JsonValue& place = w.field("target"); place.isArray() && place.size() >= 3)
            {
                at = { place[usize(0)].asNumber(), place[usize(1)].asNumber(), place[usize(2)].asNumber() };
                there = host != nullptr;
            }
            else if (host && host->scene && place.isString() && !place.asString().empty())
            {
                world::Scene& scene = *host->scene;
                if (!scene.isValid(n.target) && clock >= n.lookAgain) { n.target = findEntity(scene, place.asString()); n.lookAgain = clock + 0.5; }
                if (scene.isValid(n.target)) { at = scene.transform(n.target).worldPosition; there = true; }
            }
            if (!there) { n.shown = false; return; }
            at.y += n.height;
            const Camera* sees = &host->camera;
            const auto tall_ = [](const Camera& k) { return std::tan(std::clamp(k.fovY, 0.05f, 3.0f) * 0.5f); };
            if (!host->more.empty())  // T25.7: the nearest one in whose picture it is
            {
                f32 best = 1e30f;
                const auto look = [&](const Camera& k) {
                    const Vec3 d = (at - k.position).toFloat(), a = k.forward.normalized(), r = Vec3::cross(k.up, a).normalized(), u = Vec3::cross(a, r);
                    const f32 z = Vec3::dot(d, a), t = tall_(k) * z, w = t * width * k.part.w / (std::max)(height * k.part.h, 1.0f);
                    if (z > 0.05f && std::abs(Vec3::dot(d, r)) < w && std::abs(Vec3::dot(d, u)) < t && z < best) { best = z; sees = &k; }
                };
                look(host->camera);
                for (const Camera& k : host->more) look(k);
            }
            const Camera& cam = *sees;
            const ui::Rect pic{ origin.x + cam.part.x * width, origin.y + cam.part.y * height, cam.part.w * width, cam.part.h * height };
            const Vec3 to = (at - cam.position).toFloat();
            n.distance = to.length();
            const Vec3 ahead = cam.forward.normalized(), right = Vec3::cross(cam.up, ahead).normalized(), up = Vec3::cross(ahead, right);
            const f32 z = Vec3::dot(to, ahead), tall = tall_(cam), wide = tall * pic.w / (std::max)(pic.h, 1.0f);
            Vec2 p{ Vec3::dot(to, right) / wide, -Vec3::dot(to, up) / tall };  // -z .. z is the picture
            ui::Rect safe = safeRect();
            if (cam.part.w < 1.0f || cam.part.h < 1.0f)
            {
                const f32 x0 = (std::max)(safe.x, pic.x), y0 = (std::max)(safe.y, pic.y);
                safe = { x0, y0, (std::min)(safe.x + safe.w, pic.x + pic.w) - x0, (std::min)(safe.y + safe.h, pic.y + pic.h) - y0 };
            }
            const Vec2 middle{ safe.x + safe.w * 0.5f, safe.y + safe.h * 0.5f }, half{ (std::max)(1.0f, (safe.w - n.rect.w) * 0.5f), (std::max)(1.0f, (safe.h - n.rect.h) * 0.5f) };
            Vec2 screen{};
            n.atEdge = true;
            if (z > 0.05f)
            {
                screen = { pic.x + (p.x / z * 0.5f + 0.5f) * pic.w, pic.y + (p.y / z * 0.5f + 0.5f) * pic.h };
                n.atEdge = std::abs(screen.x - middle.x) > half.x || std::abs(screen.y - middle.y) > half.y;
            }
            if (n.atEdge)
            {
                Vec2 way = z > 0.05f ? screen - middle : Vec2{ p.x * width, p.y * height };
                if (way.length() < 1e-3f) way = { 0, 1 };
                n.edgeWay = way / way.length();
                screen = middle + way * (std::min)(half.x / (std::max)(std::abs(way.x), 1e-4f), half.y / (std::max)(std::abs(way.y), 1e-4f));
            }
            if (n.hideBehind && host->scene && clock >= n.lookAgain)
            {
                n.lookAgain = clock + 0.1;
                physics::RayHit hit{};
                n.blocked = n.distance > 0.3f && physics::SimPhysics::raycast(*host->scene, cam.position.toFloat(), to / n.distance, n.distance - 0.15f, hit, n.target, true);
            }
            const bool see = !(n.hideBehind && n.blocked) && !(n.hideOutside && n.atEdge) && !(n.farthest > 0 && n.distance > n.farthest);
            n.markerAlpha = std::clamp(n.markerAlpha + (see ? dt : -dt) * 6.0f, 0.0f, 1.0f);
            n.shown = n.shown && n.markerAlpha > 0.0f;
            n.alpha *= n.markerAlpha;
            // Its middle comes to the place; what does not move with whole pixels swims.
            local.x += std::round(screen.x - n.rect.w * 0.5f) - n.rect.x;
            local.y += std::round(screen.y - n.rect.h * 0.5f) - n.rect.y;
            n.moved = true;
        }

        void settle(f32 dt)
        {
            const ui::Rect screen = screenRect();
            for (Node& n : nodes)
            {
                const Node* p = n.parent == kNone ? nullptr : &nodes[n.parent];
                n.shown  = (!p || p->shown) && n.visible;
                n.active = (!p || p->active) && n.enabled;
                n.alpha  = (p ? p->alpha : 1.0f) * n.opacity * n.effect.opacity;
                n.moved  = p && p->moved;
                n.world  = p ? p->world : Affine{};
                n.clip   = p ? p->clip : screen;
                if (!n.shown) continue;
                const Widget& w = *n.w;
                Affine local{};
                const Effect& e = n.effect;
                const Vec2 s{ w.scale.x * e.scale.x, w.scale.y * e.scale.y }, t = (w.translate + n.shift + e.offset) * scale;
                const f32 turn = (w.rotation + e.rotation) * kDegToRad;
                if (s.x != 1 || s.y != 1 || turn != 0)
                {
                    const Vec2 pivot{ n.rect.x + n.rect.w * (n.parent == kNone && w.pivot.x == 0 && w.pivot.y == 0 ? 0.5f : w.pivot.x), n.rect.y + n.rect.h * (n.parent == kNone && w.pivot.x == 0 && w.pivot.y == 0 ? 0.5f : w.pivot.y) };
                    const f32 co = std::cos(turn), si = std::sin(turn);
                    local = { co * s.x, si * s.x, -si * s.y, co * s.y, 0, 0 };
                    const Vec2 q = local.point(pivot);
                    local.x = pivot.x - q.x + t.x;
                    local.y = pivot.y - q.y + t.y;
                    n.moved = true;
                }
                else if (t.x != 0 || t.y != 0) { local.x = t.x; local.y = t.y; n.moved = true; }
                if (n.kind == Kind::Marker) { placeMarker(n, dt, local); if (!n.shown) continue; }
                if (n.moved) n.world = n.world.after(local);
                if (n.clips) n.clip = n.clip.intersect(n.moved ? n.world.bounds(n.rect) : n.rect);
                if (n.kind == Kind::Bar) followBar(n, dt);
            }
            placedFresh = false;
        }

        // The filling follows at once but not in one jump; what was lost stays bright for a moment.
        static void followBar(Node& n, f32 dt)
        {
            Live& v = n.live;
            if (!v.settled) { v.shown = v.late = v.number; v.settled = true; return; }
            v.shown += (v.number - v.shown) * (std::min)(1.0f, dt * 18.0f);
            if (std::abs(v.number - v.shown) < std::abs(n.highest - n.lowest) * 0.0005f) v.shown = v.number;
            if (v.late <= v.shown || n.delay <= 0) { v.late = v.shown; v.wait = 0; }
            else if ((v.wait += dt) > n.delay) v.late = (std::max)(v.shown, v.late - (std::max)(v.late - v.shown, std::abs(n.highest - n.lowest) * 0.1f) * (std::min)(1.0f, dt * 6.0f));
        }

        // ---- events ----------------------------------------------------------------------
        [[nodiscard]] game::Facts* storeOf(Source::Kind k) { return k == Source::Kind::Fact ? (host ? host->facts : nullptr) : k == Source::Kind::Setting ? (host ? host->settings : nullptr) : k == Source::Kind::Parameter ? &parameters : nullptr; }

        // "{name}" in an action: a value of the row, or {value}, {index}, {text} of the widget.
        [[nodiscard]] std::string filledAction(const std::string& action, const Node& n) const
        {
            std::string out;
            for (usize i = 0; i < action.size(); ++i)
            {
                const usize e = action[i] == '{' ? action.find('}', i) : std::string::npos;
                if (e == std::string::npos) { out += action[i]; continue; }
                const std::string name = action.substr(i + 1, e - i - 1);
                i = e;
                if (name == "value") { if (n.kind == Kind::CheckBox) out += n.live.checked ? "true" : "false"; else writeNumber(out, n.kind == Kind::Choice ? n.live.choice : n.live.number, -1); continue; }
                if (name == "text") { out += n.kind == Kind::Choice && !n.options.empty() ? n.options[static_cast<usize>(choiceOf(n))] : n.text; continue; }
                if (name == "index") { out += std::format("{}", n.row == kNoRow ? n.live.choice : static_cast<i32>(n.row) + 1); continue; }
                u32 l = n.parent;
                while (l != kNone && nodes[l].kind != Kind::List) l = nodes[l].parent;
                const RowList* rows = l != kNone && n.row != kNoRow ? rowsOf(nodes[l]) : nullptr;
                const game::FactValue* v = rows && n.row < rows->rows.size() ? rows->rows[n.row].find(name) : nullptr;
                if (!v) { ACH_LOG_WARN("Interface", "widget '{}': nothing is called '{}' in the action '{}'.", n.w->name, name, action); continue; }
                if (const auto* s = std::get_if<std::string>(v)) out += *s;
                else if (const auto* b = std::get_if<bool>(v)) out += *b ? "true" : "false";
                else writeNumber(out, std::get<f64>(*v), -1);
            }
            return out;
        }

        void fire(u32 node, const char* trigger)
        {
            const Node& n = nodes[node];
            const auto it = n.w->events.find(trigger);
            if (it == n.w->events.end()) return;
            const u32 id = n.id;
            const std::string all = filledAction(it->second, n);
            for (usize from = 0; from < all.size();)
            {
                const usize end = (std::min)(all.find(';', from), all.size());
                std::string a = all.substr(from, end - from);
                from = end + 1;
                a.erase(0, (std::min)(a.find_first_not_of(' '), a.size()));
                while (!a.empty() && a.back() == ' ') a.pop_back();
                if (!a.empty()) act(a, id);
            }
        }

        void act(const std::string& a, u32 id)
        {
            if (a == "close" || a == "back") { beginClosing(); return; }
            if (a.starts_with("play:")) { if (!play(std::string_view(a).substr(5))) ACH_LOG_WARN("Interface", "{}: there is no animation '{}'.", doc.path, a.substr(5)); return; }
            const bool toggles = a.starts_with("toggle:");
            if (toggles || a.starts_with("set:"))
            {
                const usize equal = toggles ? std::string::npos : a.find('=');
                const usize begin = toggles ? 7 : 4;
                std::string why;
                const auto s = readSource(a.substr(begin, equal == std::string::npos ? std::string::npos : equal - begin), why);
                game::Facts* store = s ? storeOf(s->kind) : nullptr;
                if (!store || (!toggles && equal == std::string::npos)) { ACH_LOG_WARN("Interface", "{}: '{}' cannot be done; it is set:param.name=value with param, fact or setting.", doc.path, a); return; }
                store->set(s->name, toggles ? game::FactValue(!store->truthy(s->name)) : parsedValue(a.substr(equal + 1)));
                return;
            }
            if (host && host->action) host->action(a, id);
        }

        // The player changed it: what it is bound to hears of it first, then the event.
        void changedByPlayer(u32 node)
        {
            const Node& n = nodes[node];
            for (Binding& b : bindings)
            {
                if (b.node != node || !b.twoWay) continue;
                game::Facts* store = storeOf(sources[b.firstSource].kind);
                if (!store) continue;
                const std::string& name = sources[b.firstSource].name;
                if (b.target == Target::Value && n.kind == Kind::Slider) store->set(name, static_cast<f64>(n.live.number));
                else if (b.target == Target::Checked && n.kind == Kind::CheckBox) store->set(name, n.live.checked);
                else if (b.target == Target::Index && n.kind == Kind::Choice) store->set(name, static_cast<f64>(n.live.choice));
            }
            fire(node, "changed");
        }

        [[nodiscard]] static i32 choiceOf(const Node& n) { return n.options.empty() ? 0 : std::clamp(n.live.choice, 0, static_cast<i32>(n.options.size()) - 1); }

        void setNumber(u32 node, f32 v)
        {
            Node& n = nodes[node];
            const f32 lo = (std::min)(n.lowest, n.highest), hi = (std::max)(n.lowest, n.highest);
            if (n.step > 0) v = n.lowest + std::round((v - n.lowest) / n.step) * n.step;
            v = std::clamp(v, lo, hi);
            if (v == n.live.number) return;
            n.live.number = v;
            changedByPlayer(node);
        }

        void choose(u32 node, i32 by)
        {
            Node& n = nodes[node];
            const i32 count = static_cast<i32>(n.options.size());
            if (count < 2) return;
            n.live.choice = ((choiceOf(n) + by) % count + count) % count;
            changedByPlayer(node);
        }

        void activate(u32 node, i32 way)
        {
            Node& n = nodes[node];
            if (!n.shown || !n.active) return;
            if (n.kind == Kind::Button) fire(node, "clicked");
            else if (n.kind == Kind::Map) chooseOnMap(node);
            else if (n.kind == Kind::CheckBox) { n.live.checked = !n.live.checked; changedByPlayer(node); }
            else if (n.kind == Kind::Choice) choose(node, way);
        }

        // ---- the map (T26.15) ------------------------------------------------------------
        [[nodiscard]] Vec2 mapPoint(const Node& n, f64 x, f64 z) const
        {
            const f32 k = n.rect.w / (std::max)(n.across, 1e-3f), s = std::sin(n.mapAngle), c = std::cos(n.mapAngle);
            const f32 dx = static_cast<f32>(x - n.middle.x) * k, dz = static_cast<f32>(z - n.middle.z) * k;
            return { n.rect.x + n.rect.w * 0.5f + dx * c - dz * s, n.rect.y + n.rect.h * 0.5f - (dx * s + dz * c) };
        }
        [[nodiscard]] DVec3 mapGround(const Node& n, Vec2 p) const
        {
            const f32 k = (std::max)(n.across, 1e-3f) / (std::max)(n.rect.w, 1.0f), s = std::sin(n.mapAngle), c = std::cos(n.mapAngle);
            const f32 x = (p.x - n.rect.x - n.rect.w * 0.5f) * k, y = -(p.y - n.rect.y - n.rect.h * 0.5f) * k;
            return { n.middle.x + x * c + y * s, 0.0, n.middle.z - x * s + y * c };
        }

        void lookAtMap(Node& n)
        {
            n.marks.clear();
            n.map = ecs::kNullEntity;
            if (!host || !host->scene || n.rect.w < 1 || n.rect.h < 1) return;
            world::Scene& scene = *host->scene;
            auto& reg = scene.registry();
            if (!n.follow.empty() && !scene.isValid(n.target) && clock >= n.lookAgain)
            {
                n.target = findEntity(scene, n.follow);
                if (!scene.isValid(n.target) && n.follow == "player") reg.each<world::CharacterControllerComponent>([&](ecs::EntityId e, const world::CharacterControllerComponent& c) { if (c.enablePlayerInput && !scene.isValid(n.target)) n.target = e; });
                n.lookAgain = clock + 0.5;
            }
            const bool follows = !n.follow.empty() && scene.isValid(n.target);
            const DVec3 at = follows ? scene.transform(n.target).worldPosition : host->camera.position;
            n.map = world::mapAt(scene, at);
            if (!scene.isValid(n.map)) { n.shown = false; return; }  // a level without a map has no empty frame on the screen
            const auto& m = reg.get<world::WorldMapComponent>(n.map);
            const DVec3 centre = scene.transform(n.map).worldPosition;
            const f32 whole = (std::max)({ m.size.x, m.size.z * n.rect.w / n.rect.h, 1.0f });
            const f32 most = (std::max)((n.metres > 0 ? n.metres : whole) / (std::max)(n.zoom, 1e-3f), n.nearest), least = (std::min)(n.nearest, most);
            n.live.mapZoom = std::clamp(n.live.mapZoom, most / (std::max)(whole, most), most / least);
            n.across   = most / n.live.mapZoom;
            const Vec3 ahead = host->camera.forward;
            n.mapAngle = n.turnsWithView && std::abs(ahead.x) + std::abs(ahead.z) > 1e-3f ? std::atan2(ahead.x, ahead.z) : 0.0f;
            n.middle   = follows ? at : centre;
            n.middle.x += n.live.mapMove.x; n.middle.z += n.live.mapMove.y;
            // No further out than the picture reaches.
            const f32 deep = n.across * n.rect.h / n.rect.w;
            const auto keep = [](f64 v, f64 c, f32 size, f32 seen) { const f64 room = (std::max)(0.0, (static_cast<f64>(size) - seen) * 0.5); return std::clamp(v, c - room, c + room); };
            if (!n.turnsWithView)
            {
                const DVec3 was = n.middle;
                n.middle.x = keep(was.x, centre.x, m.size.x, n.across); n.middle.z = keep(was.z, centre.z, m.size.z, deep);
                if (n.live.mapMove.x != 0 || n.live.mapMove.y != 0) { n.live.mapMove.x += static_cast<f32>(n.middle.x - was.x); n.live.mapMove.y += static_cast<f32>(n.middle.z - was.z); }
            }
            if (n.showsMarks)
                reg.each<world::MapMarkComponent, world::TransformComponent>([&](ecs::EntityId e, const world::MapMarkComponent& k, const world::TransformComponent& t) {
                    if (!k.shown || (!n.kinds.empty() && !inWords(n.kinds, k.kind))) return;
                    if (m.size.y > 0 && std::abs(t.worldPosition.y - centre.y) * 2.0 > m.size.y) return;  // on another storey
                    if (!k.alwaysKnown && world::mapKnown(m, world::mapPlace(m, centre, t.worldPosition.x, t.worldPosition.z)) < 0.5f) return;
                    Vec2 p = mapPoint(n, t.worldPosition.x, t.worldPosition.z);
                    const f32 edge = px(k.size) * 0.5f, x0 = n.rect.x + edge, x1 = n.rect.right() - edge, y0 = n.rect.y + edge, y1 = n.rect.bottom() - edge;
                    const bool out = p.x < x0 || p.x > x1 || p.y < y0 || p.y > y1;
                    if (out && !k.atRim) { if (p.x < n.rect.x - edge || p.x > n.rect.right() + edge || p.y < n.rect.y - edge || p.y > n.rect.bottom() + edge) return; }
                    else if (out && x1 > x0 && y1 > y0)  // on the line from the middle
                    {
                        const Vec2 c{ (x0 + x1) * 0.5f, (y0 + y1) * 0.5f }, d = p - c;
                        const f32 q = (std::min)(std::abs(d.x) > 1e-3f ? (x1 - x0) * 0.5f / std::abs(d.x) : 1e9f, std::abs(d.y) > 1e-3f ? (y1 - y0) * 0.5f / std::abs(d.y) : 1e9f);
                        p = c + d * q;
                    }
                    n.marks.push_back({ e, p, out && k.atRim });
                });
            // With a gamepad or keys the middle of the map is the cursor.
            const Vec2 cursor = byKeys || mouse.x < -1e8f ? Vec2{ n.rect.x + n.rect.w * 0.5f, n.rect.y + n.rect.h * 0.5f } : inside(n, mouse);
            n.under = kNone;
            if (n.drags && n.active && phase == Phase::Open && n.rect.contains(cursor.x, cursor.y))
            {
                f32 best = 1e30f;
                for (u32 i = 0; i < n.marks.size(); ++i)
                {
                    const f32 d = (n.marks[i].at - cursor).length(), reach = px(reg.get<world::MapMarkComponent>(n.marks[i].of).size) * 0.5f + px(6);
                    if (d < reach && d < best) { best = d; n.under = i; }
                }
            }
        }

        // "Goal, Shop"
        [[nodiscard]] static bool inWords(std::string_view words, std::string_view word)
        {
            for (usize i = 0; i <= words.size();)
            {
                const usize e = (std::min)(words.find(',', i), words.size());
                std::string_view w = words.substr(i, e - i);
                while (!w.empty() && w.front() == ' ') w.remove_prefix(1);
                while (!w.empty() && w.back() == ' ') w.remove_suffix(1);
                if (w == word) return true;
                i = e + 1;
            }
            return false;
        }

        // Closer or further, around a point of the screen that stays where it is.
        void zoomMap(Node& n, f32 times, Vec2 around)
        {
            if (!n.drags || n.across <= 0) return;
            const DVec3 was = mapGround(n, around);
            const f32 before = n.live.mapZoom;
            n.live.mapZoom = (std::max)(n.live.mapZoom * times, 1e-4f);
            lookAtMap(n);
            if (n.live.mapZoom == before) return;
            const DVec3 now = mapGround(n, around);
            n.live.mapMove.x += static_cast<f32>(was.x - now.x);
            n.live.mapMove.y += static_cast<f32>(was.z - now.z);
        }
        void moveMap(Node& n, Vec2 by)  // on the screen
        {
            if (!n.drags || n.across <= 0) return;
            const DVec3 a = mapGround(n, { 0, 0 }), b = mapGround(n, by);
            n.live.mapMove.x -= static_cast<f32>(b.x - a.x);
            n.live.mapMove.y -= static_cast<f32>(b.z - a.z);
        }

        // Facts say what was chosen before the event is told: temp.mapMark (the entity, or empty), temp.mapLabel, temp.mapX, temp.mapZ.
        void chooseOnMap(u32 node)
        {
            Node& n = nodes[node];
            if (mapDragged > px(6) || !host || !host->scene || !host->scene->isValid(n.map)) return;
            const Vec2 cursor = byKeys ? Vec2{ n.rect.x + n.rect.w * 0.5f, n.rect.y + n.rect.h * 0.5f } : inside(n, mouse);
            DVec3 at = mapGround(n, cursor);
            std::string name, label;
            if (n.under < n.marks.size() && host->scene->isValid(n.marks[n.under].of))
            {
                const ecs::EntityId e = n.marks[n.under].of;
                at = host->scene->transform(e).worldPosition;
                name = host->scene->name(e);
                label = host->scene->registry().get<world::MapMarkComponent>(e).label;
            }
            if (host->facts)
            {
                host->facts->set("temp.mapMark", name);
                host->facts->set("temp.mapLabel", label);
                host->facts->set("temp.mapX", at.x);
                host->facts->set("temp.mapZ", at.z);
            }
            fire(node, name.empty() ? "clicked" : "chosen");
        }
        f32 mapDragged{ 0 };  // on the screen, since the button went down

        void drawMap(ui::DrawList& dl, const Node& n, const ui::Rect& r)
        {
            if (!host || !host->scene || !host->scene->isValid(n.map)) return;
            const world::Scene& scene = *host->scene;
            const auto& reg = scene.registry();
            const auto* map = reg.tryGet<world::WorldMapComponent>(n.map);
            if (!map) return;
            const world::WorldMapComponent& m = *map;
            const DVec3 centre = reg.get<world::TransformComponent>(n.map).worldPosition;
            const auto color = [&](u32 c) { return fade(c, n.alpha); };
            ui::Rect cut = n.moved ? n.world.bounds(r) : r;
            {
                const f32 x0 = (std::max)(cut.x, n.clip.x), y0 = (std::max)(cut.y, n.clip.y);
                cut = { x0, y0, (std::max)(0.0f, (std::min)(cut.right(), n.clip.right()) - x0), (std::max)(0.0f, (std::min)(cut.bottom(), n.clip.bottom()) - y0) };
            }
            dl.pushClip(cut, false);
            const f64 west = centre.x - m.size.x * 0.5, north = centre.z + m.size.z * 0.5;
            const Vec2 corner[4] = { mapPoint(n, west, north), mapPoint(n, west + m.size.x, north), mapPoint(n, west + m.size.x, north - m.size.z), mapPoint(n, west, north - m.size.z) };
            if (const content::TextureAsset* t = m.picture.isValid() && host->assets ? host->assets->texture(m.picture.id) : nullptr; t && t->srv != kInvalidIndex)
            {
                if (t->streamSlot != kInvalidIndex) host->assets->streamer().pinMip(t->streamSlot, 0);
                if (const i32 finest = loadedMip(*t); finest >= 0)
                {
                    const usize first = dl.vertices.size();
                    dl.image(cut, t->srv | static_cast<u32>(finest) << ui::kFinestShift | ui::kMipmapped | (t->srgb ? ui::kColorPicture : 0u), { 0, 0 }, { 1, 1 }, color(n.tint));
                    for (usize i = 0; i < 4 && first + i < dl.vertices.size(); ++i) dl.vertices[first + i].pos = corner[i];
                }
            }
            if (m.hideUnseen)  // the unknown: over the cells that are in the picture, soft from one to the next
            {
                f32 u0 = 1, u1 = 0, v0 = 1, v1 = 0;
                for (const Vec2 p : { Vec2{ r.x, r.y }, Vec2{ r.right(), r.y }, Vec2{ r.right(), r.bottom() }, Vec2{ r.x, r.bottom() } })
                {
                    const DVec3 g = mapGround(n, p);
                    const Vec2 q = world::mapPlace(m, centre, g.x, g.z);
                    u0 = (std::min)(u0, q.x); u1 = (std::max)(u1, q.x); v0 = (std::min)(v0, q.y); v1 = (std::max)(v1, q.y);
                }
                u0 = std::clamp(u0, 0.0f, 1.0f); u1 = std::clamp(u1, 0.0f, 1.0f); v0 = std::clamp(v0, 0.0f, 1.0f); v1 = std::clamp(v1, 0.0f, 1.0f);
                const f32 cols = (std::max)(static_cast<f32>(m.columns), 1.0f), rows = (std::max)(static_cast<f32>(m.rows), 1.0f);
                // On cell middles, so that a hidden cell is hidden to its middle; coarser when there are many.
                const f32 step = std::ceil((std::max)({ (u1 - u0) * cols / 96.0f, (v1 - v0) * rows / 96.0f, 1.0f }));
                const i32 i0 = static_cast<i32>(std::floor(u0 * cols / step)) - 1, i1 = static_cast<i32>(std::ceil(u1 * cols / step)) + 1;
                const i32 j0 = static_cast<i32>(std::floor(v0 * rows / step)) - 1, j1 = static_cast<i32>(std::ceil(v1 * rows / step)) + 1;
                const i32 wide = i1 - i0 + 1;
                const auto place = [&](i32 i, i32 j) { return Vec2{ std::clamp((static_cast<f32>(i) + 0.5f) * step / cols, 0.0f, 1.0f), std::clamp((static_cast<f32>(j) + 0.5f) * step / rows, 0.0f, 1.0f) }; };
                hidden.assign(static_cast<usize>(wide) * static_cast<usize>(j1 - j0 + 1), 0);
                for (i32 j = j0; j <= j1; ++j)
                    for (i32 i = i0; i <= i1; ++i)
                        hidden[static_cast<usize>((j - j0) * wide + i - i0)] = static_cast<u8>(std::lround((1.0f - world::mapKnown(m, place(i, j))) * 255.0f));
                const auto at = [&](i32 i, i32 j) { return hidden[static_cast<usize>((j - j0) * wide + i - i0)]; };
                const auto spot = [&](i32 i, i32 j) { const Vec2 p = place(i, j); return mapPoint(n, west + static_cast<f64>(p.x) * m.size.x, north - static_cast<f64>(p.y) * m.size.z); };
                for (i32 j = j0; j < j1; ++j)
                    for (i32 i = i0; i < i1;)
                    {
                        const u8 a = at(i, j), b = at(i + 1, j), c = at(i + 1, j + 1), d = at(i, j + 1);
                        i32 to = i + 1;
                        if ((a | b | c | d) == 0) { ++i; continue; }
                        if ((a & b & c & d) == 255) while (to < i1 && at(to + 1, j) == 255 && at(to + 1, j + 1) == 255) ++to;  // one piece as long as nothing is known
                        const usize first = dl.vertices.size();
                        dl.rectFilled(cut, 0xFFFFFFFFu);  // somewhere in the clip; its corners move below
                        if (dl.vertices.size() == first + 4)
                            for (usize q = 0; q < 4; ++q)
                            {
                                ui::DrawVertex& x = dl.vertices[first + q];
                                const bool right = q == 1 || q == 2, down = q >= 2;
                                const u8 v = down ? (right ? c : d) : (right ? b : a);
                                x.pos = spot(right ? to : i, down ? j + 1 : j);
                                x.color = fade(n.unseen, n.alpha * static_cast<f32>(v) / 255.0f);
                            }
                        i = to;
                    }
            }

            const auto dot = [&](Vec2 c, f32 radius, u32 tone) {
                dl.roundedFilled({ c.x - radius - px(1.5f), c.y - radius - px(1.5f), (radius + px(1.5f)) * 2, (radius + px(1.5f)) * 2 }, radius + px(1.5f), color(ui::rgba(12, 13, 16, 220)));
                dl.roundedFilled({ c.x - radius, c.y - radius, radius * 2, radius * 2 }, radius, tone);
            };
            for (u32 i = 0; i < n.marks.size(); ++i)
            {
                const Node::Mark& k = n.marks[i];
                const auto* mark = scene.isValid(k.of) ? reg.tryGet<world::MapMarkComponent>(k.of) : nullptr;
                if (!mark) continue;
                const f32 size = px(mark->size) * (i == n.under ? 1.2f : 1.0f);
                const u32 tone = color(ui::rgba(static_cast<u8>(std::clamp(mark->color.x, 0.0f, 1.0f) * 255.0f), static_cast<u8>(std::clamp(mark->color.y, 0.0f, 1.0f) * 255.0f), static_cast<u8>(std::clamp(mark->color.z, 0.0f, 1.0f) * 255.0f)));
                const content::TextureAsset* t = mark->icon.isValid() && host->assets ? host->assets->texture(mark->icon.id) : nullptr;
                if (t && t->srv != kInvalidIndex)
                {
                    if (t->streamSlot != kInvalidIndex) host->assets->streamer().pinMip(t->streamSlot, 0);
                    const usize first = dl.vertices.size();
                    dl.image({ k.at.x - size * 0.5f, k.at.y - size * 0.5f, size, size }, t->srv | ui::kMipmapped | (t->srgb ? ui::kColorPicture : 0u), { 0, 0 }, { 1, 1 }, tone);
                    if (mark->turns)
                    {
                        const f32 a = heading(scene, k.of) - n.mapAngle, s = std::sin(a), c = std::cos(a);
                        for (usize v = first; v < dl.vertices.size(); ++v) { const Vec2 d = dl.vertices[v].pos - k.at; dl.vertices[v].pos = { k.at.x + d.x * c - d.y * s, k.at.y + d.x * s + d.y * c }; }
                    }
                }
                else if (mark->turns) arrow(dl, k.at, heading(scene, k.of) - n.mapAngle, size * 0.5f, tone, color(ui::rgba(12, 13, 16, 220)));
                else dot(k.at, size * 0.32f, tone);
            }
            if (n.showsPlayers)
                const_cast<ecs::Registry&>(reg).each<world::CharacterControllerComponent, world::TransformComponent>([&](ecs::EntityId e, const world::CharacterControllerComponent& c, const world::TransformComponent& t) {
                    if (!c.enablePlayerInput) return;
                    const Vec2 p = mapPoint(n, t.worldPosition.x, t.worldPosition.z);
                    if (p.x < r.x || p.x > r.right() || p.y < r.y || p.y > r.bottom()) return;
                    arrow(dl, p, (e == n.target || c.player == 0 ? viewHeading(scene, e) : heading(scene, e)) - n.mapAngle, px(13), color(n.style.fill), color(ui::rgba(255, 255, 255, 235)));
                });
            const Fonts::Sized f = fontOf(n);
            for (u32 i = 0; i < n.marks.size(); ++i)
            {
                const auto* mark = scene.isValid(n.marks[i].of) ? reg.tryGet<world::MapMarkComponent>(n.marks[i].of) : nullptr;
                if (!mark || mark->label.empty() || !(i == n.under || (n.names && !n.marks[i].rim))) continue;
                const std::string text = game::tr(mark->label);
                const f32 w = f.measure(text), h = f.lineHeight();
                Vec2 at{ n.marks[i].at.x - w * 0.5f, n.marks[i].at.y - px(mark->size) * 0.5f - h - px(4) };
                at.x = std::round(std::clamp(at.x, r.x + px(6), (std::max)(r.x + px(6), r.right() - w - px(6))));
                at.y = std::round(at.y < r.y + px(2) ? n.marks[i].at.y + px(mark->size) * 0.5f + px(4) : at.y);
                dl.roundedFilled({ at.x - px(6), at.y - px(1), w + px(12), h + px(2) }, px(3), color(ui::rgba(12, 13, 16, i == n.under ? 230 : 160)));
                drawGlyphs(dl, f, at, text, color(n.style.text));
            }
            if (byKeys && n.drags && focus != kNone && &nodes[focus] == &n)  // the cursor of the keys
            {
                const Vec2 c{ r.x + r.w * 0.5f, r.y + r.h * 0.5f };
                const f32 a = px(10);
                dl.line({ c.x - a, c.y }, { c.x + a, c.y }, color(n.style.text), px(2));
                dl.line({ c.x, c.y - a }, { c.x, c.y + a }, color(n.style.text), px(2));
            }
            dl.popClip();
        }
        std::vector<u8> hidden;

        [[nodiscard]] static f32 heading(const world::Scene& scene, ecs::EntityId e)  // radians to the east of north
        {
            if (const auto* c = scene.registry().tryGet<world::CharacterControllerComponent>(e)) return c->yaw;
            const Vec3 f = scene.registry().get<world::TransformComponent>(e).world.transformVector({ 0, 0, 1 });
            return std::atan2(f.x, f.z);
        }
        [[nodiscard]] f32 viewHeading(const world::Scene& scene, ecs::EntityId e) const
        {
            const auto* c = scene.registry().tryGet<world::CharacterControllerComponent>(e);
            if (c && c->velocity.x * c->velocity.x + c->velocity.z * c->velocity.z > 0.25f) return std::atan2(c->velocity.x, c->velocity.z);
            return heading(scene, e);
        }
        static void arrow(ui::DrawList& dl, Vec2 at, f32 angle, f32 size, u32 tone, u32 rim)
        {
            const Vec2 d{ std::sin(angle), -std::cos(angle) }, s{ -d.y, d.x };
            const auto shape = [&](f32 q, u32 c) {
                const Vec2 tip = at + d * q, back = at - d * q * 0.35f;
                dl.triangle(tip, back, at - d * q * 0.8f + s * q * 0.75f, c);
                dl.triangle(tip, back, at - d * q * 0.8f - s * q * 0.75f, c);
            };
            shape(size * 1.4f, rim);
            shape(size, tone);
        }

        // ---- focus -----------------------------------------------------------------------
        [[nodiscard]] static bool canHold(const Node& n) { return isFocusable(n.kind) || (n.kind == Kind::Map && n.drags); }  // T26.15: a map only when the player may move it
        [[nodiscard]] bool canFocus(u32 i) const
        {
            const Node& n = nodes[i];
            return n.shown && n.active && canHold(n) && n.rect.w > 0 && n.rect.h > 0;
        }

        void setFocus(u32 node)
        {
            if (focus == node) return;
            focus = node;
            if (node != kNone) fire(node, "focused");
        }

        // Scrolls until it can be seen.
        void reveal(u32 node)
        {
            const ui::Rect r = nodes[node].rect;
            for (u32 p = nodes[node].parent; p != kNone; p = nodes[p].parent)
            {
                Node& s = nodes[p];
                if (s.kind != Kind::Scroll && s.kind != Kind::List) continue;
                const f32 top = s.rect.y + px(s.style.padding[1]), bottom = s.rect.bottom() - px(s.style.padding[3]);
                const f32 by = r.y < top || r.h > bottom - top ? r.y - top : (std::max)(0.0f, r.bottom() - bottom);
                if (std::abs(by) < 0.5f) continue;
                scrollTo(s, s.live.scroll + by);
                return;
            }
        }

        void scrollTo(Node& n, f32 to)
        {
            const f32 most = (std::max)(0.0f, n.content - (n.rect.h - padding(n).y));
            to = std::clamp(to, 0.0f, most);
            if (to == n.live.scroll) return;
            n.live.scroll = to;
            dirty = true;
        }

        // Where it is for the search: what is scrolled away waits at the edge of its list, except for those in the same list.
        [[nodiscard]] ui::Rect searchRect(u32 i) const
        {
            ui::Rect r = nodes[i].moved ? nodes[i].world.bounds(nodes[i].rect) : nodes[i].rect;
            for (u32 p = nodes[i].parent; p != kNone; p = nodes[p].parent)
            {
                const Node& s = nodes[p];
                if (!s.clips || (focus != kNone && focus > p && focus < s.end)) continue;
                const ui::Rect c = s.moved ? s.world.bounds(s.rect) : s.rect;
                const f32 x0 = std::clamp(r.x, c.x, c.right()), x1 = std::clamp(r.right(), c.x, c.right()), y0 = std::clamp(r.y, c.y, c.bottom()), y1 = std::clamp(r.bottom(), c.y, c.bottom());
                r = { x0, y0, x1 - x0, y1 - y0 };
            }
            return r;
        }

        [[nodiscard]] u32 nearest(const ui::Rect& to) const
        {
            u32 best = kNone;
            f32 least = 1e30f;
            for (u32 i = 0; i < nodes.size(); ++i)
            {
                if (!canFocus(i)) continue;
                const ui::Rect r = searchRect(i);
                const f32 dx = (r.x + r.w * 0.5f) - (to.x + to.w * 0.5f), dy = (r.y + r.h * 0.5f) - (to.y + to.h * 0.5f), d = dx * dx + dy * dy;
                if (d < least) { least = d; best = i; }
            }
            return best;
        }

        // The nearest one that begins behind the middle of this one in that direction; beside the way counts more than along it.
        void moveFocus(i32 way)
        {
            if (focus == kNone) return;
            const ui::Rect a = searchRect(focus);
            const bool sideways = way < 2, forward = way == 1 || way == 3;  // left, right, up, down
            u32 best = kNone;
            f32 least = 1e30f;
            for (u32 i = 0; i < nodes.size(); ++i)
            {
                if (i == focus || !canFocus(i)) continue;
                const ui::Rect b = searchRect(i);
                const f32 a0 = sideways ? a.x : a.y, a1 = sideways ? a.right() : a.bottom(), b0 = sideways ? b.x : b.y, b1 = sideways ? b.right() : b.bottom();
                const f32 middles = ((b0 + b1) - (a0 + a1)) * 0.5f * (forward ? 1.0f : -1.0f);
                const f32 gap = forward ? b0 - a1 : a0 - b1;
                if (middles <= 0.5f || gap < -0.5f * (std::min)(a1 - a0, b1 - b0) - 0.5f) continue;
                const f32 c0 = sideways ? a.y : a.x, c1 = sideways ? a.bottom() : a.right(), d0 = sideways ? b.y : b.x, d1 = sideways ? b.bottom() : b.right();
                const f32 beside = (std::max)(0.0f, (std::max)(d0 - c1, c0 - d1)), offMiddle = std::abs((c0 + c1) - (d0 + d1)) * 0.5f;
                if (sideways && beside > 0.0f && gap < beside) continue;  // left and right stay in their line
                const f32 score = (std::max)(gap, 0.0f) + beside * 3.0f + offMiddle * 0.05f + middles * 0.01f;
                if (score < least) { least = score; best = i; }
            }
            if (best == kNone) return;
            setFocus(best);
            reveal(best);
        }

        void step(i32 way)
        {
            byKeys = true;
            if (focus == kNone) return;
            const Node& n = nodes[focus];
            const i32 side = way == 1 ? 1 : (way == 0 ? -1 : 0);
            if (side && n.kind == Kind::Slider) { setNumber(focus, n.live.number + static_cast<f32>(side) * (n.step > 0 ? n.step : (n.highest - n.lowest) * 0.05f)); return; }
            if (side && n.kind == Kind::Choice) { choose(focus, side); return; }
            moveFocus(way);
        }

        // ---- input -----------------------------------------------------------------------
        // The part of a slider or choice beside its label.
        [[nodiscard]] ui::Rect controlRect(const Node& n) const
        {
            const auto& p = n.style.padding;
            ui::Rect r{ n.rect.x + px(p[0]), n.rect.y, n.rect.w - px(p[0] + p[2]), n.rect.h };
            if (!n.text.empty()) { r.x += r.w * n.labelWidth; r.w *= 1.0f - n.labelWidth; }
            if (n.kind == Kind::Slider && n.showText) r.w = (std::max)(0.0f, r.w - px(n.style.fontSize * textScale() * 3.2f));
            return r;
        }

        [[nodiscard]] ui::Rect barOf(const Node& n) const  // the thumb of a scroll
        {
            const f32 room = n.rect.h - padding(n).y;
            if (n.content <= room + 0.5f || room <= 0) return {};
            const f32 top = n.rect.y + px(n.style.padding[1]), h = (std::max)(px(24), room * room / n.content), at = n.live.scroll / (n.content - room);
            return { n.rect.right() - px(10), top + (room - h) * at, px(6), h };
        }

        [[nodiscard]] Vec2 inside(const Node& n, Vec2 p) const { Vec2 q = p; if (n.moved) (void)n.world.back(p, q); return q; }

        // The topmost thing under the mouse that is not only air, and of it the control and the scroll around it.
        void hit(Vec2 p, u32& control, u32& scroll, u32* thing = nullptr) const
        {
            control = scroll = kNone;
            u32 top = kNone;
            for (u32 i = static_cast<u32>(nodes.size()); i-- > 0 && top == kNone;)
            {
                const Node& n = nodes[i];
                if (!n.shown || n.alpha <= 0.001f || !n.clip.contains(p.x, p.y)) continue;
                const bool solid = canHold(n) || (n.style.background >> 24) > 8 || n.kind == Kind::Image || n.kind == Kind::Scroll || n.kind == Kind::List || n.kind == Kind::Thing;
                const Vec2 q = inside(n, p);
                if (solid && n.rect.contains(q.x, q.y)) top = i;
            }
            for (u32 i = top; i != kNone; i = nodes[i].parent)
            {
                const Kind k = nodes[i].kind;
                if (control == kNone && scroll == kNone && canHold(nodes[i])) control = i;
                if (scroll == kNone && (k == Kind::Scroll || k == Kind::List) && nodes[i].content > nodes[i].rect.h - padding(nodes[i]).y + 0.5f) scroll = i;
            }
            if (control != kNone && !nodes[control].active) control = kNone;
            if (thing) *thing = top != kNone && nodes[top].kind == Kind::Thing && nodes[top].drags ? top : kNone;
        }

        u32 turned{ kNone };
        [[nodiscard]] f32 layoutScaleOf() const { return (std::max)(px(1.0f), 1e-3f); }
        static void turnThing(Node& n, f32 turn, f32 tilt)
        {
            n.live.turn = std::fmod(n.live.turn + turn, 360.0f);
            n.live.tilt = std::clamp(n.live.tilt + tilt, -80.0f - n.tilt, 80.0f - n.tilt);
        }

        void takeInput(const platform::InputState& in, f32 dt)
        {
            using P = platform::Gamepad;
            if (focus != kNone && !canFocus(focus)) { lostAt = nodes[focus].rect; focus = kNone; }
            if (focus == kNone)
            {
                u32 to = kNone;
                if (lostAt) to = nearest(*lostAt);
                else for (u32 i = 0; i < nodes.size() && to == kNone; ++i) if (canFocus(i)) to = i;
                focus = to;
                lostAt.reset();
            }

            // the mouse
            const Vec2 p{ in.mouseX, in.mouseY };
            u32 over = kNone, scroll = kNone, thing = kNone;
            hit(p, over, scroll, &thing);
            const u32 map = over != kNone && nodes[over].kind == Kind::Map ? over : kNone;  // T26.15
            if (over != hovered)
            {
                const u32 was = hovered;
                hovered = over;
                if (was != kNone) fire(was, "unhovered");
                if (over != kNone) fire(over, "hovered");
            }
            const Vec2 before = mouse.x > -1e8f ? mouse : p;
            const bool movedMouse = std::abs(p.x - mouse.x) + std::abs(p.y - mouse.y) > 0.5f && mouse.x > -1e8f;
            // T26.9: a thing is turned by the mouse, or by the right stick
            if (in.mousePressed[0]) { turned = thing; mapDragged = 0; }
            if (pressed != kNone && nodes[pressed].kind == Kind::Map && in.mouseDown[0] && !in.mousePressed[0]) { mapDragged += (p - before).length(); if (mapDragged > px(6)) moveMap(nodes[pressed], p - before); }
            if (map != kNone && in.wheel != 0) zoomMap(nodes[map], std::pow(1.25f, in.wheel), inside(nodes[map], p));
            if (const f32 way = in.pad.rightTrigger - in.pad.leftTrigger; in.pad.rightX != 0 || in.pad.rightY != 0 || std::abs(way) > 0.05f)
                for (Node& n : nodes)
                    if (n.kind == Kind::Map && n.drags && n.shown && n.active)
                    {
                        byKeys = true; mapDragged = 0;
                        moveMap(n, Vec2{ -in.pad.rightX, in.pad.rightY } * (px(900) * dt));
                        if (std::abs(way) > 0.05f) zoomMap(n, std::pow(4.0f, way * dt), { n.rect.x + n.rect.w * 0.5f, n.rect.y + n.rect.h * 0.5f });
                        break;
                    }
            if (!in.mouseDown[0]) turned = kNone;
            if (turned != kNone && !in.mousePressed[0]) turnThing(nodes[turned], (before.x - p.x) * 0.5f / layoutScaleOf(), (p.y - before.y) * 0.35f / layoutScaleOf());
            if (in.pad.rightX != 0 || in.pad.rightY != 0)
                for (Node& n : nodes) if (n.kind == Kind::Thing && n.drags && n.shown && n.active) { turnThing(n, -in.pad.rightX * 160.0f * dt, in.pad.rightY * 90.0f * dt); break; }
            mouse = p;
            if (movedMouse && over != kNone && pressed == kNone) { byKeys = false; setFocus(over); }
            if (in.mousePressed[0])
            {
                byKeys = false;
                dragged = kNone;
                if (scroll != kNone && over == kNone)
                {
                    const ui::Rect thumb = barOf(nodes[scroll]);
                    const Vec2 q = inside(nodes[scroll], p);
                    if (q.x >= thumb.x - px(4)) { dragged = scroll; dragFrom = q.y >= thumb.y && q.y <= thumb.bottom() ? q.y - thumb.y : thumb.h * 0.5f; }
                }
                pressed = over;
                if (over != kNone) setFocus(over);
            }
            if (dragged != kNone && in.mouseDown[0])
            {
                Node& s = nodes[dragged];
                const f32 room = s.rect.h - padding(s).y, thumb = barOf(s).h;
                scrollTo(s, (inside(s, p).y - dragFrom - s.rect.y - px(s.style.padding[1])) / (std::max)(1.0f, room - thumb) * (s.content - room));
            }
            if (pressed != kNone && in.mouseDown[0] && nodes[pressed].kind == Kind::Slider && canFocus(pressed))
            {
                const Node& n = nodes[pressed];
                const ui::Rect r = controlRect(n);
                const f32 knob = r.h * 0.3f;
                setNumber(pressed, n.lowest + (n.highest - n.lowest) * std::clamp((inside(n, p).x - r.x - knob) / (std::max)(1.0f, r.w - 2 * knob), 0.0f, 1.0f));
            }
            if (!in.mouseDown[0])
            {
                const u32 was = std::exchange(pressed, kNone);
                dragged = kNone;
                if (was != kNone && was == over && in.mouseReleased[0]) activate(was, nodes[was].kind == Kind::Choice && inside(nodes[was], p).x < controlRect(nodes[was]).x + controlRect(nodes[was]).w * 0.35f ? -1 : 1);
            }
            if (scroll != kNone && in.wheel != 0) scrollTo(nodes[scroll], nodes[scroll].live.scroll - in.wheel * px(72));
            if (phase != Phase::Open) return;

            // keys and gamepad
            if (in.pressed(VK_TAB))
            {
                byKeys = true;
                const u32 count = static_cast<u32>(nodes.size()), by = in.shift ? count - 1 : 1;
                for (u32 i = ((focus == kNone ? count - by : focus) + by) % count, k = 0; k < count; i = (i + by) % count, ++k)
                    if (canFocus(i)) { setFocus(i); reveal(i); break; }
            }
            const auto held = [&](i32 vk, u32 pad) { return in.down(vk) || in.pressed(vk) || ((in.pad.down | in.pad.pressed) & pad) != 0; };
            i32 way = held(VK_LEFT, P::Left) ? 0 : held(VK_RIGHT, P::Right) ? 1 : held(VK_UP, P::Up) ? 2 : held(VK_DOWN, P::Down) ? 3 : -1;
            if (way < 0 && (std::max)(std::abs(in.pad.leftX), std::abs(in.pad.leftY)) > 0.55f)
                way = std::abs(in.pad.leftX) > std::abs(in.pad.leftY) ? (in.pad.leftX > 0 ? 1 : 0) : (in.pad.leftY > 0 ? 2 : 3);
            if (way != heldWay) { heldWay = way; repeat = 0.4f; if (way >= 0) step(way); }
            else if (way >= 0 && (repeat -= dt) <= 0) { repeat += 0.09f; repeat = (std::max)(repeat, 0.0f); step(way); }
            if (std::abs(in.pad.rightY) > 0.2f)  // the right stick reads on, also where nothing can be chosen
            {
                u32 s = focus == kNone ? kNone : nodes[focus].parent;
                while (s != kNone && nodes[s].kind != Kind::Scroll && nodes[s].kind != Kind::List) s = nodes[s].parent;
                for (u32 i = 0; i < nodes.size() && s == kNone; ++i) if (nodes[i].shown && (nodes[i].kind == Kind::Scroll || nodes[i].kind == Kind::List)) s = i;
                if (s != kNone) scrollTo(nodes[s], nodes[s].live.scroll - in.pad.rightY * px(900) * dt);
            }
            const bool enter = held(VK_RETURN, P::A) || held(VK_SPACE, 0);
            if (enter && !std::exchange(enterHeld, enter) && focus != kNone) { byKeys = true; activate(focus, 1); }
            enterHeld = enter;
            const bool back = held(VK_ESCAPE, P::B);
            if (back && !std::exchange(backHeld, back) && doc.takesInput && doc.closeOnBack) beginClosing();
            backHeld = back;
        }

        // ---- drawing ---------------------------------------------------------------------
        void drawNode(ui::DrawList& dl, Node& n, u32 index)
        {
            const ui::Rect& r = n.rect;
            const Style& st = n.style;
            const f32 alpha = n.alpha;
            const auto color = [&](u32 c) { return fade(timesColor(c, n.effect.tint), alpha); };
            const bool control = isFocusable(n.kind);
            u32 back = n.selected ? st.selected : st.background;
            if (!n.active && control) back = st.disabled;
            else if (control && index == pressed) back = st.pressed;
            else if (control && index == hovered && !(byKeys && focus != hovered)) back = st.hovered;
            const f32 radius = (std::min)(px(st.radius), (std::min)(r.w, r.h) * 0.5f), edge = st.borderWidth > 0 ? (std::max)(1.0f, std::round(px(st.borderWidth))) : 0.0f;
            dl.roundedFilled(r, radius, color(back));
            if (edge > 0) dl.roundedRect(r, radius, color(st.border), edge);

            const auto& p = st.padding;
            const ui::Rect in{ r.x + px(p[0]), r.y + px(p[1]), (std::max)(0.0f, r.w - px(p[0] + p[2])), (std::max)(0.0f, r.h - px(p[1] + p[3])) };
            const u32 ink = color(n.active ? st.text : fade(st.text, 0.4f));
            switch (n.kind)
            {
                case Kind::Text:
                {
                    if (n.text.empty()) break;
                    const Fonts::Sized f = fontOf(n);
                    if (n.freshText || n.textWidth != in.w)
                    {
                        n.freshText = false;
                        n.textWidth = in.w;
                        if (n.wrap) breakLines(f, n.text, in.w + 0.5f, n.lines);
                        else breakLines(f, n.text, 1e9f, n.lines);
                    }
                    const f32 line = f.lineHeight();
                    f32 y = in.y;
                    const u32 c = n.tint == 0xFFFFFFFFu ? ink : color(timesColor(st.text, n.tint));
                    for (const auto& [at, length] : n.lines)
                    {
                        const std::string_view s = std::string_view(n.text).substr(at, length);
                        drawFitting(dl, f, s, { in.x, y, in.w, line }, c, n.align, n.shorten);
                        y += line;
                    }
                    break;
                }
                case Kind::Button:
                    if (!n.text.empty()) { const Fonts::Sized f = fontOf(n); drawFitting(dl, f, n.text, { in.x, r.y + (r.h - f.lineHeight()) * 0.5f, in.w, f.lineHeight() }, ink, n.w->field("align").isString() ? n.align : Node::Align::Middle, true); }
                    break;
                case Kind::CheckBox:
                {
                    const Fonts::Sized f = fontOf(n);
                    const f32 line = f.lineHeight(), box = std::round(line * 0.86f);
                    const ui::Rect b{ std::round(in.x), std::round(r.y + (r.h - box) * 0.5f), box, box };
                    const f32 round = (std::min)(px(3), box * 0.25f);
                    dl.roundedFilled(b, round, color(ui::rgba(0, 0, 0, 90)));
                    dl.roundedRect(b, round, color(n.live.checked ? st.fill : ui::rgba(130, 134, 146)), (std::max)(1.0f, std::round(px(1.5f))));
                    if (n.live.checked) dl.roundedFilled(b.shrink(std::round(box * 0.26f)), round * 0.5f, color(fade(st.fill, n.active ? 1.0f : 0.4f)));
                    drawFitting(dl, f, n.text, { b.right() + px(8), r.y + (r.h - line) * 0.5f, in.right() - b.right() - px(8), line }, ink, Node::Align::Start, true);
                    break;
                }
                case Kind::Slider: case Kind::Choice:
                {
                    const Fonts::Sized f = fontOf(n);
                    const f32 line = f.lineHeight(), y = r.y + (r.h - line) * 0.5f;
                    const ui::Rect c = controlRect(n);
                    if (!n.text.empty()) drawFitting(dl, f, n.text, { in.x, y, c.x - in.x - px(8), line }, ink, Node::Align::Start, true);
                    const u32 fill = color(fade(st.fill, n.active ? 1.0f : 0.4f));
                    if (n.kind == Kind::Slider)
                    {
                        const f32 knob = c.h * 0.3f, range = n.highest - n.lowest, t = range != 0 ? std::clamp((n.live.number - n.lowest) / range, 0.0f, 1.0f) : 0.0f;
                        const f32 x = c.x + knob + (c.w - 2 * knob) * t, half = (std::max)(1.0f, px(2)), middle = c.y + c.h * 0.5f;
                        dl.roundedFilled({ c.x, middle - half, c.w, 2 * half }, half, color(ui::rgba(80, 83, 94)));
                        dl.roundedFilled({ c.x, middle - half, x - c.x, 2 * half }, half, fill);
                        dl.roundedFilled({ x - knob, middle - knob, 2 * knob, 2 * knob }, knob, ink);
                        if (n.showText)
                        {
                            scratch.clear();
                            writeNumber(scratch, n.live.number, n.decimals >= 0 ? n.decimals : (n.step >= 1 || std::abs(range) >= 20 ? 0 : 2));
                            scratch += n.suffix;
                            drawFitting(dl, f, scratch, { c.right(), y, in.right() - c.right(), line }, ink, Node::Align::End, false);
                        }
                        break;
                    }
                    dl.roundedFilled({ c.x, r.y + px(1), c.w, r.h - px(2) }, (std::min)(px(4), r.h * 0.3f), color(ui::rgba(0, 0, 0, 90)));
                    const f32 a = line * 0.26f, middle = r.y + r.h * 0.5f;
                    const u32 arrows = n.options.size() > 1 ? fill : color(fade(st.text, 0.25f));
                    dl.triangle({ c.x + px(8), middle }, { c.x + px(8) + a, middle - a }, { c.x + px(8) + a, middle + a }, arrows);
                    dl.triangle({ c.right() - px(8), middle }, { c.right() - px(8) - a, middle - a }, { c.right() - px(8) - a, middle + a }, arrows);
                    if (!n.options.empty()) drawFitting(dl, f, n.options[static_cast<usize>(choiceOf(n))], { c.x + px(14) + a, y, c.w - px(28) - 2 * a, line }, ink, Node::Align::Middle, true);
                    break;
                }
                case Kind::Bar:
                {
                    const f32 range = n.highest - n.lowest;
                    const auto part = [&](f32 v) {
                        const f32 t = range > 0 ? std::clamp((v - n.lowest) / range, 0.0f, 1.0f) : 0.0f;
                        const ui::Rect b = r.shrink(edge);
                        switch (n.from)
                        {
                            case Node::From::Right: return ui::Rect{ b.right() - b.w * t, b.y, b.w * t, b.h };
                            case Node::From::Top: return ui::Rect{ b.x, b.y, b.w, b.h * t };
                            case Node::From::Bottom: return ui::Rect{ b.x, b.bottom() - b.h * t, b.w, b.h * t };
                            default: return ui::Rect{ b.x, b.y, b.w * t, b.h };
                        }
                    };
                    const u32 fill = n.tint == 0xFFFFFFFFu ? st.fill : n.tint;
                    if (n.live.late > n.live.shown) dl.roundedFilled(part(n.live.late), (std::max)(0.0f, radius - edge), color(st.fillDelay));
                    dl.roundedFilled(part(n.live.shown), (std::max)(0.0f, radius - edge), color(fill));
                    if (n.showText)
                    {
                        const Fonts::Sized f = fontOf(n);
                        scratch.clear();
                        writeNumber(scratch, std::round(n.live.number), 0);
                        scratch += " / ";
                        writeNumber(scratch, std::round(n.highest), 0);
                        drawFitting(dl, f, scratch, { r.x + px(8), r.y + (r.h - f.lineHeight()) * 0.5f, r.w - px(16), f.lineHeight() }, ink, n.align, false);
                    }
                    break;
                }
                case Kind::Image: drawImage(dl, n, r, color(n.tint)); break;
                case Kind::Thing: drawThing(dl, n, r, color(n.tint)); break;
                case Kind::Map: drawMap(dl, n, r); break;
                case Kind::Marker:
                {
                    const f32 a = (std::max)(5.0f, px(9));
                    const Vec2 c{ r.x + r.w * 0.5f, r.y + r.h * 0.5f };
                    const u32 tone = color(n.tint == 0xFFFFFFFFu ? st.fill : n.tint);
                    if (n.end == index + 1) dl.roundedFilled({ c.x - a * 0.7f, c.y - a * 0.7f, a * 1.4f, a * 1.4f }, a * 0.7f, tone);  // nothing in it: a dot
                    if (n.atEdge && n.arrow)
                    {
                        const Vec2 d = n.edgeWay, s{ -d.y, d.x };
                        const f32 reach = (std::min)(std::abs(d.x) > 1e-4f ? r.w * 0.5f / std::abs(d.x) : 1e9f, std::abs(d.y) > 1e-4f ? r.h * 0.5f / std::abs(d.y) : 1e9f);
                        const Vec2 tip = c + d * (std::max)(reach, a * 2.0f);
                        dl.triangle(tip, tip - d * a * 1.3f + s * a * 0.8f, tip - d * a * 1.3f - s * a * 0.8f, tone);
                    }
                    break;
                }
                default: break;
            }
            if (byKeys && index == focus) dl.roundedRect({ r.x - 1, r.y - 1, r.w + 2, r.h + 2 }, radius + 1, color(st.focused), (std::max)(2.0f, std::round(px(2))));
        }

        static void drawFitting(ui::DrawList& dl, const Fonts::Sized& f, std::string_view s, const ui::Rect& r, u32 color, Node::Align align, bool shorten)
        {
            f32 w = f.measure(s);
            if (shorten && w > r.w + 0.5f)
            {
                const f32 dots = f.measure("...");
                usize fits = 0;
                f32 used = 0;
                for (usize i = 0; i < s.size();)
                {
                    const f32 step = f.font->glyph(ui::nextCodepoint(s, i)).advance * f.scale;
                    if (used + step + dots > r.w) break;
                    used += step;
                    fits = i;
                }
                w = used + dots;
                const f32 x = r.x + (align == Node::Align::Middle ? (r.w - w) * 0.5f : (align == Node::Align::End ? r.w - w : 0.0f));
                drawGlyphs(dl, f, { x, r.y }, s.substr(0, fits), color);
                drawGlyphs(dl, f, { x + used, r.y }, "...", color);
                return;
            }
            drawGlyphs(dl, f, { r.x + (align == Node::Align::Middle ? (r.w - w) * 0.5f : (align == Node::Align::End ? r.w - w : 0.0f)), r.y }, s, color);
        }

        // T26.9: nothing until its first picture is there.
        void drawThing(ui::DrawList& dl, const Node& n, const ui::Rect& r, u32 tint)
        {
            if (n.thing.empty() || !host || !host->assets) return;
            const content::TextureAsset* t = host->assets->texture(content::AssetDatabase::idFromPath(n.thingPath));
            if (t && t->live && t->width > 0 && t->srv != kInvalidIndex) dl.image(r, t->srv | ui::kMipmapped | ui::kColorPicture, { 0, 0 }, { 1, 1 }, tint);
        }

        // The finest mip map that can be shown: short of memory a picture is soft, not gone. -1: nothing yet.
        [[nodiscard]] i32 loadedMip(const content::TextureAsset& t) const { return t.streamSlot == kInvalidIndex ? 0 : (std::min)(host->assets->streamer().residentMip(t.streamSlot), 15); }

        void drawImage(ui::DrawList& dl, const Node& n, const ui::Rect& r, u32 tint)
        {
            const content::TextureAsset* t = n.texture && host && host->assets ? host->assets->texture(n.texture) : nullptr;
            if (!t || t->srv == kInvalidIndex)
            {
                if (n.w->fieldText("texture").empty()) { dl.rectFilled(r, tint); return; }  // no picture: a plain colour
                dl.rectFilled(r, fade(ui::rgba(255, 0, 200), n.alpha * 0.5f));
                dl.line({ r.x, r.y }, { r.right(), r.bottom() }, fade(ui::rgba(0, 0, 0), n.alpha), 2);
                return;
            }
            const i32 finest = loadedMip(*t);
            if (finest < 0) return;  // on its way
            const u32 srv = t->srv | static_cast<u32>(finest) << ui::kFinestShift | ui::kMipmapped | (t->srgb ? ui::kColorPicture : 0u);
            const auto& e = n.nine;  // left, top, right, bottom of the picture, in its own pixels
            if (e[0] + e[1] + e[2] + e[3] <= 0 || t->width == 0 || t->height == 0) { dl.image(r, srv, { 0, 0 }, { 1, 1 }, tint); return; }
            const f32 fit = (std::min)({ 1.0f, r.w / (std::max)(px(e[0] + e[2]), 1e-3f), r.h / (std::max)(px(e[1] + e[3]), 1e-3f) });
            const f32 x[4] = { r.x, r.x + px(e[0]) * fit, r.right() - px(e[2]) * fit, r.right() }, y[4] = { r.y, r.y + px(e[1]) * fit, r.bottom() - px(e[3]) * fit, r.bottom() };
            const f32 u[4] = { 0, e[0] / static_cast<f32>(t->width), 1 - e[2] / static_cast<f32>(t->width), 1 }, v[4] = { 0, e[1] / static_cast<f32>(t->height), 1 - e[3] / static_cast<f32>(t->height), 1 };
            for (u32 j = 0; j < 3; ++j) for (u32 i = 0; i < 3; ++i)
                if (x[i + 1] > x[i] && y[j + 1] > y[j]) dl.image({ x[i], y[j], x[i + 1] - x[i], y[j + 1] - y[j] }, srv, { u[i], v[j] }, { u[i + 1], v[j + 1] }, tint);
        }

        void draw(ui::DrawList& dl)
        {
            for (u32 i = 0; i < nodes.size();)
            {
                Node& n = nodes[i];
                if (!n.shown || n.alpha <= 0.002f || n.clip.w <= 0 || n.clip.h <= 0) { i = n.end; continue; }
                dl.pushClip(n.clip);
                const usize first = dl.vertices.size();
                // Outside of its clip there is nothing to see, but its children can still be inside.
                const ui::Rect seen = (n.moved ? n.world.bounds(n.rect) : n.rect);
                const f32 room = n.kind == Kind::Marker ? px(40) : px(4);
                if (seen.x - room < n.clip.right() && seen.right() + room > n.clip.x && seen.y - room < n.clip.bottom() && seen.bottom() + room > n.clip.y)
                {
                    if (n.moved) dl.pushClip({ -1e9f, -1e9f, 2e9f, 2e9f }, false);  // the vertices move only afterwards
                    drawNode(dl, n, i);
                    if (n.moved)
                    {
                        dl.popClip();
                        for (usize v = first; v < dl.vertices.size(); ++v)
                        {
                            ui::DrawVertex& x = dl.vertices[v];
                            x.pos = n.world.point(x.pos);
                            if (x.texture != kInvalidIndex && (x.texture & ui::kFontTexture)) x.texture |= ui::kSmoothFont;
                        }
                        dl.reclip({ -1e9f, -1e9f, 2e9f, 2e9f }, dl.clip());
                    }
                }
                dl.popClip();
                ++i;
                if (n.kind != Kind::Scroll && n.kind != Kind::List) continue;
                scrolls.push_back(i - 1);
            }
            // The bars of lists lie above their rows.
            for (const u32 s : scrolls)
            {
                const Node& n = nodes[s];
                const ui::Rect b = barOf(n);
                if (b.h <= 0) continue;
                dl.pushClip(n.clip);
                const u32 c = fade(dragged == s ? n.style.fill : ui::rgba(150, 154, 166, 150), n.alpha);
                const ui::Rect at = n.moved ? n.world.bounds(b) : b;
                dl.roundedFilled(at, (std::min)(at.w, at.h) * 0.5f, c);
                dl.popClip();
            }
            scrolls.clear();
        }
        std::vector<u32> scrolls;
    };

    // ---- the outside ---------------------------------------------------------------------
    Runtime::Runtime() : m_impl(std::make_unique<Impl>()) {}
    Runtime::~Runtime() = default;
    Runtime::Runtime(Runtime&&) noexcept = default;
    Runtime& Runtime::operator=(Runtime&&) noexcept = default;

    void Runtime::setSource(std::function<std::optional<std::string>(const std::string&)> read) { m_impl->read = std::move(read); }
    void Runtime::setHost(Host* host) { m_impl->host = host; m_impl->remake = true; }
    Host* Runtime::host() const noexcept { return m_impl->host; }

    bool Runtime::load(content::AssetDatabase& assets, const std::string& path, std::string& error)
    {
        if (!m_impl->read)
            m_impl->read = [&assets](const std::string& p) -> std::optional<std::string> {
                const u64 id = assets.resolve(p, reflect::AssetKind::Script);
                if (const content::ScriptAsset* s = id ? assets.script(id) : nullptr) return s->source;
                return std::nullopt;
            };
        const std::string p = cleanPath(path);
        const std::optional<std::string> text = m_impl->read(p);
        if (!text) { error = std::format("cannot read '{}'", p); return false; }
        return loadText(*text, p, error);
    }

    bool Runtime::loadText(std::string_view text, const std::string& path, std::string& error)
    {
        Impl& im = *m_impl;
        // The same file again, changed: what was scrolled stays where it was.
        std::vector<std::pair<u32, f32>> scrolled;
        if (im.doc.path == cleanPath(path)) for (const Impl::Node& n : im.nodes) if (n.live.scroll > 0 && n.row == kNoRow) scrolled.push_back({ n.id, n.live.scroll });
        im.nodes.clear();
        im.bindings.clear();
        im.sources.clear();
        im.infos.clear();
        im.playing.clear();
        im.styles.clear();
        im.errors.clear();
        im.focus = im.hovered = im.pressed = im.dragged = im.turned = kNone;
        im.lostAt.reset();
        im.widgetCount = 0;
        im.stats = {};
        im.phase = Impl::Phase::Over;
        im.doc = Document::parse(text, cleanPath(path));
        im.errors = im.doc.errors;
        if (!im.doc.raw.isObject() || !im.doc.raw["root"].isObject()) { error = im.errors.empty() ? std::format("{}: no interface", path) : im.errors.front(); im.fileErrors = im.errors.size(); return false; }
        const u32 table = im.addStyles(im.doc);
        std::vector<std::string> open{ im.doc.path };
        im.expand(im.doc.root, im.doc.path, table, open);
        // Numbers of nested files begin at 1 like those of this one: they get new ones, and stand for the widget that nests them.
        u32 next = 1;
        im.doc.root.walk([&](const Widget& w, u32) { next = (std::max)(next, w.kind == Kind::Nested ? w.id + 1 : w.id + 1); return w.kind != Kind::Nested; });
        const std::function<void(Widget&, u32)> number = [&](Widget& w, u32 owner) {
            if (owner) w.id = next++;
            w.owner = owner ? owner : w.id;
            for (Widget& c : w.children) number(c, owner ? owner : (w.kind == Kind::Nested ? w.id : 0));
        };
        number(im.doc.root, 0);
        // What it shows until somebody sets it: "parameters": { "page": 0 }.
        for (const auto& [name, value] : im.doc.raw["parameters"].asObject()) im.parameters.set(name, fromJson(value));
        im.readTracks();
        im.fileErrors = im.errors.size();
        im.makeNodes();
        for (const auto& [id, scroll] : scrolled) if (const u32 n = im.nodeOf(id, kNoRow); n != kNone) im.nodes[n].live.scroll = scroll;
        im.stats.widgets = static_cast<u32>(im.nodes.size());
        open.clear();
        this->open();
        error = im.errors.empty() ? std::string{} : im.errors.front();
        return true;
    }

    void Runtime::resize(f32 width, f32 height, f32)
    {
        Impl& im = *m_impl;
        const f32 w = std::clamp(width, 1.0f, 100000.0f), h = std::clamp(height, 1.0f, 100000.0f);
        if (im.width == w && im.height == h) return;
        im.width = w; im.height = h;
        im.dirty = true;
    }
    void Runtime::setOrigin(f32 x, f32 y)
    {
        if (m_impl->origin.x == x && m_impl->origin.y == y) return;
        m_impl->origin = { x, y };
        m_impl->dirty = true;
    }
    f32 Runtime::layoutScale() const noexcept { return m_impl->scale; }

    void Runtime::update(const platform::InputState* input, f32 dt, Fonts& fonts)
    {
        Impl& im = *m_impl;
        if (im.phase == Impl::Phase::Over || im.nodes.empty()) return;
        const f64 begin = nowMs();
        if (im.width <= 0) { im.width = 1280; im.height = 720; }
        im.fonts = &fonts;
        im.clock += dt;
        im.seenInput = input ? input : (im.host ? im.host->input : nullptr);
        for (const Impl::Node& n : im.nodes) if (n.kind == Kind::List && n.rowsSeen != im.rowsOf(n)->rows.size()) im.remake = true;
        if (const u32 now = game::texts().revision(); std::exchange(im.language, now) != now) im.remake = true;  // T25.10
        if (const f32 now = im.textScale(); std::exchange(im.textScaleSeen, now) != now) im.remake = true;
        if (im.remake) { im.makeNodes(); im.stats.widgets = static_cast<u32>(im.nodes.size()); }
        if (std::exchange(im.tellOpened, false)) im.fire(0, "opened");
        im.runBindings();
        if (!im.letters.empty()) { fonts.need(im.letters); im.letters.clear(); }
        if (im.dirty) im.layout();
        im.animate(dt);
        im.settle(dt);
        if (input && im.phase == Impl::Phase::Open)
        {
            im.takeInput(*input, dt);
            if (im.dirty) { im.layout(); im.settle(0); }  // scrolled: seen in the same frame
        }
        else if (!input) im.hovered = im.pressed = im.dragged = im.turned = kNone;
        for (Impl::Node& n : im.nodes) if (n.kind == Kind::Map && n.shown) im.lookAtMap(n);  // T26.15
        for (u32 i = 0; i < im.nodes.size(); ++i)
            if (Impl::Node& n = im.nodes[i]; n.kind == Kind::Thing && i != im.turned && n.turnSpeed != 0) n.live.turn = std::fmod(n.live.turn + n.turnSpeed * dt, 360.0f);
        if (im.phase == Impl::Phase::Closing && std::none_of(im.playing.begin(), im.playing.end(), [](const Impl::Playing& p) { return p.name == "close" && p.t <= p.track->time; })) im.phase = Impl::Phase::Over;
        im.stats.updateMs = nowMs() - begin;
        im.stats.errors = static_cast<u32>(im.errors.size()) + static_cast<u32>(std::count_if(im.infos.begin(), im.infos.end(), [](const BindingInfo& b) { return !b.ok; }));
    }

    void Runtime::draw(ui::Context& ui)
    {
        Impl& im = *m_impl;
        if (im.phase == Impl::Phase::Over || !im.fonts || im.dirty) return;
        const f64 begin = nowMs();
        im.draw(ui.draw());
        im.stats.drawMs = nowMs() - begin;
    }

    void Runtime::open()
    {
        Impl& im = *m_impl;
        if (im.phase == Impl::Phase::Open || im.nodes.empty()) return;
        im.phase = Impl::Phase::Open;
        std::erase_if(im.playing, [&](const Impl::Playing& p) { im.nodes[p.node].effect = {}; return p.name == "close"; });
        im.enterHeld = im.backHeld = true;  // the key that opened it is not meant for it
        im.dirty = im.tellOpened = true;
        (void)im.play("open");
    }
    void Runtime::close() { m_impl->beginClosing(); }
    bool Runtime::isOpen() const noexcept { return m_impl->phase == Impl::Phase::Open; }
    bool Runtime::isOver() const noexcept { return m_impl->phase == Impl::Phase::Over; }
    bool Runtime::play(std::string_view track) { return m_impl->play(track); }
    Document& Runtime::document() noexcept { return m_impl->doc; }
    const Document& Runtime::document() const noexcept { return m_impl->doc; }
    const std::vector<Placed>& Runtime::placed() const
    {
        Impl& im = *m_impl;
        if (im.placedFresh) return im.placed;
        im.placed.clear();
        for (const Impl::Node& n : im.nodes) im.placed.push_back({ n.id, n.row, n.w->owner, n.w->kind, n.moved ? n.world.bounds(n.rect) : n.rect, n.clip, n.shown, n.rect });
        im.placedFresh = true;
        return im.placed;
    }
    const Placed* Runtime::placedOf(u32 widgetId, u32 row) const
    {
        for (const Placed& p : placed()) if (p.widgetId == widgetId && (p.row == row || row == kNoRow)) return &p;
        return nullptr;
    }
    ui::Rect Runtime::insideOf(u32 widgetId, u32 row) const
    {
        Impl& im = *m_impl;
        if (widgetId == 0) return im.safeRect();
        const u32 i = im.nodeOf(widgetId, row);
        if (i == kNone) return {};
        const Impl::Node& n = im.nodes[i];
        const auto& p = n.style.padding;
        return { n.rect.x + im.px(p[0]), n.rect.y + im.px(p[1]), (std::max)(0.0f, n.rect.w - im.px(p[0] + p[2])), (std::max)(0.0f, n.rect.h - im.px(p[1] + p[3])) };
    }
    const Style* Runtime::styleOf(u32 widgetId) const { const u32 n = m_impl->nodeOf(widgetId, kNoRow); return n == kNone ? nullptr : &m_impl->nodes[n].style; }
    std::vector<std::string> Runtime::styleNames() const
    {
        std::vector<std::string> names;
        if (!m_impl->styles.empty()) for (const auto& [name, s] : m_impl->styles.front()) names.push_back(name);
        return names;
    }
    const std::vector<BindingInfo>& Runtime::bindings() const noexcept { return m_impl->infos; }
    const std::vector<std::string>& Runtime::errors() const noexcept { return m_impl->errors; }
    u32 Runtime::focused() const noexcept { return m_impl->focus == kNone ? 0 : m_impl->nodes[m_impl->focus].id; }
    u32 Runtime::focusedRow() const noexcept { return m_impl->focus == kNone ? kNoRow : m_impl->nodes[m_impl->focus].row; }
    void Runtime::focus(u32 widgetId, u32 row) { if (const u32 n = m_impl->nodeOf(widgetId, row); n != kNone && m_impl->canFocus(n)) { m_impl->setFocus(n); m_impl->reveal(n); } }
    std::string Runtime::valueText(u32 id, u32 row) const { const u32 n = m_impl->nodeOf(id, row); return n == kNone ? std::string() : m_impl->nodes[n].text; }
    f32 Runtime::valueNumber(u32 id, u32 row) const { const u32 n = m_impl->nodeOf(id, row); return n == kNone ? 0.0f : m_impl->nodes[n].live.number; }
    bool Runtime::valueFlag(u32 id, u32 row) const { const u32 n = m_impl->nodeOf(id, row); return n != kNone && m_impl->nodes[n].live.checked; }
    i32 Runtime::valueIndex(u32 id, u32 row) const { const u32 n = m_impl->nodeOf(id, row); return n == kNone ? 0 : m_impl->nodes[n].live.choice; }
    MapView Runtime::mapView(u32 id) const
    {
        const u32 i = m_impl->nodeOf(id, kNoRow);
        if (i == kNone || m_impl->nodes[i].kind != Kind::Map || !m_impl->host || !m_impl->host->scene) return {};
        const Impl::Node& n = m_impl->nodes[i];
        MapView v{ n.middle, n.across, n.mapAngle, static_cast<u32>(n.marks.size()), {} };
        if (n.under < n.marks.size() && m_impl->host->scene->isValid(n.marks[n.under].of)) v.under = m_impl->host->scene->name(n.marks[n.under].of);
        return v;
    }
    Vec2 Runtime::onMap(u32 id, f64 x, f64 z) const { const u32 i = m_impl->nodeOf(id, kNoRow); return i == kNone ? Vec2{} : m_impl->mapPoint(m_impl->nodes[i], x, z); }
    game::Facts& Runtime::parameters() noexcept { return m_impl->parameters; }
    void Runtime::setParameter(std::string_view name, game::FactValue value) { m_impl->parameters.set(name, std::move(value)); }
    const Runtime::Stats& Runtime::stats() const noexcept { return m_impl->stats; }

    // ---- Screens -------------------------------------------------------------------------
    std::string interfacePath(std::string_view name)
    {
        std::string p = cleanPath(std::string(name));
        if (p.empty()) return p;
        if (!p.ends_with(kExtension)) p += kExtension;
        return p.find('/') == std::string::npos ? "Content/Interface/" + p : p;
    }

    Runtime* Screens::open(const std::string& name)
    {
        const std::string path = interfacePath(name);
        if (Runtime* r = find(path)) { r->open(); return r; }
        auto r = std::make_unique<Runtime>();
        if (read) r->setSource(read);
        r->setHost(&host);
        std::string error;
        const bool ok = host.assets ? r->load(*host.assets, path, error) : false;
        if (!ok) { ACH_LOG_WARN("Interface", "'{}' cannot be shown: {}", path, error.empty() ? "no assets" : error); return nullptr; }
        for (const std::string& e : r->errors()) ACH_LOG_WARN("Interface", "{}", e);
        m_entries.push_back({ std::move(r), path });
        return m_entries.back().runtime.get();
    }

    Runtime* Screens::openText(const std::string& name, std::string_view text)
    {
        auto r = std::make_unique<Runtime>();
        if (read) r->setSource(read);
        r->setHost(&host);
        const std::string path = interfacePath(name);
        std::string error;
        if (!r->loadText(text, path, error)) { ACH_LOG_WARN("Interface", "'{}' cannot be shown: {}", path, error); return nullptr; }
        std::erase_if(m_entries, [&](const Entry& e) { return e.path == path; });
        m_entries.push_back({ std::move(r), path });
        return m_entries.back().runtime.get();
    }

    Runtime* Screens::find(std::string_view name) noexcept
    {
        const std::string path = interfacePath(name);
        for (Entry& e : m_entries) if (e.path == path) return e.runtime.get();
        return nullptr;
    }
    Runtime* Screens::top() const noexcept
    {
        for (usize i = m_entries.size(); i-- > 0;) if (m_entries[i].runtime->isOpen() && m_entries[i].runtime->document().takesInput) return m_entries[i].runtime.get();
        return nullptr;
    }
    bool Screens::close(std::string_view path)
    {
        Runtime* r = path.empty() ? top() : find(path);
        if (r) r->close();
        return r != nullptr;
    }
    void Screens::clear() { m_entries.clear(); }
    Screens::Totals Screens::totals() const noexcept
    {
        Totals t;
        for (const Entry& e : m_entries) { t.widgets += e.runtime->stats().widgets; t.bindings += e.runtime->stats().bindings; }
        return t;
    }
    bool Screens::pausesGame() const noexcept { return std::any_of(m_entries.begin(), m_entries.end(), [](const Entry& e) { return e.runtime->isOpen() && e.runtime->document().pausesGame; }); }
    bool Screens::takesInput() const noexcept { return top() != nullptr; }
    bool Screens::showsMouse() const noexcept { return std::any_of(m_entries.begin(), m_entries.end(), [](const Entry& e) { return e.runtime->isOpen() && e.runtime->document().showsMouse; }); }

    void Screens::update(const platform::InputState* input, f32 dt, Fonts& fonts)
    {
        host.input = input;
        std::erase_if(m_entries, [](const Entry& e) { return e.runtime->isOver(); });
        const Runtime* taker = top();
        const usize count = m_entries.size();  // an action can open more: they begin with the next frame
        for (usize i = 0; i < count; ++i)
        {
            Runtime* r = m_entries[i].runtime.get();  // the entries move when one is added, the screens do not
            r->resize(m_width, m_height, m_dpi);
            r->setOrigin(m_x, m_y);
            r->update(r == taker ? input : nullptr, dt, fonts);
        }
        for (usize i = count; i < m_entries.size(); ++i)
        {
            m_entries[i].runtime->resize(m_width, m_height, m_dpi);
            m_entries[i].runtime->setOrigin(m_x, m_y);
            m_entries[i].runtime->update(nullptr, 0.0f, fonts);
        }
        for (Entry& e : m_entries)
            if (!std::exchange(e.told, true)) for (const BindingInfo& b : e.runtime->bindings()) if (b.broken) ACH_LOG_WARN("Interface", "{}: {}", e.path, b.error);
    }
    void Screens::live(std::vector<render::ThingWish>& things, std::vector<u64>& seen) const { for (const Entry& e : m_entries) e.runtime->live(things, seen); }

    void Runtime::live(std::vector<render::ThingWish>& things, std::vector<u64>& seen) const
    {
        const Impl& im = *m_impl;
        if (im.phase == Impl::Phase::Over) return;
        for (const Impl::Node& n : im.nodes)
        {
            if (n.kind == Kind::Image && n.texture && n.shown && im.host && im.host->assets)
                if (const content::TextureAsset* t = im.host->assets->texture(n.texture); t && t->live) seen.push_back(n.texture);
            if (n.kind != Kind::Thing || !n.shown || n.alpha <= 0.002f || n.rect.w < 1 || n.rect.h < 1) continue;
            const auto in10 = [](f32 v) { return std::round(v * 10.0f) / 10.0f; };  // a tenth of a degree: standing still costs nothing
            things.push_back({ n.thingPath, n.thing, n.material, static_cast<u32>(std::round(n.rect.w)), static_cast<u32>(std::round(n.rect.h)), in10(n.turn + n.live.turn), in10(n.tilt + n.live.tilt), n.zoom, n.light });
        }
    }

    void Screens::draw(ui::Context& ui) { for (Entry& e : m_entries) e.runtime->draw(ui); }

    // =================================================================================
    std::vector<u64> interfaceTextures(content::AssetDatabase& assets)
    {
        std::vector<u64> out;
        for (const u64 id : std::vector<u64>(assets.scripts()))
        {
            const content::ScriptAsset* s = assets.script(id);
            if (!s || !isInterfacePath(s->path)) continue;
            const Document d = Document::parse(s->source, s->path);
            d.root.walk([&](const Widget& w, u32) {
                const std::string t = cleanPath(w.fieldText("texture"));
                if (w.kind != Kind::Image || t.empty()) return true;
                const std::string beside = (std::filesystem::path(s->path).parent_path() / t).lexically_normal().generic_string();
                const u64 texture = assets.resolve(t.starts_with("Content/") || t.find("://") != std::string::npos ? t : beside, reflect::AssetKind::Texture);
                if (texture && assets.texture(texture)) out.push_back(texture);
                return true;
            });
        }
        return out;
    }
}
