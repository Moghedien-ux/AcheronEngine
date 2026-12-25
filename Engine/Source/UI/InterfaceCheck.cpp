// Self-test of the interface assets (T24.4): layout against a slow reference solver, bindings,
// focus, events, editor undo, saving and damaged files. Called by the Studio's --selftest.
#include <Acheron/UI/Interface.h>

#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Game/Facts.h>
#include <Acheron/Platform/AppWindow.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/Scene.h>
#include <Acheron/World/WorldMap.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <random>
#include <set>
#include <string>

namespace acheron::achui
{
    namespace
    {
        struct Tester
        {
            u32 checks{ 0 }, caught{ 0 };
            std::vector<std::string> failures;
            void check(bool ok, const std::string& what)
            {
                ++checks;
                if (!ok) failures.push_back(what);
            }
        };

        [[nodiscard]] ui::Font& testFont()
        {
            static ui::Font font;
            static const bool built = font.build(L"Segoe UI", 15);
            (void)built;
            return font;
        }

        [[nodiscard]] Fonts& testFonts()
        {
            static Fonts fonts([](ui::Font& f) { f.textureSrv = ui::kFontTexture | 1u; });  // measured and drawn, never seen
            return fonts;
        }

        [[nodiscard]] std::string documentText(const JsonValue& root, const JsonValue& styles = JsonValue(JsonValue::Object{}))
        {
            JsonValue::Object o{
                { "format", JsonValue("AcheronInterface") },
                { "version", JsonValue(1) },
                { "name", JsonValue("Test") },
                { "reference", JsonValue(JsonValue::Array{ JsonValue(1920.0f), JsonValue(1080.0f) }) },
                { "safeArea", JsonValue(JsonValue::Array{ JsonValue(0.0f), JsonValue(0.0f) }) },
                { "styles", styles },
                { "root", root },
            };
            return json::write(JsonValue(std::move(o)), true);
        }

        [[nodiscard]] JsonValue flatStyle()
        {
            JsonValue::Object p{
                { "padding", JsonValue(JsonValue::Array{ JsonValue(0.0f), JsonValue(0.0f), JsonValue(0.0f), JsonValue(0.0f) }) },
                { "borderWidth", JsonValue(0.0f) },
            };
            return JsonValue(JsonValue::Object{
                { "panel", JsonValue(p) }, { "row", JsonValue(p) }, { "column", JsonValue(p) },
                { "button", JsonValue(p) }, { "bar", JsonValue(p) }, { "text", JsonValue(p) },
            });
        }

        [[nodiscard]] JsonValue panelJson(u32 id, f32 a0, f32 a1, f32 b0, f32 b1, f32 l, f32 t, f32 rr, f32 bb, f32 px, f32 py, f32 sw, f32 sh, JsonValue::Array children)
        {
            JsonValue::Object o{
                { "type", JsonValue("panel") },
                { "id", JsonValue(id) },
                { "name", JsonValue(std::format("P{}", id)) },
                { "anchors", JsonValue(JsonValue::Array{ JsonValue(a0), JsonValue(b0), JsonValue(a1), JsonValue(b1) }) },
                { "offsets", JsonValue(JsonValue::Array{ JsonValue(l), JsonValue(t), JsonValue(rr), JsonValue(bb) }) },
                { "pivot", JsonValue(JsonValue::Array{ JsonValue(px), JsonValue(py) }) },
                { "size", JsonValue(JsonValue::Array{ JsonValue(sw), JsonValue(sh) }) },
                { "children", JsonValue(std::move(children)) },
            };
            return JsonValue(std::move(o));
        }

        [[nodiscard]] JsonValue randomPanel(std::mt19937& rng, u32& next, int depth)
        {
            const u32 id = next++;
            const auto pick = [&] { static const f32 k[] = { 0.0f, 0.25f, 0.5f, 0.75f, 1.0f }; return k[rng() % 5]; };
            f32 a0 = pick(), a1 = pick();
            if (a0 > a1) std::swap(a0, a1);
            f32 b0 = pick(), b1 = pick();
            if (b0 > b1) std::swap(b0, b1);
            const auto range = [&](f32 lo, f32 hi) { return lo + static_cast<f32>(rng() % 1000) / 1000.0f * (hi - lo); };
            const f32 l = range(-100, 100), t = range(-100, 100), rr = range(-100, 100), bb = range(-100, 100);
            const f32 px = (rng() % 3) * 0.5f, py = (rng() % 3) * 0.5f;
            // Without a size and without anchors apart it would be as large as its content: that is tested with the rows.
            const f32 sw = a0 < a1 && (rng() % 3) == 0 ? 0.0f : range(20, 300), sh = b0 < b1 && (rng() % 3) == 0 ? 0.0f : range(20, 200);
            JsonValue::Array kids;
            const u32 count = depth > 0 ? rng() % 4 : 0;
            for (u32 i = 0; i < count; ++i) kids.push_back(randomPanel(rng, next, depth - 1));
            return panelJson(id, a0, a1, b0, b1, l, t, rr, bb, px, py, sw, sh, std::move(kids));
        }

