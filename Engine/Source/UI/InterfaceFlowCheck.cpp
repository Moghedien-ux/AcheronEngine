// Third self-test of the interface assets (T24.4): random rows, columns, grids, scrolls and overlays in each other against a
// second, slow implementation of the rules in Docs/Gameplay/Phase24.md, and the rectangles an editor writes.
#include <Acheron/UI/Interface.h>

#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Platform/AppWindow.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <random>

namespace acheron::achui
{
    namespace
    {
        // Written from the text of the rules and with nothing remembered: every size is asked for again and again.
        struct Slow
        {
            struct Box
            {
                Kind kind{ Kind::Panel };
                u32 id{ 0 };
                Vec2 size{}, a{}, b{}, pivot{};
                std::array<f32, 4> o{}, pad{};
                f32 gap{ 0 };
                u32 columns{ 1 };
                i32 align{ 0 };
                std::vector<Box> kids;
            };
            std::map<u32, ui::Rect> out;

            static f32 get(Vec2 v, bool x) { return x ? v.x : v.y; }
            static f32 between(const Box& b, bool x) { return x ? b.o[2] - b.o[0] : b.o[3] - b.o[1]; }

            // The size it wants, one side at a time. `room`: the width that is there.
            static f32 want(const Box& b, bool x, f32 room)
            {
                if (get(b.size, x) > 0) return get(b.size, x);
                if (b.size.x > 0) room = b.size.x;
                const f32 in = (std::max)(0.0f, room - b.pad[0] - b.pad[2]), pad = x ? b.pad[0] + b.pad[2] : b.pad[1] + b.pad[3];
                f32 total = 0, most = 0;
                const bool along = b.kind == Kind::Row ? x : !x;
                if (b.kind == Kind::Row || b.kind == Kind::Column || b.kind == Kind::Scroll)
                {
                    for (usize i = 0; i < b.kids.size(); ++i) { const f32 w = want(b.kids[i], x, in); total += w + (i ? b.gap : 0.0f); most = (std::max)(most, w); }
                    return pad + (along ? total : most);
                }
                if (b.kind == Kind::Grid)
                {
                    const f32 n = static_cast<f32>(b.columns), cell = (std::max)(0.0f, in - b.gap * (n - 1)) / n;
                    if (x) { for (const Box& k : b.kids) most = (std::max)(most, want(k, true, cell)); return pad + most * n + b.gap * (n - 1); }
                    for (usize i = 0; i < b.kids.size(); i += b.columns)
                    {
                        f32 tall = 0;
                        for (usize k = i; k < (std::min)(b.kids.size(), i + b.columns); ++k) tall = (std::max)(tall, want(b.kids[k], false, cell));
                        total += tall + (i ? b.gap : 0.0f);
                    }
                    return pad + total;
                }
                for (const Box& k : b.kids)
                {
                    const f32 w = want(k, x, in);
                    const f32 o0 = x ? k.o[0] : k.o[1], o2 = x ? k.o[2] : k.o[3], span = get(k.b, x) - get(k.a, x);
                    most = (std::max)(most, w + (b.kind == Kind::Overlay ? 0.0f : (span > 0 ? o0 - o2 : std::abs(o0))));
                }
                return pad + most;
            }

