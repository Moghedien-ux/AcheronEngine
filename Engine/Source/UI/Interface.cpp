#include <Acheron/UI/Interface.h>

#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Game/Facts.h>
#include <Acheron/Platform/AppWindow.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/Scene.h>

#include <algorithm>
#include <cmath>
#include <chrono>
#include <filesystem>
#include <format>
#include <limits>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace acheron::achui
{
    namespace
    {
        [[nodiscard]] f32 clampFinite(f64 v, f32 fallback, f32 lo = -100000.0f, f32 hi = 100000.0f)
        {
            const f64 d = static_cast<f64>(v);
            if (!std::isfinite(d)) return fallback;
            return std::clamp(static_cast<f32>(d), lo, hi);
        }

        [[nodiscard]] JsonValue::Object objectOf(const JsonValue& j) { return j.isObject() ? j.asObject() : JsonValue::Object{}; }

        [[nodiscard]] JsonValue::Array pairJson(f32 a, f32 b)
        {
            return { JsonValue(a), JsonValue(b) };
        }
        [[nodiscard]] JsonValue::Array quadJson(f32 a, f32 b, f32 c, f32 d)
        {
            return { JsonValue(a), JsonValue(b), JsonValue(c), JsonValue(d) };
        }

        // [x, y] or [left, top, right, bottom]
        void readAnchors(const JsonValue& j, Vec2& mn, Vec2& mx)
        {
            if (!j.isArray()) return;
            const JsonValue::Array& a = j.asArray();
            if (a.size() >= 4)
            {
                mn = { clampFinite(a[0].asNumber(), mn.x, -100.0f, 100.0f), clampFinite(a[1].asNumber(), mn.y, -100.0f, 100.0f) };
                mx = { clampFinite(a[2].asNumber(), mx.x, -100.0f, 100.0f), clampFinite(a[3].asNumber(), mx.y, -100.0f, 100.0f) };
            }
            else if (a.size() >= 2)
            {
                mn = { clampFinite(a[0].asNumber(), mn.x), clampFinite(a[1].asNumber(), mn.y) };
                mx = mn;
            }
        }
        void readOffsets(const JsonValue& j, std::array<f32, 4>& o)
        {
            if (!j.isArray()) return;
            const JsonValue::Array& a = j.asArray();
            if (a.size() >= 4) for (u32 i = 0; i < 4; ++i) o[i] = clampFinite(a[i].asNumber(), o[i]);
            else if (a.size() >= 2) { o[0] = clampFinite(a[0].asNumber(), o[0]); o[1] = clampFinite(a[1].asNumber(), o[1]); o[2] = o[0]; o[3] = o[1]; }
        }
        void readVec2(const JsonValue& j, Vec2& v)
        {
            if (!j.isArray()) return;
            const JsonValue::Array& a = j.asArray();
            if (a.size() >= 2) v = { clampFinite(a[0].asNumber(), v.x), clampFinite(a[1].asNumber(), v.y) };
        }

        // Brackets outside of strings; the JSON parser recurses, so an absurd nesting is refused first.
        [[nodiscard]] u32 nestingDepth(std::string_view text) noexcept
        {
            u32 depth = 0, most = 0;
            bool inString = false, escape = false;
            for (const char c : text)
            {
                if (inString)
                {
                    if (escape) escape = false;
                    else if (c == '\\') escape = true;
                    else if (c == '"') inString = false;
                    continue;
                }
                if (c == '"') inString = true;
                else if (c == '{' || c == '[') most = (std::max)(most, ++depth);
                else if ((c == '}' || c == ']') && depth > 0) --depth;
            }
            return most;
        }

        [[nodiscard]] std::string shortText(std::string_view s, usize n = 40)
        {
            return s.size() <= n ? std::string(s) : std::string(s.substr(0, n)) + "...";
        }
    }

    // =================================================================================
    // Names
    // =================================================================================
    const char* kindName(Kind k) noexcept
    {
        static constexpr const char* kNames[] = { "panel", "row", "column", "grid", "overlay", "scroll", "image", "text", "button",
                                                 "bar", "checkbox", "slider", "choice", "list", "spacer", "marker", "nested", "thing", "map" };
        const u32 i = static_cast<u32>(k);
        return i < static_cast<u32>(Kind::Count) ? kNames[i] : "panel";
    }

    bool kindFromName(std::string_view name, Kind& out) noexcept
    {
        for (u32 i = 0; i < static_cast<u32>(Kind::Count); ++i)
            if (name == kindName(static_cast<Kind>(i))) { out = static_cast<Kind>(i); return true; }
        return false;
    }

    bool isContainer(Kind k) noexcept
    {
        switch (k)
        {
            case Kind::Panel: case Kind::Row: case Kind::Column: case Kind::Grid: case Kind::Overlay:
            case Kind::Scroll: case Kind::Button: case Kind::List: case Kind::Marker: return true;
            default: return false;
        }
    }

    bool isFocusable(Kind k) noexcept
    {
        switch (k)
        {
            case Kind::Button: case Kind::CheckBox: case Kind::Slider: case Kind::Choice: return true;
            default: return false;
        }
    }

    // =================================================================================
    // Colours
    // =================================================================================
    JsonValue colorJson(u32 color)
    {
        return JsonValue(std::format("#{:02x}{:02x}{:02x}{:02x}", color & 0xFFu, (color >> 8) & 0xFFu, (color >> 16) & 0xFFu, (color >> 24) & 0xFFu));
    }

    u32 parseColor(const JsonValue& value, u32 fallback)
    {
        if (value.isString())
        {
            std::string_view s = value.asString();
            if (!s.empty() && s[0] == '#') s.remove_prefix(1);
            if (s.size() != 6 && s.size() != 8) return fallback;
            u32 parts[4] = { 0, 0, 0, 255 };
            for (usize i = 0; i < s.size() / 2; ++i)
            {
                u32 v = 0;
                for (usize k = 0; k < 2; ++k)
                {
                    const char c = s[i * 2 + k];
                    const u32 d = c >= '0' && c <= '9' ? static_cast<u32>(c - '0')
                                : c >= 'a' && c <= 'f' ? static_cast<u32>(c - 'a' + 10)
                                : c >= 'A' && c <= 'F' ? static_cast<u32>(c - 'A' + 10) : 999u;
                    if (d > 15) return fallback;
                    v = v * 16 + d;
                }
                parts[i] = v;
            }
            return parts[0] | (parts[1] << 8) | (parts[2] << 16) | (parts[3] << 24);
        }
        if (value.isArray())
        {
            const JsonValue::Array& a = value.asArray();
            if (a.size() < 3) return fallback;
            f32 v[4] = { 0, 0, 0, 255 };
            f32 most = 0;
            for (usize i = 0; i < a.size() && i < 4; ++i) { v[i] = a[i].asFloat(i < 3 ? 0.0f : 255.0f); most = (std::max)(most, v[i]); }
            if (most <= 1.0f) for (usize i = 0; i < 4; ++i) v[i] *= 255.0f;
            const auto p = [&](usize i) { return static_cast<u32>(std::clamp(std::lround(v[i]), 0l, 255l)); };
            return p(0) | (p(1) << 8) | (p(2) << 16) | (p(3) << 24);
        }
        return fallback;
    }

    // =================================================================================
    // Styles
    // =================================================================================
    namespace
    {
        struct ColorKey { const char* key; u32 Style::* member; };
        constexpr ColorKey kColors[] = {
            { "background", &Style::background }, { "hovered", &Style::hovered }, { "pressed", &Style::pressed }, { "disabled", &Style::disabled }, { "focused", &Style::focused },
            { "selected", &Style::selected }, { "text", &Style::text }, { "border", &Style::border }, { "fill", &Style::fill }, { "fillDelay", &Style::fillDelay } };
        struct NumberKey { const char* key; f32 Style::* member; f32 least, most; };
        constexpr NumberKey kNumbers[] = { { "borderWidth", &Style::borderWidth, 0, 20 }, { "fontSize", &Style::fontSize, 1, 300 }, { "spacing", &Style::spacing, 0, 1000 }, { "radius", &Style::radius, 0, 1000 } };

        void readStyle(Style& s, const JsonValue& json, const char* textKey)
        {
            for (const ColorKey& k : kColors) s.*k.member = parseColor(json[k.member == &Style::text ? textKey : k.key], s.*k.member);
            for (const NumberKey& k : kNumbers) if (const JsonValue& v = json[k.key]; v.isNumber()) s.*k.member = clampFinite(v.asNumber(), s.*k.member, k.least, k.most);
            const JsonValue& p = json["padding"];
            const auto side = [&](usize i) { return clampFinite(p[i].asNumber(8), 8, 0.0f, 1000.0f); };
            if (p.isNumber()) s.padding.fill(clampFinite(p.asNumber(), 8, 0.0f, 1000.0f));
            else if (p.isArray() && p.size() >= 4) s.padding = { side(0), side(1), side(2), side(3) };
            else if (p.isArray() && p.size() >= 2) s.padding = { side(0), side(1), side(0), side(1) };
            else if (p.isArray() && p.size() == 1) s.padding.fill(side(0));
        }
    }

    void Style::read(const std::string& styleName, const JsonValue& json)
    {
        name = styleName;
        raw = json;
        readStyle(*this, json, "text");
    }
    void Style::override(const JsonValue& widget) { readStyle(*this, widget, "textColor"); }

    // Only what the file had or what is not as usual: the rest comes from the kind of the widget.
    JsonValue Style::write() const
    {
        static const Style usual{};
        JsonValue::Object o = objectOf(raw);
        for (const ColorKey& k : kColors) if (o.contains(k.key) || this->*k.member != usual.*k.member) o[k.key] = colorJson(this->*k.member);
        for (const NumberKey& k : kNumbers) if (o.contains(k.key) || this->*k.member != usual.*k.member) o[k.key] = JsonValue(this->*k.member);
        if (o.contains("padding") || padding != usual.padding) o["padding"] = JsonValue(quadJson(padding[0], padding[1], padding[2], padding[3]));
        return JsonValue(std::move(o));
    }

    StyleSheet StyleSheet::parse(std::string_view text, const std::string& path)
    {
        StyleSheet out{};
        out.path = path;
        out.name = std::filesystem::path(path).stem().string();
        if (nestingDepth(text) > kMaxNesting)
        {
            out.errors.push_back(std::format("{}: nested too deeply", path));
            return out;
        }
        const auto json = JsonValue::parse(text);
        if (!json || !json->isObject())
        {
            out.errors.push_back(std::format("{}: not readable JSON", path));
            return out;
        }
        out.raw = *json;
        if (const std::string& n = (*json)["name"].asString(); !n.empty()) out.name = n;
        const JsonValue& styles = (*json)["styles"];
        if (styles.isObject())
        {
            for (const auto& [name, value] : styles.asObject())
            {
                Style s{};
                s.read(name, value);
                out.styles.emplace(name, std::move(s));
            }
        }
        return out;
    }

    std::string StyleSheet::write() const
    {
        JsonValue::Object o = objectOf(raw);
        o["format"]  = JsonValue("AcheronStyle");
        o["version"] = JsonValue(kFormatVersion);
        o["name"]    = JsonValue(name);
        JsonValue::Object stylesOut;
        for (const auto& [styleName, s] : styles) stylesOut[styleName] = s.write();
        o["styles"] = JsonValue(std::move(stylesOut));
        return json::write(JsonValue(std::move(o)), true) + "\n";
    }

    // =================================================================================
    // Widgets
    // =================================================================================
    std::string Widget::fieldText(std::string_view key, std::string fallback) const
    {
        const JsonValue& v = raw[key];
        return v.isString() ? v.asString() : fallback;
    }

    f32 Widget::fieldNumber(std::string_view key, f32 fallback) const
    {
        const JsonValue& v = raw[key];
        return v.isNumber() ? clampFinite(v.asNumber(), fallback) : fallback;
    }

    Widget* Widget::find(u32 widgetId) noexcept
    {
        if (id == widgetId) return this;
        for (Widget& c : children) if (Widget* f = c.find(widgetId)) return f;
        return nullptr;
    }
    const Widget* Widget::find(u32 widgetId) const noexcept
    {
        if (id == widgetId) return this;
        for (const Widget& c : children) if (const Widget* f = c.find(widgetId)) return f;
        return nullptr;
    }
    Widget* Widget::findByName(std::string_view widgetName) noexcept
    {
        if (name == widgetName) return this;
        for (Widget& c : children) if (Widget* f = c.findByName(widgetName)) return f;
        return nullptr;
    }

    void Widget::walk(const std::function<bool(Widget&, u32)>& visit, u32 depth)
    {
        if (!visit(*this, depth)) return;
        for (Widget& c : children) c.walk(visit, depth + 1);
    }
    void Widget::walk(const std::function<bool(const Widget&, u32)>& visit, u32 depth) const
    {
        if (!visit(*this, depth)) return;
        for (const Widget& c : children) c.walk(visit, depth + 1);
    }

    // =================================================================================
    // Document
    // =================================================================================
    namespace
    {
        struct ParseState
        {
            u32& nextId;
            std::vector<std::string>& errors;
            std::unordered_set<u32>& seen;
            std::string path;
        };

        [[nodiscard]] Widget placeholder(ParseState& st, const std::string& name, const std::string& why, const JsonValue* original = nullptr)
        {
            st.errors.push_back(std::format("{}: {}", st.path, why));
            Widget w{};
            w.id = st.nextId++;
            while (st.seen.contains(w.id)) w.id = st.nextId++;
            st.seen.insert(w.id);
            w.kind = Kind::Panel;
            w.name = name;
            w.visible = true;
            w.anchorsMin = { 0, 0 };
            w.anchorsMax = { 1, 1 };
            w.size = { 0, 0 };
            w.raw = JsonValue::Object{
                { "type", JsonValue("panel") }, { "name", JsonValue(name) }, { "placeholder", JsonValue(why) },
                { "anchors", JsonValue(quadJson(0, 0, 1, 1)) }, { "border", JsonValue("#ff5050") }, { "borderWidth", JsonValue(2) },
            };
            // Saved as it was: it may come from a newer editor.
            if (original) { JsonValue::Object o = w.raw.asObject(); o["original"] = *original; w.raw = JsonValue(std::move(o)); }
            return w;
        }

        [[nodiscard]] Widget parseWidget(const JsonValue& json, u32 depth, ParseState& st)
        {
            if (depth > kMaxDepth) return placeholder(st, "Too Deep", std::format("widgets are nested deeper than {}", kMaxDepth), &json);
            if (!json.isObject()) return placeholder(st, "Not a Widget", "a widget must be a JSON object", &json);

            Kind kind{};
            const std::string type = json["type"].asString();
            if (!kindFromName(type, kind))
                return placeholder(st, type.empty() ? "No Type" : type, std::format("unknown widget type '{}'", shortText(type)), &json);

            Widget w{};
            w.kind = kind;
            w.raw = json;
            w.id = json["id"].asUint(0);
            if (w.id == 0 || st.seen.contains(w.id)) w.id = st.nextId++;
            st.nextId = (std::max)(st.nextId, w.id + 1);
            st.seen.insert(w.id);
            w.name = json["name"].asString();
            if (w.name.empty()) w.name = std::format("{}{}", kindName(kind), w.id);

            readAnchors(json["anchors"], w.anchorsMin, w.anchorsMax);
            readOffsets(json["offsets"], w.offsets);
            readVec2(json["pivot"], w.pivot);
            readVec2(json["size"], w.size);
            w.size.x = (std::max)(0.0f, w.size.x);
            w.size.y = (std::max)(0.0f, w.size.y);
            if (json.contains("transform"))
            {
                const JsonValue& t = json["transform"];
                readVec2(t["translate"], w.translate);
                readVec2(t["scale"], w.scale);
                w.rotation = clampFinite(t["rotation"].asNumber(0.0), 0.0f, -100000.0f, 100000.0f);
            }
            w.visible  = json["visible"].asBool(true);
            w.enabled  = json["enabled"].asBool(true);
            w.opacity  = clampFinite(json["opacity"].asNumber(1.0), 1.0f, 0.0f, 1.0f);
            w.style    = json["style"].asString();

            const JsonValue& bindings = json["bindings"];
            if (bindings.isObject())
                for (const auto& [target, value] : bindings.asObject())
                    if (value.isString() && !value.asString().empty()) w.bindings.emplace(target, value.asString());
                    else st.errors.push_back(std::format("{}: widget '{}': binding '{}' is not text", st.path, w.name, target));
            const JsonValue& events = json["events"];
            if (events.isObject())
                for (const auto& [trigger, value] : events.asObject())
                    if (value.isString() && !value.asString().empty()) w.events.emplace(trigger, value.asString());
                    else st.errors.push_back(std::format("{}: widget '{}': event '{}' is not text", st.path, w.name, trigger));

            const JsonValue& kids = json["children"];
            if (kids.isArray() && !kids.asArray().empty())
            {
                JsonValue::Object own = json.asObject();  // they are in `children`, not once more in here
                own.erase("children");
                w.raw = JsonValue(std::move(own));
                if (!isContainer(kind)) st.errors.push_back(std::format("{}: '{}' is a {} and cannot have children; they are drawn over it", st.path, w.name, kindName(kind)));
                for (const JsonValue& child : kids.asArray()) w.children.push_back(parseWidget(child, depth + 1, st));
            }
            return w;
        }
    }

    Document Document::parse(std::string_view text, const std::string& path, std::string* error)
    {
        Document d{};
        d.path = path;
        d.name = std::filesystem::path(path).stem().string();
        if (nestingDepth(text) > kMaxNesting)
        {
            const std::string why = std::format("{}: nested too deeply (more than {} brackets)", path, kMaxNesting);
            d.errors.push_back(why);
            if (error) *error = why;
            std::unordered_set<u32> seen;
            ParseState st{ d.nextId, d.errors, seen, path };
            d.root = placeholder(st, "Damaged", why);
            d.errors.pop_back();  // said already
            return d;
        }
        const auto json = JsonValue::parse(text);
        if (!json)
        {
            const std::string why = std::format("{}: not readable JSON", path);
            d.errors.push_back(why);
            if (error) *error = why;
            d.root = Widget{};
            d.root.kind = Kind::Panel;
            d.root.name = "Damaged";
            d.root.id = d.nextId++;
            d.root.raw = JsonValue::Object{ { "type", JsonValue("panel") }, { "name", JsonValue("Damaged") }, { "placeholder", JsonValue(why) } };
            return d;
        }
        d.raw = *json;
        if (!(*json)["name"].asString().empty()) d.name = (*json)["name"].asString();
        readVec2((*json)["reference"], d.reference);
        d.reference.x = (std::max)(1.0f, d.reference.x);
        d.reference.y = (std::max)(1.0f, d.reference.y);
        readVec2((*json)["safeArea"], d.safeArea);
        d.safeArea = { (std::max)(0.0f, d.safeArea.x), (std::max)(0.0f, d.safeArea.y) };
        d.pausesGame  = (*json)["pausesGame"].asBool(false);
        d.takesInput  = (*json)["takesInput"].asBool(false);
        d.showsMouse  = (*json)["showsMouse"].asBool(false);
        d.closeOnBack = (*json)["closeOnBack"].asBool(true);
        d.subtitle    = (*json)["subtitle"].asBool(false);
        d.styleSheet = (*json)["styleSheet"].asString();
        const JsonValue& styles = (*json)["styles"];
        if (styles.isObject())
            for (const auto& [name, value] : styles.asObject())
            {
                Style s{};
                s.read(name, value);
                d.styles.emplace(name, std::move(s));
            }

        std::unordered_set<u32> seen;
        ParseState st{ d.nextId, d.errors, seen, path };
        const JsonValue& root = (*json)["root"];
        if (root.isObject()) d.root = parseWidget(root, 0, st);
        else
        {
            d.errors.push_back(std::format("{}: there is no root widget", path));
            d.root = Widget{};
            d.root.id = d.nextId++;
            d.root.kind = Kind::Panel;
            d.root.name = "Damaged";
            d.root.anchorsMax = { 1, 1 };
            d.root.raw = JsonValue::Object{ { "type", JsonValue("panel") }, { "name", JsonValue("Damaged") } };
        }
        if (error) *error = d.errors.empty() ? std::string{} : d.errors.front();
        return d;
    }

    namespace
    {
        [[nodiscard]] JsonValue writeWidgetJson(const Widget& w)
        {
            if (w.raw.contains("original")) return w.raw["original"];
            JsonValue::Object o = objectOf(w.raw);
            const auto is = [](Vec2 v, f32 x, f32 y) { return v.x == x && v.y == y; };
            const auto put = [&](const char* key, bool usual, JsonValue v) { if (!usual || o.contains(key)) o[key] = std::move(v); };
            o["type"] = JsonValue(kindName(w.kind));
            o["id"]   = JsonValue(w.id);
            o["name"] = JsonValue(w.name);
            put("anchors", is(w.anchorsMin, 0, 0) && is(w.anchorsMax, 0, 0), JsonValue(quadJson(w.anchorsMin.x, w.anchorsMin.y, w.anchorsMax.x, w.anchorsMax.y)));
            put("offsets", w.offsets == std::array<f32, 4>{}, JsonValue(quadJson(w.offsets[0], w.offsets[1], w.offsets[2], w.offsets[3])));
            put("pivot", is(w.pivot, 0, 0), JsonValue(pairJson(w.pivot.x, w.pivot.y)));
            put("size", is(w.size, 0, 0), JsonValue(pairJson(w.size.x, w.size.y)));
            put("visible", w.visible, JsonValue(w.visible));
            put("enabled", w.enabled, JsonValue(w.enabled));
            put("opacity", w.opacity == 1.0f, JsonValue(w.opacity));
            put("transform", is(w.translate, 0, 0) && is(w.scale, 1, 1) && w.rotation == 0.0f, JsonValue(JsonValue::Object{
                { "translate", JsonValue(pairJson(w.translate.x, w.translate.y)) },
                { "scale", JsonValue(pairJson(w.scale.x, w.scale.y)) },
                { "rotation", JsonValue(w.rotation) },
            }));
            if (w.style.empty()) o.erase("style");
            else o["style"] = JsonValue(w.style);
            if (w.bindings.empty() && !w.raw.contains("bindings")) o.erase("bindings");
            else
            {
                JsonValue::Object b;
                for (const auto& [target, source] : w.bindings) b[target] = JsonValue(source);
                o["bindings"] = JsonValue(std::move(b));
            }
            if (w.events.empty() && !w.raw.contains("events")) o.erase("events");
            else
            {
                JsonValue::Object e;
                for (const auto& [trigger, action] : w.events) e[trigger] = JsonValue(action);
                o["events"] = JsonValue(std::move(e));
            }
            if (w.children.empty() && !w.raw.contains("children")) o.erase("children");
            else
            {
                JsonValue::Array kids;
                kids.reserve(w.children.size());
                for (const Widget& c : w.children) kids.push_back(writeWidgetJson(c));
                o["children"] = JsonValue(std::move(kids));
            }
            return JsonValue(std::move(o));
        }
    }

    std::string Document::write() const
    {
        JsonValue::Object o = objectOf(raw);
        o["format"]    = JsonValue("AcheronInterface");
        o["version"]   = JsonValue(kFormatVersion);
        o["name"]      = JsonValue(name);
        o["reference"] = JsonValue(pairJson(reference.x, reference.y));
        o["safeArea"]  = JsonValue(pairJson(safeArea.x, safeArea.y));
        const auto flag = [&](const char* key, bool value, bool usual) { if (value != usual || o.contains(key)) o[key] = JsonValue(value); };
        flag("pausesGame", pausesGame, false);
        flag("takesInput", takesInput, false);
        flag("showsMouse", showsMouse, false);
        flag("closeOnBack", closeOnBack, true);
        flag("subtitle", subtitle, false);
        if (styleSheet.empty()) o.erase("styleSheet");
        else o["styleSheet"] = JsonValue(styleSheet);
        if (styles.empty()) o.erase("styles");
        else
        {
            JsonValue::Object s;
            for (const auto& [styleName, style] : styles) s[styleName] = style.write();
            o["styles"] = JsonValue(std::move(s));
        }
        o["root"] = writeWidgetJson(root);
        return json::write(JsonValue(std::move(o)), true) + "\n";
    }

    u32 Document::widgetCount() const
    {
        u32 n = 0;
        root.walk([&](const Widget&, u32) { ++n; return true; });
        return n;
    }

    Widget* Document::find(u32 widgetId) noexcept { return root.find(widgetId); }
    const Widget* Document::find(u32 widgetId) const noexcept { return root.find(widgetId); }
    Widget* Document::findByName(std::string_view widgetName) noexcept { return root.findByName(widgetName); }

    std::vector<std::string> Document::collectErrors() const
    {
        std::vector<std::string> out = errors;
        root.walk([&](const Widget& w, u32) {
            if (w.raw.contains("placeholder")) out.push_back(std::format("{}: widget '{}': {}", path, w.name, w.raw["placeholder"].asString()));
            return true;
        });
        return out;
    }

    // =================================================================================
    // New assets
    // =================================================================================
    JsonValue defaultWidget(Kind kind, const std::string& name, u32 id)
    {
        JsonValue::Object o{ { "type", JsonValue(kindName(kind)) }, { "id", JsonValue(id) }, { "name", JsonValue(name) }, { "offsets", JsonValue(quadJson(40, 40, 40, 40)) } };
        const auto size = [&](f32 w, f32 h) { o["size"] = JsonValue(pairJson(w, h)); };
        const auto child = [&](const char* text, const char* source) {
            JsonValue::Object c{ { "type", JsonValue("text") }, { "name", JsonValue(std::string("Text")) }, { "text", JsonValue(text) } };
            if (*source) c["bindings"] = JsonValue(JsonValue::Object{ { "text", JsonValue(source) } });
            o["children"] = JsonValue(JsonValue::Array{ JsonValue(std::move(c)) });
        };
        switch (kind)
        {
            case Kind::Panel: size(300, 200); o["background"] = JsonValue("#1e1f23e0"); break;
            case Kind::Row: case Kind::Column: case Kind::Grid: case Kind::Overlay: size(300, 160); o["spacing"] = JsonValue(6.0f); break;
            case Kind::Scroll: size(300, 240); o["spacing"] = JsonValue(6.0f); break;
            case Kind::List:
                size(300, 240);
                o["list"] = JsonValue("");
                o["sample"] = JsonValue(JsonValue::Array{ JsonValue(JsonValue::Object{ { "name", JsonValue("First") } }), JsonValue(JsonValue::Object{ { "name", JsonValue("Second") } }) });
                child("Row", "row.name");
                break;
            case Kind::Text: o["text"] = JsonValue("Text"); o["fontSize"] = JsonValue(18.0f); break;
            case Kind::Button: o["label"] = JsonValue("Button"); break;
            case Kind::Bar: size(240, 20); o["value"] = JsonValue(75.0f); o["max"] = JsonValue(100.0f); break;
            case Kind::CheckBox: o["label"] = JsonValue("Check box"); break;
            case Kind::Slider: size(400, 32); o["label"] = JsonValue("Slider"); o["value"] = JsonValue(0.5f); break;
            case Kind::Choice: size(400, 32); o["label"] = JsonValue("Choice"); o["options"] = JsonValue(JsonValue::Array{ JsonValue("One"), JsonValue("Two") }); break;
            case Kind::Image: size(128, 128); o["texture"] = JsonValue(""); break;
            case Kind::Nested: size(300, 200); o["file"] = JsonValue(""); break;
            case Kind::Map: size(480, 480); o["follow"] = JsonValue("player"); o["metres"] = JsonValue(400.0f); break;
            case Kind::Marker: size(32, 32); o["target"] = JsonValue(""); break;
            case Kind::Thing: size(320, 320); o["thing"] = JsonValue("builtin://mesh/torus"); o["turnSpeed"] = JsonValue(30.0f); break;
            default: break;
        }
        return JsonValue(std::move(o));
    }

    std::string newDocumentText(const std::string& name)
    {
        Document d{};
        d.name = name;
        d.root.kind = Kind::Panel;
        d.root.name = "Root";
        d.root.id = 1;
        d.root.anchorsMax = { 1, 1 };
        return d.write();
    }

    std::string newStyleText()
    {
        StyleSheet s{};
        s.name = "Default";
        JsonValue::Object styles;
        Style button{};
        button.name = "Button";
        button.padding = { 12, 6, 12, 6 };
        styles["Button"] = button.write();
        Style bar{};
        bar.name = "Bar";
        bar.background = ui::rgba(0, 0, 0, 128);
        bar.fill = ui::rgba(208, 80, 48);
        styles["Bar"] = bar.write();
        Style text{};
        text.name = "Text";
        text.background = 0;
        text.padding = { 0, 0, 0, 0 };
        text.borderWidth = 0;
        styles["Text"] = text.write();
        s.raw = JsonValue(JsonValue::Object{ { "format", JsonValue("AcheronStyle") }, { "version", JsonValue(kFormatVersion) }, { "name", JsonValue("Default") }, { "styles", JsonValue(std::move(styles)) } });
        s.styles.clear();
        for (const auto& [n, v] : s.raw["styles"].asObject()) { Style style{}; style.read(n, v); s.styles.emplace(n, std::move(style)); }
        return s.write();
    }

    // ---- files ------------------------------------------------------------------------
    bool isInterfacePath(std::string_view path) noexcept { return path.ends_with(kExtension); }
    bool isStylePath(std::string_view path) noexcept { return path.ends_with(kStyleExtension); }

    u32 scanInterfaceFolder(content::AssetDatabase& assets)
    {
        std::error_code ec;
        const std::string root = assets.contentRoot() + "Content/Interface";
        u32 count = 0;
        for (auto it = std::filesystem::recursive_directory_iterator(root, ec);
             !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec))
        {
            if (!it->is_regular_file()) continue;
            const std::string disk = it->path().generic_string();
            if (!isInterfacePath(disk) && !isStylePath(disk)) continue;
            const std::string rel = assets.contentRoot().empty() ? disk : disk.substr(assets.contentRoot().size());
            (void)assets.resolve(rel, reflect::AssetKind::Script);
            ++count;
        }
        return count;
    }

    // =================================================================================
    // Editor model
    // =================================================================================
    namespace
    {
        void updateLayoutFields(Widget& w)
        {
            const JsonValue& j = w.raw;
            readAnchors(j["anchors"], w.anchorsMin, w.anchorsMax);
            readOffsets(j["offsets"], w.offsets);
            readVec2(j["pivot"], w.pivot);
            readVec2(j["size"], w.size);
            w.size.x = (std::max)(0.0f, w.size.x);
            w.size.y = (std::max)(0.0f, w.size.y);
            w.translate = {};
            w.scale = { 1, 1 };
            w.rotation = 0;
            if (j.contains("transform"))
            {
                readVec2(j["transform"]["translate"], w.translate);
                readVec2(j["transform"]["scale"], w.scale);
                w.rotation = clampFinite(j["transform"]["rotation"].asNumber(0.0), 0.0f, -100000.0f, 100000.0f);
            }
            w.visible = j["visible"].asBool(true);
            w.enabled = j["enabled"].asBool(true);
            w.opacity = clampFinite(j["opacity"].asNumber(1.0), 1.0f, 0.0f, 1.0f);
            w.style = j["style"].asString();
            w.bindings.clear();
            for (const auto& [t, v] : j["bindings"].asObject()) if (v.isString()) w.bindings.emplace(t, v.asString());
            w.events.clear();
            for (const auto& [t, v] : j["events"].asObject()) if (v.isString()) w.events.emplace(t, v.asString());
        }

        void assignIds(Widget& w, u32& next)
        {
            w.id = next++;
            JsonValue::Object o = objectOf(w.raw);
            o["id"] = JsonValue(w.id);
            w.raw = JsonValue(std::move(o));
            for (Widget& c : w.children) assignIds(c, next);
        }

        [[nodiscard]] Widget* parentOf(Widget& root, u32 id)
        {
            for (Widget& c : root.children)
            {
                if (c.id == id) return &root;
                if (Widget* p = parentOf(c, id)) return p;
            }
            return nullptr;
        }
        [[nodiscard]] const Widget* parentOf(const Widget& root, u32 id)
        {
            for (const Widget& c : root.children)
            {
                if (c.id == id) return &root;
                if (const Widget* p = parentOf(c, id)) return p;
            }
            return nullptr;
        }

        void eraseFrom(Widget& parent, u32 id) { std::erase_if(parent.children, [&](const Widget& c) { return c.id == id; }); }
    }

    bool EditorModel::load(std::string_view text, const std::string& path, std::string& error)
    {
        Document d = Document::parse(text, path);
        error = d.errors.empty() ? std::string{} : d.errors.front();
        reset(std::move(d));
        return true;
    }

    void EditorModel::reset(Document document)
    {
        m_doc = std::move(document);
        m_undo.clear();
        m_redo.clear();
        m_gesture = m_gestureKept = false;
        m_selected = m_doc.root.id;
    }

    void EditorModel::snapshot(const char* label)
    {
        if (m_gesture && std::exchange(m_gestureKept, true)) return;
        m_undo.push_back({ label, m_doc.write(), m_selected });
        if (m_undo.size() > 100) m_undo.erase(m_undo.begin());
        m_redo.clear();
    }

    const std::string& EditorModel::undoLabel() const noexcept
    {
        static const std::string none;
        return m_undo.empty() ? none : m_undo.back().label;
    }
    const std::string& EditorModel::redoLabel() const noexcept
    {
        static const std::string none;
        return m_redo.empty() ? none : m_redo.back().label;
    }

    void EditorModel::restore(const std::string& json, u32 selected)
    {
        Document d = Document::parse(json, m_doc.path);
        m_doc = std::move(d);
        m_selected = m_doc.find(selected) ? selected : m_doc.root.id;
    }

    bool EditorModel::undo()
    {
        if (m_undo.empty()) return false;
        m_gesture = false;
        Step step = std::move(m_undo.back());
        m_undo.pop_back();
        m_redo.push_back({ step.label, m_doc.write(), m_selected });
        restore(step.json, step.selected);
        return true;
    }

    bool EditorModel::redo()
    {
        if (m_redo.empty()) return false;
        m_gesture = false;
        Step step = std::move(m_redo.back());
        m_redo.pop_back();
        m_undo.push_back({ step.label, m_doc.write(), m_selected });
        restore(step.json, step.selected);
        return true;
    }

    Widget* EditorModel::parent(u32 widgetId) noexcept
    {
        if (widgetId == m_doc.root.id) return nullptr;
        return parentOf(m_doc.root, widgetId);
    }

    // The widget itself if it can hold others, or the nearest one around it that can.
    Widget* EditorModel::holder(u32 widgetId) noexcept
    {
        Widget* w = m_doc.find(widgetId ? widgetId : m_doc.root.id);
        while (w && !isContainer(w->kind) && w->id != m_doc.root.id) w = parentOf(m_doc.root, w->id);
        return w;
    }

    u32 EditorModel::add(Kind kind, u32 parent)
    {
        Widget* p = holder(parent);
        if (!p) return 0;
        snapshot("Add widget");
        const u32 id = m_doc.nextId++;
        std::unordered_set<u32> seen;
        ParseState st{ m_doc.nextId, m_doc.errors, seen, m_doc.path };
        Widget w = parseWidget(defaultWidget(kind, std::format("{}{}", kindName(kind), id), id), 0, st);
        p->children.push_back(std::move(w));
        m_selected = p->children.back().id;
        return m_selected;
    }

    bool EditorModel::remove(u32 widgetId)
    {
        if (widgetId == m_doc.root.id) return false;
        Widget* parent = parentOf(m_doc.root, widgetId);
        if (!parent) return false;
        snapshot("Delete widget");
        eraseFrom(*parent, widgetId);
        m_selected = parent->id;
        return true;
    }

    bool EditorModel::rename(u32 widgetId, const std::string& name)
    {
        Widget* w = m_doc.find(widgetId);
        if (!w || name.empty() || w->name == name) return false;
        snapshot("Rename widget");
        w->name = name;
        return true;
    }

    bool EditorModel::move(u32 widgetId, u32 newParent, u32 before)
    {
        if (widgetId == m_doc.root.id) return false;
        Widget* w = m_doc.find(widgetId);
        Widget* target = m_doc.find(newParent ? newParent : m_doc.root.id);
        if (!w || !target || before == widgetId || !isContainer(target->kind)) return false;
        for (const Widget* c = target; c; )  // not into itself
        {
            if (c->id == widgetId) return false;
            c = parentOf(m_doc.root, c->id);
        }
        Widget* parent = parentOf(m_doc.root, widgetId);
        if (!parent) return false;
        snapshot("Move widget");
        Widget copy = std::move(*w);
        eraseFrom(*parent, widgetId);
        target = m_doc.find(newParent ? newParent : m_doc.root.id);
        if (!target) return false;
        const auto at = std::find_if(target->children.begin(), target->children.end(), [&](const Widget& c) { return c.id == before; });
        target->children.insert(at, std::move(copy));
        return true;
    }

    bool EditorModel::setField(u32 widgetId, const std::string& key, JsonValue value)
    {
        Widget* w = m_doc.find(widgetId);
        if (!w || key.empty() || (w->raw.contains(key) && json::write(w->raw[key]) == json::write(value))) return false;
        snapshot("Change widget");
        JsonValue::Object o = objectOf(w->raw);
        o[key] = std::move(value);
        w->raw = JsonValue(std::move(o));
        updateLayoutFields(*w);
        return true;
    }

    bool EditorModel::removeField(u32 widgetId, const std::string& key)
    {
        Widget* w = m_doc.find(widgetId);
        if (!w || !w->raw.contains(key)) return false;
        snapshot("Remove field");
        JsonValue::Object o = objectOf(w->raw);
        o.erase(key);
        w->raw = JsonValue(std::move(o));
        updateLayoutFields(*w);
        return true;
    }

    bool EditorModel::setBinding(u32 widgetId, const std::string& target, const std::string& source)
    {
        Widget* w = m_doc.find(widgetId);
        const std::string* had = w && w->bindings.contains(target) ? &w->bindings.find(target)->second : nullptr;
        if (!w || target.empty() || (had ? *had == source : source.empty())) return false;
        snapshot("Change binding");
        JsonValue::Object o = objectOf(w->raw);
        JsonValue::Object b = o.contains("bindings") ? o["bindings"].asObject() : JsonValue::Object{};
        if (source.empty()) b.erase(target); else b[target] = JsonValue(source);
        o["bindings"] = JsonValue(std::move(b));
        w->raw = JsonValue(std::move(o));
        w->bindings[target] = source;
        if (source.empty()) w->bindings.erase(target);
        return true;
    }

    bool EditorModel::removeBinding(u32 widgetId, const std::string& target) { return setBinding(widgetId, target, {}); }

    bool EditorModel::setEvent(u32 widgetId, const std::string& trigger, const std::string& action)
    {
        Widget* w = m_doc.find(widgetId);
        const std::string* had = w && w->events.contains(trigger) ? &w->events.find(trigger)->second : nullptr;
        if (!w || trigger.empty() || (had ? *had == action : action.empty())) return false;
        snapshot("Change event");
        JsonValue::Object o = objectOf(w->raw);
        JsonValue::Object e = o.contains("events") ? o["events"].asObject() : JsonValue::Object{};
        if (action.empty()) e.erase(trigger); else e[trigger] = JsonValue(action);
        o["events"] = JsonValue(std::move(e));
        w->raw = JsonValue(std::move(o));
        if (action.empty()) w->events.erase(trigger); else w->events[trigger] = action;
        return true;
    }
    bool EditorModel::removeEvent(u32 widgetId, const std::string& trigger) { return setEvent(widgetId, trigger, {}); }

    bool EditorModel::setAnchorPreset(u32 widgetId, i32 preset, Vec2 size)
    {
        Widget* w = m_doc.find(widgetId);
        if (!w || preset < 0 || preset > 9) return false;
        snapshot("Anchor preset");
        // 0..8: a point of the parent (top-left, top, top-right, left, middle, right, bottom-left, bottom, bottom-right); 9: all of it.
        static constexpr f32 kAnchors[9][2] = { { 0, 0 }, { 0.5f, 0 }, { 1, 0 }, { 0, 0.5f }, { 0.5f, 0.5f }, { 1, 0.5f }, { 0, 1 }, { 0.5f, 1 }, { 1, 1 } };
        const bool contentX = w->anchorsMax.x <= w->anchorsMin.x && w->offsets[2] <= w->offsets[0], contentY = w->anchorsMax.y <= w->anchorsMin.y && w->offsets[3] <= w->offsets[1];
        if (preset == 9) { w->anchorsMin = { 0, 0 }; w->anchorsMax = { 1, 1 }; }
        else { w->anchorsMin = { kAnchors[preset][0], kAnchors[preset][1] }; w->anchorsMax = w->anchorsMin; }
        if (preset == 9) w->size = {};
        else
        {
            if (w->size.x <= 0 && !contentX) w->size.x = (std::max)(1.0f, size.x);
            if (w->size.y <= 0 && !contentY) w->size.y = (std::max)(1.0f, size.y);
        }
        w->offsets = { 0, 0, 0, 0 };
        w->pivot = { preset == 9 ? 0.0f : w->anchorsMin.x, preset == 9 ? 0.0f : w->anchorsMin.y };
        JsonValue::Object o = objectOf(w->raw);
        o["anchors"] = JsonValue(quadJson(w->anchorsMin.x, w->anchorsMin.y, w->anchorsMax.x, w->anchorsMax.y));
        o["offsets"] = JsonValue(quadJson(0, 0, 0, 0));
        o["pivot"] = JsonValue(pairJson(w->pivot.x, w->pivot.y));
        o["size"] = JsonValue(pairJson(w->size.x, w->size.y));
        w->raw = JsonValue(std::move(o));
        return true;
    }

    bool EditorModel::setRect(u32 widgetId, const ui::Rect& rect, f32 parentW, f32 parentH, Vec2 now)
    {
        Widget* w = m_doc.find(widgetId);
        if (!w || parentW <= 0 || parentH <= 0) return false;
        snapshot("Move or resize");
        // Each side keeps where its length comes from: a size, the anchors, or the content (until it is pulled).
        const auto side = [](f32 at, f32 length, f32 parent, f32 lo, f32 hi, f32 pivot, f32 was, f32& begin, f32& end, f32& own) {
            const f32 span = hi - lo;
            const bool between = own <= 0 && (span > 0 || end > begin), content = own <= 0 && !between;
            begin = at - lo * parent + pivot * length;
            if (between) end = begin + length - span * parent;
            else end = begin;
            if (own > 0 || (content && std::abs(length - was) > 0.5f)) own = (std::max)(1.0f, length);
        };
        side(rect.x, (std::max)(1.0f, rect.w), parentW, w->anchorsMin.x, w->anchorsMax.x, w->pivot.x, now.x, w->offsets[0], w->offsets[2], w->size.x);
        side(rect.y, (std::max)(1.0f, rect.h), parentH, w->anchorsMin.y, w->anchorsMax.y, w->pivot.y, now.y, w->offsets[1], w->offsets[3], w->size.y);
        JsonValue::Object o = objectOf(w->raw);
        o["offsets"] = JsonValue(quadJson(w->offsets[0], w->offsets[1], w->offsets[2], w->offsets[3]));
        o["size"] = JsonValue(pairJson(w->size.x, w->size.y));
        w->raw = JsonValue(std::move(o));
        return true;
    }

    bool EditorModel::duplicate(u32 widgetId, u32& out)
    {
        Widget* w = m_doc.find(widgetId);
        Widget* parent = parentOf(m_doc.root, widgetId);
        if (!w || !parent) return false;
        snapshot("Duplicate widget");
        Widget copy = *w;
        assignIds(copy, m_doc.nextId);
        auto at = std::find_if(parent->children.begin(), parent->children.end(), [&](const Widget& c) { return c.id == widgetId; });
        at = parent->children.insert(at == parent->children.end() ? at : at + 1, std::move(copy));
        m_selected = at->id;
        out = m_selected;
        return true;
    }

    bool EditorModel::copy(u32 widgetId)
    {
        const Widget* w = m_doc.find(widgetId);
        if (!w) return false;
        m_clipboard = json::write(writeWidgetJson(*w), false);
        return true;
    }

    bool EditorModel::paste(u32 parent, u32& out)
    {
        if (!m_clipboard) return false;
        Widget* target = holder(parent);
        if (!target) return false;
        const auto json = JsonValue::parse(*m_clipboard);
        if (!json) return false;
        std::unordered_set<u32> seen;
        ParseState st{ m_doc.nextId, m_doc.errors, seen, m_doc.path };
        Widget copy = parseWidget(*json, 0, st);
        assignIds(copy, m_doc.nextId);
        snapshot("Paste widget");
        target->children.push_back(std::move(copy));
        m_selected = target->children.back().id;
        out = m_selected;
        return true;
    }

    bool EditorModel::setDocumentField(const std::string& key, JsonValue value)
    {
        JsonValue::Object o = objectOf(m_doc.raw);
        if (o.contains(key) && json::write(o[key]) == json::write(value)) return false;
        snapshot("Change interface");
        const std::string all = m_doc.write();
        o = objectOf(JsonValue::parse(all).value_or(JsonValue{}));
        o[key] = std::move(value);
        restore(json::write(JsonValue(std::move(o))), m_selected);
        return true;
    }

    std::string EditorModel::save() const { return m_doc.write(); }
}
