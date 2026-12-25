// Second self-test of the interface assets (T24.4, review): the rules a designer relies on, each in a small screen of its own.
#include <Acheron/UI/Interface.h>

#include <Acheron/Platform/AppWindow.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/Scene.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <map>
#include <string>

namespace acheron::achui
{
    namespace
    {
        [[nodiscard]] Fonts& rulesFonts()
        {
            static Fonts fonts([](ui::Font& f) { f.textureSrv = ui::kFontTexture | 1u; });  // measured and drawn, never seen
            return fonts;
        }

        // A screen of 1920 x 1080 with this content in its root.
        [[nodiscard]] std::string screen(const std::string& children, const std::string& more = {})
        {
            return R"({"format":"AcheronInterface","version":1,"reference":[1920,1080],)" + more +
                   R"("root":{"type":"panel","id":1,"name":"Root","anchors":[0,0,1,1],"children":[)" + children + "]}}";
        }

        struct Try
        {
            Runtime rt;
            Host host;
            platform::InputState in{};
            std::vector<std::string> actions;
            bool loaded{ false };
            explicit Try(const std::string& text, f32 w = 1920, f32 h = 1080, std::map<std::string, std::string> files = {}, const std::string& path = "Content/Interface/Try.achui")
            {
                host.action = [this](const std::string& a, u32) { actions.push_back(a); };
                rt.setSource([files = std::move(files)](const std::string& p) -> std::optional<std::string> {
                    const auto it = files.find(p);
                    return it == files.end() ? std::nullopt : std::optional<std::string>(it->second);
                });
                rt.setHost(&host);
                std::string error;
                loaded = rt.loadText(text, path, error);
                rt.resize(w, h, 1.0f);
                in.mouseX = in.mouseY = -1000.0f;
                step();
            }
            void step(f32 dt = 0.016f) { rt.update(&in, dt, rulesFonts()); }
            void key(i32 vk)
            {
                in.keyPressed[static_cast<u8>(vk)] = in.keyDown[static_cast<u8>(vk)] = true;
                step();
                in.keyPressed[static_cast<u8>(vk)] = in.keyDown[static_cast<u8>(vk)] = false;
                step();
            }
            [[nodiscard]] ui::Rect rect(u32 id) const { const Placed* p = rt.placedOf(id); return p ? p->rect : ui::Rect{}; }
        };
    }