            void place(const Box& b, const ui::Rect& r)
            {
                out[b.id] = r;
                ui::Rect in{ r.x + b.pad[0], r.y + b.pad[1], (std::max)(0.0f, r.w - b.pad[0] - b.pad[2]), (std::max)(0.0f, r.h - b.pad[1] - b.pad[3]) };
                const auto span = [](const Box& k, bool x) { return get(k.b, x) - get(k.a, x); };
                if (b.kind == Kind::Grid)
                {
                    const f32 n = static_cast<f32>(b.columns), cell = (std::max)(0.0f, in.w - b.gap * (n - 1)) / n;
                    f32 y = in.y;
                    for (usize i = 0; i < b.kids.size(); i += b.columns)
                    {
                        const usize end = (std::min)(b.kids.size(), i + b.columns);
                        f32 tall = 0;
                        for (usize k = i; k < end; ++k) tall = (std::max)(tall, want(b.kids[k], false, cell));
                        for (usize k = i; k < end; ++k)
                        {
                            const Box& c = b.kids[k];
                            const f32 w = c.size.x > 0 ? c.size.x : cell, h = c.size.y > 0 ? c.size.y : tall;
                            place(c, { in.x + static_cast<f32>(k - i) * (cell + b.gap) + (cell - w) * c.a.x, y + (tall - h) * c.a.y, w, h });
                        }
                        y += tall + b.gap;
                    }
                    return;
                }
                if (b.kind == Kind::Row || b.kind == Kind::Column || b.kind == Kind::Scroll)
                {
                    const bool x = b.kind == Kind::Row, endless = b.kind == Kind::Scroll;
                    const auto across = [&](const Box& c, f32 content) { return get(c.size, !x) > 0 ? get(c.size, !x) : span(c, !x) > 0 ? span(c, !x) * (x ? in.h : in.w) : (std::min)(content, x ? in.h : in.w); };
                    const auto length = [&](const Box& c) { return get(c.size, x) > 0 ? get(c.size, x) : want(c, x, x ? in.w : across(c, want(c, true, in.w))); };
                    const auto grows = [&](const Box& c) { return !endless && get(c.size, x) <= 0 && span(c, x) > 0; };
                    if (endless)
                    {
                        f32 all = 0;
                        for (usize i = 0; i < b.kids.size(); ++i) all += length(b.kids[i]) + (i ? b.gap : 0.0f);
                        if (all > in.h + 0.5f) in.w = (std::max)(0.0f, in.w - 14.0f);
                    }
                    f32 used = b.kids.empty() ? 0.0f : b.gap * static_cast<f32>(b.kids.size() - 1), shares = 0;
                    for (const Box& c : b.kids) if (grows(c)) shares += span(c, x); else used += length(c);
                    const f32 left = (std::max)(0.0f, (x ? in.w : in.h) - used);
                    f32 at = (x ? in.x : in.y) + (shares > 0 || endless ? 0.0f : left * 0.5f * static_cast<f32>(b.align));
                    for (const Box& c : b.kids)
                    {
                        const f32 l = grows(c) ? left * span(c, x) / shares : length(c), w = across(c, want(c, !x, x ? l : in.w));
                        const f32 side = (x ? in.y : in.x) + ((x ? in.h : in.w) - w) * get(c.a, !x);
                        place(c, x ? ui::Rect{ at, side, l, w } : ui::Rect{ side, at, w, l });
                        at += l + b.gap;
                    }
                    return;
                }
                for (const Box& c : b.kids)
                {
                    f32 at[2]{}, length[2]{};
                    for (u32 i = 0; i < 2; ++i)
                    {
                        const bool x = i == 0;
                        const f32 room = x ? in.w : in.h, begin = x ? in.x : in.y, a = get(c.a, x);
                        if (b.kind == Kind::Overlay)
                        {
                            const bool fills = get(c.size, x) <= 0 && span(c, x) > 0;
                            length[i] = get(c.size, x) > 0 ? get(c.size, x) : fills ? span(c, x) * room : want(c, x, in.w);
                            at[i] = begin + (fills ? a * room : (room - length[i]) * a);
                            continue;
                        }
                        const f32 d = span(c, x) * room + between(c, x);
                        const f32 width = c.size.x > 0 ? c.size.x : (std::max)(0.0f, span(c, true) * in.w + between(c, true));
                        length[i] = get(c.size, x) > 0 ? get(c.size, x) : (span(c, x) > 0 || d > 0) ? (std::max)(0.0f, d) : want(c, x, width > 0 ? width : in.w);
                        at[i] = begin + a * room + (x ? c.o[0] : c.o[1]) - get(c.pivot, x) * length[i];
                    }
                    place(c, { at[0], at[1], length[0], length[1] });
                }
            }
        };

        [[nodiscard]] Slow::Box randomBox(std::mt19937& rng, u32& next, u32 depth)
        {
            static constexpr Kind kKinds[] = { Kind::Panel, Kind::Row, Kind::Column, Kind::Grid, Kind::Overlay, Kind::Scroll };
            const auto upTo = [&](u32 n) { return static_cast<f32>(rng() % (n + 1)); };
            Slow::Box b;
            b.id = next++;
            b.kind = depth ? kKinds[rng() % 6] : Kind::Panel;
            if (!depth || rng() % 3 == 0) b.size.x = 5 + upTo(120);
            if (!depth || rng() % 3 == 0) b.size.y = 5 + upTo(60);
            for (const bool x : { true, false })
            {
                f32 lo = upTo(4) / 4, hi = rng() % 2 ? lo : upTo(4) / 4;
                if (lo > hi) std::swap(lo, hi);
                (x ? b.a.x : b.a.y) = lo; (x ? b.b.x : b.b.y) = hi;
                (x ? b.pivot.x : b.pivot.y) = upTo(2) / 2;
            }
            for (f32& o : b.o) o = upTo(80) - 40;
            for (f32& p : b.pad) p = rng() % 2 ? upTo(12) : 0.0f;
            b.gap = upTo(10);
            b.columns = 1 + rng() % 4;
            b.align = static_cast<i32>(rng() % 3);
            if (depth) for (u32 i = rng() % 5; i > 0; --i) b.kids.push_back(randomBox(rng, next, depth - 1));
            return b;
        }