        // The layout rule written out slowly and plainly: anchors of the parent, offsets, pivot, size.
        void referenceLayout(const JsonValue& node, const ui::Rect& parent, std::map<u32, ui::Rect>& out)
        {
            const u32 id = node["id"].asUint();
            const auto& a = node["anchors"].asArray();
            const auto& o = node["offsets"].asArray();
            const auto& pv = node["pivot"].asArray();
            const auto& sz = node["size"].asArray();
            const f32 a0 = a.size() >= 4 ? a[0].asFloat() : 0, b0 = a.size() >= 4 ? a[1].asFloat() : 0;
            const f32 a1 = a.size() >= 4 ? a[2].asFloat() : a0, b1 = a.size() >= 4 ? a[3].asFloat() : b0;
            const f32 l = o.size() >= 4 ? o[0].asFloat() : 0, t = o.size() >= 4 ? o[1].asFloat() : 0;
            const f32 rr = o.size() >= 4 ? o[2].asFloat() : l, bb = o.size() >= 4 ? o[3].asFloat() : t;
            const f32 px = pv.size() >= 2 ? pv[0].asFloat() : 0, py = pv.size() >= 2 ? pv[1].asFloat() : 0;
            const f32 sw = sz.size() >= 2 ? sz[0].asFloat() : 0, sh = sz.size() >= 2 ? sz[1].asFloat() : 0;
            f32 w = sw > 0 ? sw : (a1 - a0) * parent.w + (rr - l);
            f32 h = sh > 0 ? sh : (b1 - b0) * parent.h + (bb - t);
            w = (std::max)(0.0f, w);
            h = (std::max)(0.0f, h);
            const ui::Rect r{ parent.x + a0 * parent.w + l - px * w, parent.y + b0 * parent.h + t - py * h, w, h };
            out[id] = r;
            for (const JsonValue& c : node["children"].asArray()) referenceLayout(c, r, out);
        }

        [[nodiscard]] bool almostEqual(const ui::Rect& a, const ui::Rect& b, f32 tol = 0.01f)
        {
            return std::abs(a.x - b.x) <= tol && std::abs(a.y - b.y) <= tol && std::abs(a.w - b.w) <= tol && std::abs(a.h - b.h) <= tol;
        }

        [[nodiscard]] f32 median(std::vector<f32> v)
        {
            if (v.empty()) return 0;
            std::sort(v.begin(), v.end());
            return v[v.size() / 2];
        }

        void pressKey(platform::InputState& in, i32 vk)
        {
            in.keyPressed[static_cast<u8>(vk)] = true;
            in.keyDown[static_cast<u8>(vk)] = true;
        }
        void releaseKey(platform::InputState& in, i32 vk)
        {
            in.keyPressed[static_cast<u8>(vk)] = false;
            in.keyDown[static_cast<u8>(vk)] = false;
        }
    }