    std::string checkInterfaceRules(std::string& report)
    {
        std::vector<std::string> bad;
        u32 checks = 0;
        const auto check = [&](bool ok, std::string what) { ++checks; if (!ok) bad.push_back(std::move(what)); };
        const std::string button = R"("type":"button","label":"Go","size":[200,40])";

        {   // What is in a hidden panel cannot be seen, clicked or focused.
            Try t(screen(R"({"type":"panel","id":2,"visible":false,"anchors":[0,0,1,1],"children":[{"id":3,)" + button + R"(,"events":{"clicked":"no"}}]})"));
            t.key(VK_RETURN);
            t.in.mouseX = 100; t.in.mouseY = 30;
            t.in.mousePressed[0] = t.in.mouseDown[0] = true; t.step();
            t.in.mousePressed[0] = t.in.mouseDown[0] = false; t.in.mouseReleased[0] = true; t.step();
            check(t.rt.focused() == 0 && t.actions.empty(), std::format("a button in a hidden panel: focus {}, {} actions", t.rt.focused(), t.actions.size()));
        }
        const auto click = [](Try& t, f32 x, f32 y) {
            t.in.mouseX = x; t.in.mouseY = y;
            t.in.mousePressed[0] = t.in.mouseDown[0] = true; t.step();
            t.in.mousePressed[0] = t.in.mouseDown[0] = false; t.in.mouseReleased[0] = true; t.step();
            t.in.mouseReleased[0] = false; };
        {   // What is disabled can be seen, not pressed, and the keys pass over it.
            Try t(screen(R"({"type":"column","id":2,"anchors":[0,0,1,1],"children":[{"id":3,)" + button + R"(},{"id":4,"enabled":false,)" + button + R"(,"events":{"clicked":"no"}},{"id":5,)" + button + "}]}"));
            const ui::Rect r = t.rect(4);
            click(t, r.x + 20, r.y + 20);
            const bool pressed = !t.actions.empty();
            t.rt.focus(3);
            t.key(VK_DOWN);
            check(r.h > 0 && !pressed && t.rt.focused() == 5, std::format("a disabled button: {}, the keys go to {}", pressed ? "pressed" : "not pressed", t.rt.focused()));
        }
        {   // A turned widget is where it is seen: this one stands upright.
            Try t(screen(R"({"type":"button","id":2,"label":"Go","offsets":[500,500,500,500],"size":[200,40],"pivot":[0.5,0.5],"transform":{"rotation":90},"events":{"clicked":"yes"}})"));
            const ui::Rect r = t.rect(2);
            click(t, r.x + r.w * 0.5f, r.y + 10);
            const usize on = t.actions.size();
            click(t, r.x + r.w * 0.5f + 80, r.y + r.h * 0.5f);
            check(r.h > 190 && r.w < 50 && on == 1 && t.actions.size() == 1, std::format("a turned button is {:.0f} x {:.0f}; {} on it, {} beside it", r.w, r.h, on, t.actions.size() - on));
        }
        {   // Down goes to the one below, not to a nearer one far to the side.
            const auto one = [&](u32 id, i32 x, i32 y) { return std::format("{{\"id\":{},{},\"offsets\":[{},{},{},{}]}}", id, button, x, y, x, y); };
            Try t(screen(one(2, 100, 100) + "," + one(3, 700, 160) + "," + one(4, 100, 260)));
            t.rt.focus(2);
            t.key(VK_DOWN);
            check(t.rt.focused() == 4, std::format("down goes to {}", t.rt.focused()));
        }
        {   // A list shows the rows it has now, also when only a value in them changed.
            Try t(screen(R"({"type":"list","id":2,"list":"wares","size":[300,200],"children":[{"type":"text","id":3,"bindings":{"text":"row.name"}}]})"));
            const auto rows = [&](std::vector<std::string> names) {
                std::vector<Row> out;
                for (std::string& n : names) out.push_back({ { { "name", game::FactValue(std::move(n)) } } });
                t.host.setList("wares", std::move(out));
                t.step(); };
            rows({ "Bow", "Axe" });
            const std::string first = t.rt.valueText(3, 1);
            rows({ "Bow", "Sword" });
            const std::string second = t.rt.valueText(3, 1);
            rows({ "Bow" });
            check(first == "Axe" && second == "Sword" && !t.rt.placedOf(3, 1), std::format("a list: '{}', then '{}'", first, second));
        }
        {   // Without a size of its own a widget in a row is as large as its content.
            Try t(screen(R"({"type":"row","id":2,"anchors":[0,0,1,0],"offsets":[0,0,0,60],"children":[{"type":"text","id":3,"text":"Hello"},{"type":"button","id":4,"label":"World"}]})"));
            check(t.rect(3).w > 20 && t.rect(4).w > 20 && t.rect(4).x >= t.rect(3).right(), std::format("row: text {:.0f} wide, button {:.0f} wide", t.rect(3).w, t.rect(4).w));
        }
        {   // Right on a slider changes the slider and nothing else.
            Try t(screen(R"({"type":"slider","id":2,"size":[200,30],"value":0.5,"min":0,"max":1},{"type":"checkbox","id":3,"label":"C","offsets":[400,0,400,0],"size":[200,30]})"));
            t.key(VK_RIGHT);
            check(t.rt.focused() == 2 && t.rt.valueNumber(2) > 0.51f && !t.rt.valueFlag(3), std::format("slider: focus {}, value {:.2f}, the check box beside it is {}", t.rt.focused(), t.rt.valueNumber(2), t.rt.valueFlag(3) ? "on" : "off"));
        }
        {   // The wheel scrolls a list also when the mouse is over one of its buttons.
            std::string rows;
            for (u32 i = 0; i < 20; ++i) rows += std::format("{}{{\"id\":{},{}}}", i ? "," : "", 10 + i, button);
            Try t(screen(R"({"type":"scroll","id":2,"size":[300,200],"children":[)" + rows + "]}"));
            const f32 before = t.rect(10).y;
            t.in.mouseX = 100; t.in.mouseY = before + 20;
            t.in.wheel = -2; t.step(); t.in.wheel = 0; t.step();
            check(t.rect(10).y < before - 10, "the wheel over a button does not scroll its list");
            for (u32 i = 0; i < 19; ++i) t.key(VK_DOWN);
            const ui::Rect f = t.rect(t.rt.focused());
            check(t.rt.focused() == 29 && f.y >= -1 && f.bottom() <= 201, std::format("the focus in a long list: widget {} at {:.0f}..{:.0f} of 0..200", t.rt.focused(), f.y, f.bottom()));
        }
        {   // A nested file names its own files from where it is.
            const std::map<std::string, std::string> files{
                { "Content/Interface/Parts/Outer.achui", screen(R"({"type":"nested","id":2,"file":"Inner.achui","anchors":[0,0,1,1]})") },
                { "Content/Interface/Parts/Inner.achui", screen("{\"id\":2," + button + "}") } };
            Try t(screen(R"({"type":"nested","id":2,"file":"Parts/Outer.achui","anchors":[0,0,1,1]})"), 1920, 1080, files);
            check(t.rt.errors().empty(), t.rt.errors().empty() ? "" : "nested in another folder: " + t.rt.errors().front());
        }
        {   // On a wide screen the edges are the edges of the screen.
            Try t(screen(R"({"type":"panel","id":2,"anchors":[1,1,1,1],"pivot":[1,1],"size":[100,50]})"), 2560, 1080);
            check(std::abs(t.rect(2).right() - 2560) < 1 && std::abs(t.rect(1).w - 2560) < 1, std::format("21:9: the corner is at {:.0f} of 2560", t.rect(2).right()));
        }
        {   // A file that is not an interface is refused, so that the caller can do something else.
            Try t("{ \"root\": ");
            check(!t.loaded, "a damaged file counts as loaded");
        }
        {   // "close" says that it closed, and the track "close" is seen to its end.
            Try t(screen("{\"id\":2," + button + R"(,"events":{"clicked":"close"}})", R"("animations":{"close":{"time":0.5,"opacity":[1,0]}},)"));
            t.rt.document().root.events["closed"] = "gone";
            t.key(VK_RETURN);
            check(std::count(t.actions.begin(), t.actions.end(), "gone") == 1, "closing by a button fires no 'closed'");
        }
        {   // What becomes hidden leaves no hole, in the same frame.
            Try t(screen(R"({"type":"column","id":2,"anchors":[0,0,1,1],"children":[{"id":3,)" + button + R"(,"bindings":{"visible":"param.first"}},{"id":4,)" + button + "}]}"));
            const f32 without = t.rect(4).y;
            t.rt.setParameter("first", 1.0f);
            t.step();
            check(t.rect(4).y > without + 20, std::format("a widget that appears moves the next one by {:.0f}", t.rect(4).y - without));
        }
        {   // Colours the code draws with are the ones it means: the groove of a slider is solid grey.
            Try t(screen(R"({"type":"slider","id":2,"size":[200,30],"value":0.5,"min":0,"max":1})"));
            ui::Context ui;
            static ui::Font font;
            (void)font.build(L"Segoe UI", 18);
            ui.setFont(&font);
            ui.beginFrame(t.in, 1920, 1080, 0.016f);
            t.rt.draw(ui);
            bool red = false;
            for (const ui::DrawVertex& v : ui.draw().vertices) red = red || ((v.color & 0xFF) == 0xFF && ((v.color >> 8) & 0xFF) == 0x40 && ((v.color >> 16) & 0xFF) == 0x40);
            ui.endFrame();
            check(!red, "the groove of a slider is red");
        }
        {   // Files that contain each other ten times over do not fill the memory.
            std::map<std::string, std::string> files;
            for (u32 level = 0; level < 5; ++level)
            {
                std::string kids;
                for (u32 i = 0; i < 10; ++i) kids += std::format("{}{{\"type\":\"nested\",\"id\":{},\"file\":\"L{}.achui\"}}", i ? "," : "", i + 2, level + 1);
                files[std::format("Content/Interface/L{}.achui", level)] = screen(kids);
            }
            files["Content/Interface/L5.achui"] = screen("");
            Try t(files["Content/Interface/L0.achui"], 1920, 1080, files);
            check(t.rt.document().widgetCount() < 20000, std::format("five levels of files become {} widgets", t.rt.document().widgetCount()));
        }
        {   // A binding still reads the right entity when many others came, and after it was made again.
            world::Scene scene;
            const auto make = [&](const std::string& name, const char* list) {
                const ecs::EntityId e = scene.createEntity(name);
                scene.registry().emplace<world::AttributesComponent>(e).list = list;
                return e;
            };
            ecs::EntityId player = make("Player", "health 80");
            Try t(screen(R"({"type":"bar","id":2,"size":[200,30],"bindings":{"fill":"Player.health"}})"));
            t.host.scene = &scene;
            t.rt.setHost(&t.host);
            t.step();
            for (u32 i = 0; i < 3000; ++i) (void)make(std::format("Other{}", i), "health 5");
            for (auto& a : world::attributesOf(scene, player)->run.attributes) if (a.name == "health") a.value = 33;
            t.step();
            check(std::abs(t.rt.valueNumber(2) - 33) < 0.01f, std::format("health after 3,000 new entities: {} instead of 33", t.rt.valueNumber(2)));
        }

        report = std::format("{} rules", checks);
        std::string out;
        for (const std::string& b : bad) out += (out.empty() ? "" : "\n  ") + b;
        return out;
    }
}