        void write(std::string& s, const Slow::Box& b)
        {
            static constexpr const char* kAlign[] = { "left", "center", "right" };
            std::format_to(std::back_inserter(s), R"({{"type":"{}","id":{},"name":"B{}","size":[{},{}],"anchors":[{},{},{},{}],"pivot":[{},{}],"offsets":[{},{},{},{}],"padding":[{},{},{},{}],"spacing":{},"columns":{},"align":"{}","children":[)",
                kindName(b.kind), b.id, b.id, b.size.x, b.size.y, b.a.x, b.a.y, b.b.x, b.b.y, b.pivot.x, b.pivot.y, b.o[0], b.o[1], b.o[2], b.o[3], b.pad[0], b.pad[1], b.pad[2], b.pad[3], b.gap, b.columns, kAlign[b.align]);
            for (usize i = 0; i < b.kids.size(); ++i) { if (i) s += ','; write(s, b.kids[i]); }
            s += "]}";
        }
    }

    std::string checkInterfaceFlow(std::string& report)
    {
        static Fonts fonts;
        std::mt19937 rng(77);
        std::vector<std::string> bad;
        u32 compared = 0, wrong = 0, moved = 0;
        platform::InputState in{};
        in.mouseX = in.mouseY = -1000;
        for (u32 tree = 0; tree < 1500; ++tree)
        {
            u32 next = 2;
            Slow::Box root;
            root.id = 1;
            root.b = { 1, 1 };
            for (u32 i = 1 + rng() % 3; i > 0; --i) root.kids.push_back(randomBox(rng, next, 3));
            std::string text = R"({"format":"AcheronInterface","version":1,"reference":[1000,600],"root":)";
            write(text, root);
            text += "}";
            Slow slow;
            slow.place(root, { 0, 0, 1000, 600 });
            Runtime rt;
            std::string error;
            if (!rt.loadText(text, "flow.achui", error)) { bad.push_back("not loaded: " + error); break; }
            rt.resize(1000, 600, 1);
            rt.update(&in, 0.016f, fonts);
            for (const Placed& p : rt.placed())
            {
                ++compared;
                const ui::Rect& w = slow.out[p.widgetId];
                if (std::abs(p.rect.x - w.x) + std::abs(p.rect.y - w.y) + std::abs(p.rect.w - w.w) + std::abs(p.rect.h - w.h) < 0.05f) continue;
                if (++wrong <= 3) bad.push_back(std::format("flow tree {}: {} {} is at ({:.1f},{:.1f},{:.1f},{:.1f}) instead of ({:.1f},{:.1f},{:.1f},{:.1f})", tree, kindName(p.kind), p.widgetId, p.rect.x, p.rect.y, p.rect.w, p.rect.h, w.x, w.y, w.w, w.h));
            }

            // What the editor writes for a rectangle is where the widget then is, with every kind of anchor, pivot and size.
            EditorModel model;
            (void)model.load(text, "flow.achui", error);
            const Widget& child = model.document().root.children.front();
            if (child.scale.x != 1) continue;
            const ui::Rect was = slow.out[child.id];
            const u32 id = child.id;
            const bool preset = tree % 4 == 0;
            const ui::Rect to = tree % 2 ? ui::Rect{ was.x + 31, was.y - 17, was.w, was.h } : ui::Rect{ 50.0f + static_cast<f32>(tree % 300), 40, 90, 70 };
            if (preset) (void)model.setAnchorPreset(id, static_cast<i32>(tree / 4 % 9), { was.w, was.h });
            else (void)model.setRect(id, to, 1000, 600, { was.w, was.h });
            Runtime after;
            (void)after.loadText(model.save(), "flow.achui", error);
            after.resize(1000, 600, 1);
            after.update(&in, 0.016f, fonts);
            const ui::Rect is = after.placedOf(id)->rect;
            // Content that depends on the room it gets can change its size when it only moves; one of no size cannot be pulled.
            const bool ok = preset ? std::abs(is.w - (std::max)(was.w, 1.0f)) + std::abs(is.h - (std::max)(was.h, 1.0f)) < 1.1f || (was.w <= 0 || was.h <= 0)
                                   : std::abs(is.x - to.x) + std::abs(is.y - to.y) + std::abs(is.w - to.w) + std::abs(is.h - to.h) < 0.1f || to.w < 1 || to.h < 1;
            ++moved;
            if (!ok && bad.size() < 8) bad.push_back(std::format("tree {}: {} put to ({:.1f},{:.1f},{:.1f},{:.1f}) is at ({:.1f},{:.1f},{:.1f},{:.1f}){}", tree, kindName(child.kind), to.x, to.y, to.w, to.h, is.x, is.y, is.w, is.h, preset ? " (preset)" : ""));
        }
        if (wrong) bad.push_back(std::format("{} of {} places differ from the slow layout", wrong, compared));

        const LogLevel level = Logger::instance().getMinLevel();
        Logger::instance().setMinLevel(LogLevel::Error);  // thousands of faults on purpose
        // Damaged files: any answer is right as long as there is one.
        u32 played = 0;
        const std::string whole = R"({"format":"AcheronInterface","version":1,"reference":[1920,1080],"safeArea":[20,20],"animations":{"open":{"time":0.2,"opacity":[0,1],"scale":[0.5,1],"widget":"Rows"}},"styles":{"Big":{"fontSize":40,"radius":8}},"root":{"type":"column","id":1,"name":"Root","anchors":[0,0,1,1],"padding":[4,4,4,4],"children":[{"type":"list","id":2,"name":"Rows","size":[300,200],"columns":2,"sample":[{"name":"A","n":1},{"name":"B","n":2}],"children":[{"type":"button","id":3,"label":"x","style":"Big","bindings":{"text":"row.name","enabled":"= row.n > 1"},"events":{"clicked":"set:param.x={n}; play:open"}}]},{"type":"slider","id":4,"label":"S","min":0,"max":10,"step":1,"bindings":{"value":"param.x"}},{"type":"choice","id":5,"label":"C","options":["a","b"]},{"type":"grid","id":6,"columns":3,"children":[{"type":"text","id":7,"text":"Some words that wrap","wrap":true,"size":[60,0]},{"type":"image","id":8,"texture":"no.png","nineSlice":[4,4,4,4]},{"type":"marker","id":9,"target":[1,2,3]}]},{"type":"nested","id":10,"file":"self.achui"}]}})";
        for (u32 i = 0; i < 4000; ++i)
        {
            std::string text = whole;
            for (u32 k = 1 + rng() % 4; k > 0; --k)
            {
                const usize at = rng() % text.size();
                static constexpr std::string_view kBits[] = { "-1e30", "0", "null", "[]", "{}", "1e308", "\"\"", "true", "-", "\"$x\"", "99999999" };
                switch (rng() % 4)
                {
                    case 0: text[at] = static_cast<char>(32 + rng() % 95); break;
                    case 1: text.erase(at, 1 + rng() % 12); break;
                    case 2: text.insert(at, kBits[rng() % std::size(kBits)]); break;
                    default:  // a whole value becomes another one
                    {
                        const usize colon = text.find(':', at);
                        if (colon == std::string::npos) break;
                        usize end = colon + 1;
                        while (end < text.size() && text[end] != ',' && text[end] != '}' && text[end] != ']') ++end;
                        text.replace(colon + 1, end - colon - 1, kBits[rng() % std::size(kBits)]);
                    }
                }
                if (text.empty()) text = "{";
            }
            Host host;
            Runtime rt;
            rt.setSource([&](const std::string& p) -> std::optional<std::string> { if (p.ends_with("self.achui")) return text; return std::nullopt; });
            rt.setHost(&host);
            std::string error;
            if (!rt.loadText(text, "damaged.achui", error)) { if (error.empty()) bad.push_back("a damaged file is refused without a reason"); continue; }
            ++played;
            rt.resize(static_cast<f32>(rng() % 3000), static_cast<f32>(rng() % 2000), 1);
            platform::InputState keys{};
            for (u32 frame = 0; frame < 6; ++frame)
            {
                keys = {};
                keys.mouseX = static_cast<f32>(rng() % 600); keys.mouseY = static_cast<f32>(rng() % 600);
                keys.wheel = static_cast<f32>(rng() % 3) - 1;
                keys.mouseDown[0] = rng() % 2; keys.mousePressed[0] = keys.mouseDown[0]; keys.mouseReleased[0] = !keys.mouseDown[0];
                static constexpr i32 kKeys[] = { VK_LEFT, VK_RIGHT, VK_UP, VK_DOWN, VK_TAB, VK_RETURN };
                const i32 vk = kKeys[rng() % 6];
                keys.keyDown[vk] = keys.keyPressed[vk] = true;
                rt.update(&keys, 0.05f, fonts);
                for (const Placed& p : rt.placed()) if (!std::isfinite(p.rect.x + p.rect.y + p.rect.w + p.rect.h)) { bad.push_back("a place is not a number"); break; }
            }
            EditorModel model;
            (void)model.load(text, "damaged.achui", error);
            const std::string once = model.save();
            if (Document::parse(once, "damaged.achui").write() != once && bad.size() < 8) bad.push_back(std::format("damaged file {} changes each time it is saved", i));
        }
        Logger::instance().setMinLevel(level);
        report = std::format("{} places against the slow layout, {} rectangles written by the editor, {} of 4000 damaged files shown", compared, moved, played);
        std::string out;
        for (usize i = 0; i < bad.size() && i < 10; ++i) out += (i ? "\n  " : "") + bad[i];
        return out;
    }
}