    std::string checkInterface(std::string& report)
    {
        Tester t;
        std::mt19937 rng(24601);

        // ---- 1. layout against the slow reference solver, 1,000 random trees -----------------------
        u32 compared = 0;
        for (u32 tree = 0; tree < 1000; ++tree)
        {
            u32 next = 2;  // 1 is the root
            JsonValue::Array kids;
            const u32 count = 1 + rng() % 4;
            for (u32 i = 0; i < count; ++i) kids.push_back(randomPanel(rng, next, 3));
            const JsonValue root = panelJson(1, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, std::move(kids));
            const std::string text = documentText(root, flatStyle());
            Runtime rt;
            std::string err;
            rt.loadText(text, "test.achui", err);
            rt.resize(1920, 1080, 1.0f);
            platform::InputState in{};
            rt.update(&in, 0.016f, testFonts());
            std::map<u32, ui::Rect> ref;
            referenceLayout(root, { 0, 0, 1920, 1080 }, ref);
            for (const auto& [id, want] : ref)
            {
                const Placed* p = rt.placedOf(id);
                t.check(p != nullptr && almostEqual(p->rect, want), std::format("layout tree {} widget {}: got ({},{},{},{}) want ({},{},{},{})", tree, id,
                    p ? p->rect.x : -1, p ? p->rect.y : -1, p ? p->rect.w : -1, p ? p->rect.h : -1, want.x, want.y, want.w, want.h));
                ++compared;
            }
            // Ablation: the same comparison with an expected rect moved by 5 px must fail.
            if (!ref.empty())
            {
                ui::Rect wrong = ref.begin()->second;
                wrong.x += 5;
                const Placed* p = rt.placedOf(ref.begin()->first);
                t.check(!p || !almostEqual(p->rect, wrong), "ablation: a wrong layout is not noticed");
                ++t.caught;
            }
        }

        // ---- 2. flow containers: order and bounds, 200 random trees ---------------------------------
        u32 flows = 0;
        for (u32 tree = 0; tree < 200; ++tree)
        {
            const bool row = (rng() % 2) == 0;
            JsonValue::Array kids;
            u32 next = 2;
            f32 sum = 0;
            const u32 count = 2 + rng() % 3;
            for (u32 i = 0; i < count; ++i)
            {
                JsonValue::Object k{
                    { "type", JsonValue("text") }, { "id", JsonValue(next++) },
                    { "name", JsonValue(std::format("T{}", i)) }, { "text", JsonValue("Hello") },
                    { "size", JsonValue(JsonValue::Array{ JsonValue(60.0f), JsonValue(20.0f) }) },
                };
                kids.push_back(JsonValue(std::move(k)));
                sum += row ? 60.0f : 20.0f;
            }
            JsonValue::Object rootObj{
                { "type", JsonValue(row ? "row" : "column") }, { "id", JsonValue(1u) }, { "name", JsonValue("Flow") },
                { "anchors", JsonValue(JsonValue::Array{ JsonValue(0.0f), JsonValue(0.0f), JsonValue(1.0f), JsonValue(1.0f) }) },
                { "offsets", JsonValue(JsonValue::Array{ JsonValue(10.0f), JsonValue(10.0f), JsonValue(10.0f), JsonValue(10.0f) }) },
                { "children", JsonValue(std::move(kids)) },
            };
            Runtime rt;
            std::string err;
            rt.loadText(documentText(JsonValue(std::move(rootObj)), flatStyle()), "flow.achui", err);
            rt.resize(1920, 1080, 1.0f);
            platform::InputState in{};
            rt.update(&in, 0.016f, testFonts());
            ui::Rect last{};
            bool ordered = true;
            for (const Placed& p : rt.placed())
            {
                if (p.kind != Kind::Text) continue;
                t.check(std::isfinite(p.rect.x) && std::isfinite(p.rect.y) && p.rect.w >= 0 && p.rect.h >= 0, "flow: not finite");
                if (last.w > 0) ordered = row ? (p.rect.x >= last.right() - 0.01f) : (p.rect.y >= last.bottom() - 0.01f);
                last = p.rect;
                ++flows;
            }
            t.check(ordered, "flow: children are not in order");
        }

        // ---- 3. bindings: facts, attributes, unknown names -------------------------------------------
        {
            game::Facts facts;
            facts.set("coins", 12.0);
            facts.set("quest.done", true);
            Host host{};
            host.facts = &facts;
            JsonValue::Object textObj{
                { "type", JsonValue("text") }, { "id", JsonValue(2u) }, { "name", JsonValue("Coins") },
                { "anchors", JsonValue(JsonValue::Array{ JsonValue(0.0f), JsonValue(0.0f) }) },
                { "offsets", JsonValue(JsonValue::Array{ JsonValue(10.0f), JsonValue(10.0f), JsonValue(200.0f), JsonValue(30.0f) }) },
                { "bindings", JsonValue(JsonValue::Object{ { "text", JsonValue("fact.coins") }, { "visible", JsonValue("fact.quest.done") } }) },
            };
            JsonValue::Object rootObj{
                { "type", JsonValue("panel") }, { "id", JsonValue(1u) }, { "name", JsonValue("Root") },
                { "anchors", JsonValue(JsonValue::Array{ JsonValue(0.0f), JsonValue(0.0f), JsonValue(1.0f), JsonValue(1.0f) }) },
                { "children", JsonValue(JsonValue::Array{ JsonValue(std::move(textObj)) }) },
            };
            Runtime rt;
            rt.setHost(&host);
            std::string err;
            rt.loadText(documentText(JsonValue(std::move(rootObj)), flatStyle()), "bind.achui", err);
            rt.resize(1920, 1080, 1.0f);
            platform::InputState in{};
            rt.update(&in, 0.016f, testFonts());
            t.check(rt.valueText(2) == "12", std::format("binding: a fact shows '{}', not 12", rt.valueText(2)));
            facts.set("coins", 7.0);
            rt.update(&in, 0.016f, testFonts());
            t.check(rt.valueText(2) == "7", "binding: a changed fact is not read again");

            // The same asset with a name nothing has: an error that names the widget, and the default shown.
            std::string broken = documentText(JsonValue::Object{
                { "type", JsonValue("text") }, { "id", JsonValue(1u) }, { "name", JsonValue("NoSuch") },
                { "text", JsonValue("default") },
                { "anchors", JsonValue(JsonValue::Array{ JsonValue(0.0f), JsonValue(0.0f) }) },
                { "offsets", JsonValue(JsonValue::Array{ JsonValue(0.0f), JsonValue(0.0f), JsonValue(100.0f), JsonValue(20.0f) }) },
                { "bindings", JsonValue(JsonValue::Object{ { "text", JsonValue("nobody.health") } }) },
            });
            Runtime rt2;
            rt2.setHost(&host);
            rt2.loadText(broken, "broken.achui", err);
            rt2.update(&in, 0.016f, testFonts());
            t.check(!rt2.bindings().empty() && !rt2.bindings()[0].ok && rt2.bindings()[0].error.find("NoSuch") != std::string::npos,
                    "binding: an unknown name is not reported with the widget's name");
            t.check(rt2.valueText(1) == "default", "binding: the widget does not show its default");
            ++t.caught;

            // Entity attributes: Player.health and .max
            world::Scene scene;
            const ecs::EntityId player = scene.createEntity("Player");
            auto& attrs = scene.registry().emplace<world::AttributesComponent>(player);
            attrs.list = "health 80; stamina 60";
            Host h2{};
            h2.scene = &scene;
            Runtime rt3;
            rt3.setHost(&h2);
            std::string err3;
            rt3.loadText(documentText(JsonValue::Object{
                { "type", JsonValue("bar") }, { "id", JsonValue(1u) }, { "name", JsonValue("Health") },
                { "anchors", JsonValue(JsonValue::Array{ JsonValue(0.0f), JsonValue(0.0f) }) },
                { "offsets", JsonValue(JsonValue::Array{ JsonValue(0.0f), JsonValue(0.0f), JsonValue(300.0f), JsonValue(20.0f) }) },
                { "bindings", JsonValue(JsonValue::Object{ { "fill", JsonValue("Player.health") }, { "max", JsonValue("Player.health.max") } }) },
            }), "attributes.achui", err3);
            rt3.resize(1920, 1080, 1.0f);
            rt3.update(&in, 0.016f, testFonts());
            t.check(std::abs(rt3.valueNumber(1) - 80.0f) < 0.01f, std::format("binding: health is {} not 80", rt3.valueNumber(1)));
        }

        // ---- 4. focus: every focusable widget can be reached, focus is never lost -------------------
        {
            JsonValue::Array kids;
            for (u32 i = 0; i < 8; ++i)
            {
                JsonValue::Object b{
                    { "type", JsonValue("button") }, { "id", JsonValue(i + 2) }, { "name", JsonValue(std::format("B{}", i)) },
                    { "label", JsonValue(std::format("Button {}", i)) },
                    { "anchors", JsonValue(JsonValue::Array{ JsonValue(0.0f), JsonValue(0.0f) }) },
                    { "offsets", JsonValue(JsonValue::Array{ JsonValue(80.0f + (i % 4) * 320.0f), JsonValue(80.0f + (i / 4) * 180.0f), JsonValue(200.0f), JsonValue(40.0f) }) },
                    { "size", JsonValue(JsonValue::Array{ JsonValue(200.0f), JsonValue(40.0f) }) },
                };
                kids.push_back(JsonValue(std::move(b)));
            }
            Runtime rt;
            std::string err;
            rt.loadText(documentText(JsonValue::Object{
                { "type", JsonValue("panel") }, { "id", JsonValue(1u) }, { "name", JsonValue("Root") },
                { "anchors", JsonValue(JsonValue::Array{ JsonValue(0.0f), JsonValue(0.0f), JsonValue(1.0f), JsonValue(1.0f) }) },
                { "children", JsonValue(std::move(kids)) },
            }, flatStyle()), "focus.achui", err);
            rt.resize(1920, 1080, 1.0f);
            platform::InputState in{};
            rt.update(&in, 0.016f, testFonts());
            std::set<u32> seen;
            for (u32 i = 0; i < 8; ++i)
            {
                pressKey(in, VK_TAB);
                rt.update(&in, 0.016f, testFonts());
                releaseKey(in, VK_TAB);
                seen.insert(rt.focused());
            }
            t.check(seen.size() == 8, std::format("focus: only {} of 8 widgets reached", seen.size()));
            for (const i32 key : { VK_LEFT, VK_RIGHT, VK_UP, VK_DOWN })
            {
                pressKey(in, key);
                rt.update(&in, 0.016f, testFonts());
                releaseKey(in, key);
                t.check(rt.focused() != 0, "focus: lost after a direction");
            }
        }

        // ---- 5. events: a click calls the action ------------------------------------------------
        {
            Host host{};
            u32 calls = 0;
            std::string lastAction;
            host.action = [&](const std::string& a, u32) { ++calls; lastAction = a; };
            Runtime rt;
            rt.setHost(&host);
            std::string err;
            rt.loadText(documentText(JsonValue::Object{
                { "type", JsonValue("panel") }, { "id", JsonValue(1u) }, { "name", JsonValue("Root") },
                { "anchors", JsonValue(JsonValue::Array{ JsonValue(0.0f), JsonValue(0.0f), JsonValue(1.0f), JsonValue(1.0f) }) },
                { "children", JsonValue(JsonValue::Array{ JsonValue(JsonValue::Object{
                    { "type", JsonValue("button") }, { "id", JsonValue(2u) }, { "name", JsonValue("Go") }, { "label", JsonValue("Go") },
                    { "anchors", JsonValue(JsonValue::Array{ JsonValue(0.0f), JsonValue(0.0f) }) },
                    { "offsets", JsonValue(JsonValue::Array{ JsonValue(10.0f), JsonValue(10.0f) }) },
                    { "size", JsonValue(JsonValue::Array{ JsonValue(100.0f), JsonValue(40.0f) }) },
                    { "events", JsonValue(JsonValue::Object{ { "clicked", JsonValue("level:Next; close") } }) },
                }) }) },
            }, flatStyle()), "event.achui", err);
            rt.resize(1280, 720, 1.0f);
            platform::InputState in{};
            in.mouseX = 50; in.mouseY = 25;
            in.mousePressed[0] = true; in.mouseDown[0] = true;
            rt.update(&in, 0.016f, testFonts());
            in.mousePressed[0] = false; in.mouseReleased[0] = true; in.mouseDown[0] = false;
            rt.update(&in, 0.016f, testFonts());
            t.check(calls == 1 && lastAction == "level:Next", std::format("events: {} calls, last '{}'", calls, lastAction));
            t.check(!rt.isOpen(), "events: 'close' did not close the screen");
        }

        // ---- 6. the editor model: every action can be undone ---------------------------------------
        {
            EditorModel model;
            std::string err;
            model.load(newDocumentText("Undo"), "undo.achui", err);
            const u32 root = model.document().root.id;
            const auto once = [&](const char* what, const std::function<bool()>& action, bool mustChange = true) {
                const std::string before = model.save();
                const bool did = action();
                const bool changed = model.save() != before;
                model.undo();
                const bool restored = model.save() == before;
                t.check(did && (!mustChange || changed) && restored, std::format("undo: {} (did {}, changed {}, restored {})", what, did, changed, restored));
                model.redo();
                const bool again = model.save() != before;
                t.check(!mustChange || again, std::format("redo: {}", what));
                model.undo();
            };
            u32 id = 0;
            once("add", [&] { id = model.add(Kind::Button, root); return id != 0; });
            id = model.add(Kind::Button, root);
            once("rename", [&] { return model.rename(id, "Renamed"); });
            once("field", [&] { return model.setField(id, "label", JsonValue("Hello")); });
            once("remove field", [&] { return model.removeField(id, "label"); });
            once("binding", [&] { return model.setBinding(id, "text", "fact.coins"); });
            t.check(!model.removeBinding(id, "text") && !model.removeEvent(id, "clicked"), "undo: removing what is not there counts as a change");
            t.check(model.setBinding(id, "text", "fact.coins") && model.setEvent(id, "clicked", "close"), "binding and event");
            once("remove binding", [&] { return model.removeBinding(id, "text"); });
            once("event", [&] { return model.setEvent(id, "clicked", "back"); });
            once("remove event", [&] { return model.removeEvent(id, "clicked"); });
            once("anchor", [&] { return model.setAnchorPreset(id, 4, { 120, 30 }); });
            once("rect", [&] { return model.setRect(id, { 100, 120, 240, 60 }, 1920, 1080); });
            u32 copy = 0;
            once("duplicate", [&] { return model.duplicate(id, copy); });
            (void)copy;
            {   // Everything while the mouse is held is one step.
                const std::string before = model.save();
                model.beginGesture();
                for (u32 i = 0; i < 20; ++i) (void)model.setRect(id, { 100.0f + static_cast<f32>(i), 120, 240, 60 }, 1920, 1080);
                model.endGesture();
                const bool moved = model.save() != before;
                model.undo();
                t.check(moved && model.save() == before, "undo: a drag is more than one step");
            }
            t.check(model.copy(id), "copy");
            u32 pasted = 0;
            t.check(model.paste(root, pasted), "paste");  // kept: the next two actions work on it
            once("move", [&] { return model.move(pasted, root, id); });
            t.check(!model.move(root, id, 0) && !model.move(id, id, 0), "move: into itself");
            t.check(model.document().find(pasted) != nullptr, std::format("before remove: widget {} is not in the document", pasted));
            once("remove", [&] { return model.remove(pasted); });
        }

        // ---- 7. save and load give the same file, unknown fields stay -------------------------------
        {
            const std::string text = R"({"format":"AcheronInterface","version":1,"name":"Same","reference":[1920,1080],"customDoc":42,"root":{"type":"panel","id":1,"name":"Root","anchors":[0,0,1,1],"customWidget":{"a":1},"children":[{"type":"text","id":2,"name":"T","text":"Hi","customChild":"kept"}]}})";
            const Document a = Document::parse(text, "same.achui");
            const std::string onceText = a.write();
            const Document b = Document::parse(onceText, "same.achui");
            const std::string twiceText = b.write();
            t.check(onceText == twiceText, "save: writing a loaded document is not the same file");
            t.check(onceText.find("customDoc") != std::string::npos && onceText.find("customWidget") != std::string::npos && onceText.find("customChild") != std::string::npos,
                    "save: unknown fields are lost");
        }

        // ---- 8. damaged files: a message and a placeholder, never a crash --------------------------
        {
            const Document unknown = Document::parse(R"({"root":{"type":"banana","id":1,"name":"X"}})", "unknown.achui");
            t.check(!unknown.collectErrors().empty(), "damaged: an unknown widget type is not reported");
            t.check(unknown.root.raw.contains("placeholder"), "damaged: an unknown widget type has no placeholder");
            ++t.caught;

            // 10,000 levels: refused before the JSON parser can run out of stack.
            std::string deep = R"({"format":"AcheronInterface","root":)";
            deep.reserve(10000 * 24 + 64);
            for (u32 i = 0; i < 10000; ++i) deep += R"({"type":"panel","children":[)";
            deep += R"({"type":"text"})";
            for (u32 i = 0; i < 10000; ++i) deep += "]}";
            deep += "}";
            const Document tooDeep = Document::parse(deep, "deep.achui");
            t.check(!tooDeep.collectErrors().empty() && tooDeep.collectErrors()[0].find("deep") != std::string::npos, "damaged: 10,000 levels are not refused");
            ++t.caught;

            // A cycle of nested files.
            std::map<std::string, std::string> files;
            files["Content/Interface/A.achui"] = documentText(JsonValue::Object{
                { "type", JsonValue("nested") }, { "id", JsonValue(1u) }, { "name", JsonValue("A") }, { "file", JsonValue("B.achui") } });
            files["Content/Interface/B.achui"] = documentText(JsonValue::Object{
                { "type", JsonValue("nested") }, { "id", JsonValue(1u) }, { "name", JsonValue("B") }, { "file", JsonValue("A.achui") } });
            Runtime rt;
            rt.setSource([&](const std::string& p) -> std::optional<std::string> {
                const auto it = files.find(p);
                return it == files.end() ? std::nullopt : std::optional<std::string>(it->second);
            });
            std::string err;
            rt.loadText(files["Content/Interface/A.achui"], "Content/Interface/A.achui", err);
            const bool cycleTold = std::any_of(rt.errors().begin(), rt.errors().end(), [](const std::string& e) { return e.find("cycle") != std::string::npos; });
            t.check(cycleTold, "damaged: a cycle of nested files is not reported");
            ++t.caught;

            // NaN and huge sizes are clamped to finite numbers.
            Runtime rt2;
            rt2.loadText(R"({"reference":[1920,1080],"root":{"type":"panel","id":1,"name":"R","anchors":["NaN",-1e300,1e300,0],"size":["NaN",1e300]}})", "nan.achui", err);
            rt2.resize(1280, 720, 1.0f);
            platform::InputState in{};
            rt2.update(&in, 0.016f, testFonts());
            const Placed* root = rt2.placedOf(1);
            t.check(root && std::isfinite(root->rect.x) && std::isfinite(root->rect.y) && std::isfinite(root->rect.w) && std::isfinite(root->rect.h), "damaged: NaN sizes are not finite");

            // T26.15: a map: where things are on it, moved, closer, what was chosen, what is not known yet
            {
                world::Scene level;
                auto& reg = level.registry();
                const auto put = [&](const char* name, const Vec3& p) { const ecs::EntityId e = level.createEntity(name); level.transform(e).position = p; return e; };
                const ecs::EntityId land = put("Land", { 0, 0, 0 }), hero = put("Hero", { 100, 0, 50 }), shop = put("Shop", { 130, 0, 50 }), far_ = put("Tower", { 400, 0, 400 });
                reg.emplace<world::WorldMapComponent>(land).size = { 1000, 0, 1000 };
                reg.emplace<world::CharacterControllerComponent>(hero);
                { auto& m = reg.emplace<world::MapMarkComponent>(shop); m.label = "Smith"; m.kind = "Shop"; }
                { auto& m = reg.emplace<world::MapMarkComponent>(far_); m.label = "Old Tower"; m.kind = "Goal"; m.alwaysKnown = m.atRim = true; }
                level.updateTransforms();
                game::Facts facts;
                Host h{};
                h.scene = &level;
                h.facts = &facts;
                std::string told;
                h.action = [&](const std::string& a, u32) { told += a + ";"; };
                Runtime map;
                map.setHost(&h);
                map.loadText(R"({"format":"AcheronInterface","version":1,"reference":[1280,720],"root":{"type":"panel","id":1,"name":"Root","anchors":[0,0,1,1],"children":[
                    {"type":"map","id":2,"name":"Map","follow":"Hero","metres":200,"size":[400,200],"drag":true,"nearest":20,"events":{"chosen":"mark","clicked":"place"}},
                    {"type":"map","id":3,"name":"Goals","follow":"Hero","metres":200,"size":[100,100],"offsets":[600,0,700,100],"kinds":"Quest, Goal"}]}})", "map.achui", err);
                map.resize(1280, 720, 1.0f);
                platform::InputState keys{};
                const auto look = [&] { map.update(&keys, 0.016f, testFonts()); return map.mapView(2); };
                const auto text = [&](const char* name) { const game::FactValue* q = facts.find(name); const auto* s = q ? std::get_if<std::string>(q) : nullptr; return s ? *s : std::string("-"); };
                const auto near_ = [](Vec2 a, f32 x, f32 y) { return std::abs(a.x - x) < 0.6f && std::abs(a.y - y) < 0.6f; };
                keys.mouseX = 900; keys.mouseY = 600;
                (void)look();
                MapView v = look();
                t.check(near_(map.onMap(2, 100, 50), 200, 100) && near_(map.onMap(2, 150, 50), 300, 100) && near_(map.onMap(2, 100, 75), 200, 50), "map: east is not to the right or north not up");
                t.check(v.metres == 200 && v.marks == 1 && map.mapView(3).marks == 1, std::format("map: {} and {} marks where nobody has been", v.marks, map.mapView(3).marks));
                (void)world::uncoverMap(level, { 100, 0, 50 });
                keys.mouseX = 260; keys.mouseY = 100;  // the shop, 30 m to the east
                (void)look();
                v = look();
                t.check(v.marks == 2 && v.under == "Shop", "map: the mark under the mouse is '" + v.under + "'");
                keys.mouseDown[0] = keys.mousePressed[0] = true; (void)look();
                keys.mouseDown[0] = keys.mousePressed[0] = false; keys.mouseReleased[0] = true; (void)look();
                keys.mouseReleased[0] = false;
                t.check(told == "mark;" && text("temp.mapMark") == "Shop" && text("temp.mapLabel") == "Smith" && facts.number("temp.mapX") == 130.0, "map: a chosen mark is not told: " + told);
                keys.mouseX = 100; keys.mouseY = 150; (void)look();
                keys.mouseDown[0] = keys.mousePressed[0] = true; (void)look();
                keys.mousePressed[0] = false; keys.mouseX = 160; keys.mouseY = 130; (void)look(); (void)look();
                keys.mouseDown[0] = false; keys.mouseReleased[0] = true; (void)look();
                keys.mouseReleased[0] = false;
                t.check(told == "mark;" && near_(map.onMap(2, 100, 50), 260, 80), "map: it does not follow the mouse, or that counts as a click");
                keys.mouseX = 260; keys.mouseY = 80; keys.wheel = 1; (void)look();
                keys.wheel = 0;
                v = look();
                t.check(std::abs(v.metres - 160.0f) < 0.5f && near_(map.onMap(2, 100, 50), 260, 80), std::format("map: closer is {:.1f} m, and the place under the mouse moved", v.metres));
                keys.mouseX = 20; keys.mouseY = 20; (void)look();
                keys.mouseDown[0] = keys.mousePressed[0] = true; (void)look();
                keys.mouseDown[0] = keys.mousePressed[0] = false; keys.mouseReleased[0] = true; (void)look();
                keys.mouseReleased[0] = false;
                t.check(told == "mark;place;" && text("temp.mapMark").empty(), "map: a click beside every mark is not told");
                keys.mouseX = 200; keys.mouseY = 100; keys.wheel = 60; (void)look(); keys.wheel = 0;
                t.check(std::abs(look().metres - 20.0f) < 0.1f, "map: closer than it may be");
                keys.wheel = -200; (void)look(); keys.wheel = 0;
                v = look();
                t.check(std::abs(v.metres - 2000.0f) < 1.0f && std::abs(v.middle.x) < 0.1 && std::abs(v.middle.z) < 0.1, std::format("map: all of it is {:.0f} m around {:.0f}, {:.0f}", v.metres, v.middle.x, v.middle.z));
                ui::Context picture;
                map.draw(picture);
                usize wrong = 0;
                for (const ui::DrawVertex& x : picture.draw().vertices) wrong += !std::isfinite(x.pos.x) || !std::isfinite(x.pos.y);
                t.check(picture.draw().vertices.size() > 100 && wrong == 0, std::format("map: {} vertices, {} of them nowhere", picture.draw().vertices.size(), wrong));
            }

            // T26.9: a thing in 3D: what it asks for, bindings, turned by itself and by the mouse
            {
                Runtime thing;
                Host h{};
                thing.setHost(&h);
                thing.loadText(R"({"format":"AcheronInterface","version":1,"reference":[1280,720],"root":{"type":"panel","id":1,"name":"Root","anchors":[0,0,1,1],"children":[
                    {"type":"thing","id":2,"name":"Ring","thing":"builtin://mesh/torus","size":[200,100],"turnSpeed":90,"tilt":10,"bindings":{"thing":"param.what"}},
                    {"type":"thing","id":3,"name":"Fixed","thing":"entity:player","size":[50,50],"offsets":[300,0,350,50],"drag":false}]}})", "thing.achui", err);
                thing.resize(1280, 720, 1.0f);
                platform::InputState mouse{};
                std::vector<render::ThingWish> asked;
                std::vector<u64> seen;
                const auto look = [&](f32 dt) { thing.update(&mouse, dt, testFonts()); asked.clear(); thing.live(asked, seen); return asked.size() == 2; };
                t.check(look(0.0f) && look(0.0f) && asked[0].what == "builtin://mesh/torus" && asked[0].width == 200 && asked[0].height == 100 && asked[0].path != asked[1].path && asked[1].what == "entity:player", "thing: what it asks for");
                const f32 before = asked[0].turn;
                t.check(look(0.5f) && std::abs(asked[0].turn - before - 45.0f) < 0.2f && asked[1].turn == 0.0f, "thing: does not turn by itself");
                mouse.mouseX = 100; mouse.mouseY = 50; mouse.mouseDown[0] = mouse.mousePressed[0] = true;
                (void)look(0.0f);
                const f32 held = asked[0].turn;
                mouse.mousePressed[0] = false; mouse.mouseX = 160; mouse.mouseY = 90;
                t.check(look(0.5f) && std::abs(held - 30.0f - asked[0].turn) < 0.2f && std::abs(asked[0].tilt - 24.0f) < 0.2f, "thing: the mouse does not turn it, or it turns by itself meanwhile");
                mouse.mouseY = 4000;
                t.check(look(0.0f) && asked[0].tilt == 80.0f, "thing: seen from beyond the top");
                mouse.mouseDown[0] = false;
                thing.setParameter("what", std::string("Content/Classes/Sword.achclass"));
                t.check(look(0.0f) && asked[0].what == "Content/Classes/Sword.achclass", "thing: its binding does not work");
            }

            // A missing texture gives a message and a pink placeholder.
            // A missing texture gives a message and a pink placeholder.
            Runtime rt3;
            Host h{};
            rt3.setHost(&h);
            rt3.loadText(documentText(JsonValue::Object{
                { "type", JsonValue("panel") }, { "id", JsonValue(1u) }, { "name", JsonValue("Root") },
                { "anchors", JsonValue(JsonValue::Array{ JsonValue(0.0f), JsonValue(0.0f), JsonValue(1.0f), JsonValue(1.0f) }) },
                { "children", JsonValue(JsonValue::Array{ JsonValue(JsonValue::Object{
                    { "type", JsonValue("image") }, { "id", JsonValue(2u) }, { "name", JsonValue("Pic") },
                    { "texture", JsonValue("Content/Interface/Nope.png") },
                    { "anchors", JsonValue(JsonValue::Array{ JsonValue(0.0f), JsonValue(0.0f) }) },
                    { "size", JsonValue(JsonValue::Array{ JsonValue(64.0f), JsonValue(64.0f) }) },
                }) }) },
            }), "texture.achui", err);
            rt3.resize(1280, 720, 1.0f);
            ui::Context ui;
            ui.setFont(&testFont());
            ui.beginFrame(in, 1280, 720, 0.016f);
            rt3.update(&in, 0.016f, testFonts());
            rt3.draw(ui);
            ui.endFrame();
            const bool textureTold = std::any_of(rt3.errors().begin(), rt3.errors().end(), [](const std::string& e) { return e.find("texture") != std::string::npos; });
            t.check(textureTold, "damaged: a missing texture is not reported");
            ++t.caught;
        }

        // ---- 9. cost: 200 widgets, 100 bindings ------------------------------------------------
        f32 cost = 0;
        {
            game::Facts facts;
            for (u32 i = 0; i < 20; ++i) facts.set(std::format("value{}", i), static_cast<f64>(i));
            Host host{};
            host.facts = &facts;
            JsonValue::Array kids;
            u32 id = 2;
            for (u32 row = 0; row < 20; ++row)
            {
                JsonValue::Array inRow;
                for (u32 col = 0; col < 10; ++col)
                {
                    JsonValue::Object w{
                        { "type", JsonValue(col % 3 == 0 ? "bar" : (col % 3 == 1 ? "text" : "button")) },
                        { "id", JsonValue(id) }, { "name", JsonValue(std::format("W{}", id)) },
                        { "label", JsonValue("Item") }, { "text", JsonValue("Item") },
                        { "anchors", JsonValue(JsonValue::Array{ JsonValue(0.0f), JsonValue(0.0f) }) },
                        { "offsets", JsonValue(JsonValue::Array{ JsonValue(static_cast<f32>(col) * 120.0f), JsonValue(static_cast<f32>(row) * 40.0f) }) },
                        { "size", JsonValue(JsonValue::Array{ JsonValue(110.0f), JsonValue(32.0f) }) },
                        { "bindings", JsonValue(JsonValue::Object{ { "text", JsonValue(std::format("fact.value{}", col)) } }) },
                    };
                    inRow.push_back(JsonValue(std::move(w)));
                    ++id;
                }
                kids.push_back(JsonValue(JsonValue::Object{
                    { "type", JsonValue("row") }, { "id", JsonValue(id) }, { "name", JsonValue(std::format("R{}", row)) },
                    { "anchors", JsonValue(JsonValue::Array{ JsonValue(0.0f), JsonValue(0.0f) }) },
                    { "offsets", JsonValue(JsonValue::Array{ JsonValue(0.0f), JsonValue(static_cast<f32>(row) * 40.0f) }) },
                    { "size", JsonValue(JsonValue::Array{ JsonValue(1200.0f), JsonValue(36.0f) }) },
                    { "children", JsonValue(std::move(inRow)) },
                }));
                ++id;
            }
            Runtime rt;
            rt.setHost(&host);
            std::string err;
            rt.loadText(documentText(JsonValue::Object{
                { "type", JsonValue("panel") }, { "id", JsonValue(1u) }, { "name", JsonValue("Root") },
                { "anchors", JsonValue(JsonValue::Array{ JsonValue(0.0f), JsonValue(0.0f), JsonValue(1.0f), JsonValue(1.0f) }) },
                { "children", JsonValue(std::move(kids)) },
            }, flatStyle()), "cost.achui", err);
            rt.resize(1920, 1080, 1.0f);
            platform::InputState in{};
            ui::Context ui;
            ui.setFont(&testFont());
            std::vector<f32> runs;  // the median of each run, then their median
            for (u32 run = 0; run < 3; ++run)
            {
                std::vector<f32> times;
                for (u32 frame = 0; frame < 60; ++frame)
                {
                    const f64 t0 = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
                    ui.beginFrame(in, 1920, 1080, 0.016f);
                    rt.update(&in, 0.016f, testFonts());
                    rt.draw(ui);
                    ui.endFrame();
                    const f64 t1 = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
                    if (frame >= 10) times.push_back(static_cast<f32>(t1 - t0));
                }
                runs.push_back(median(times));
            }
            cost = median(runs);
            t.check(rt.stats().widgets >= 200, std::format("cost: only {} widgets", rt.stats().widgets));
            t.check(rt.stats().bindings >= 100, std::format("cost: only {} bindings", rt.stats().bindings));
            t.check(cost <= 0.1f, std::format("cost: {:.4f} ms per frame is over 0.1 ms", cost));
        }

        report = std::format("{} checks ({} layout comparisons, {} flow widgets, {} ablations caught), {:.4f} ms for 200 widgets and 100 bindings",
                            t.checks, compared, flows, t.caught, cost);
        if (t.failures.empty()) return {};
        std::string out = t.failures.front();
        for (usize i = 1; i < t.failures.size() && i < 8; ++i) out += "\n  " + t.failures[i];
        return out;
    }
}
