// T21.3: self-test of AcheronScript and of scripted classes.
#include "ScriptNatives.h"
#include "ScriptVm.h"
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Entity/GameModule.h>
#include <Acheron/Script/ScriptLogic.h>
#include <Acheron/VFX/Effect.h>
#include <Acheron/World/Scene.h>
#include <Acheron/World/WeatherKind.h>
#include <cmath>
#include <filesystem>
#include <format>

namespace acheron::script
{
    using ecs::EntityId;
    using entity::EntityRuntime;
    using world::Scene;

    namespace
    {
        const char* const kInteractable = R"({ "format": "AcheronClass", "version": 1, "name": "Interactable", "settings": { "logic": "selftest://Interactable.achscript", "updateSleep": 50 },
            "properties": [ { "name": "reach", "type": "Float", "default": 2 } ] })";
        const char* const kInteractableScript = R"(
            property uses : Int = 0
            var last = nil
            on interact(from) { uses += 1; last = from }
            fn describe() { return "a thing" }
            fn whoAmI() { return describe() + "!" }
        )";
        const char* const kDoor = R"({ "format": "AcheronClass", "version": 1, "name": "Door", "parent": "selftest://Interactable", "settings": { "logic": "selftest://Door.achscript" },
            "values": { "openAngle": 80 }, "children": [ { "id": "Leaf", "components": { "Light": { "intensity": 1 } }, "children": [ { "id": "Handle" } ] } ] })";
        const char* const kDoorScript = R"(
            // Opens over half a second and closes by itself.
            property openAngle : Float = 90 (min 0, max 180, tooltip "How far it opens")
            property color : Color = vec3(1, 0.5, 0)
            property kind : Enum(Wood, Iron) = "Iron"
            property tags : String[] = ["a", "b"]
            var state = "closed"
            var ticks = 0
            var log2 = []

            on start() { Leaf.Light.color = color; every 0.25 { ticks += 1; if (ticks == 4) { break } } }
            on interact(from) {
                if (state != "closed") { return }
                state = "opening"
                var turned = 0
                while (turned < openAngle) {
                    turned = approach(turned, openAngle, 40)
                    Leaf.Transform.rotation.y = turned
                    wait 0.25
                }
                state = "open"
                send self.closeLater(from, uses) after 1
            }
            on closeLater(from, n) {
                add(log2, n)
                add(log2, from == sender)
                add(log2, sender == self)
                Leaf.Transform.rotation = vec3(0, 0, 0)
                state = "closed"
            }
            fn describe() { return kind + " door, not " + super.describe() }
            fn isOpen() { return state == "open" }
        )";
        const char* const kSilent = R"({ "format": "AcheronClass", "version": 1, "name": "Silent", "parent": "selftest://Door", "settings": { "logic": "selftest://Silent.achscript" } })";
        const char* const kSilentScript = R"(
            property locked = true
            override on interact(from) { if (!locked) { super(from) } }
        )";

        u64 addClass(content::AssetDatabase& assets, const std::string& path, const std::string& json)
        {
            content::ClassAsset c{};
            c.name = path.substr(path.rfind('/') + 1);
            c.json = json;
            return assets.addClass(path, std::move(c));
        }

        u64 addScript(content::AssetDatabase& assets, const std::string& path, const std::string& source)
        {
            content::ScriptAsset s{};
            s.source = source;
            return assets.addScript(path, std::move(s));
        }

        // Runs fn f() of a script without a class; the text of its result, or "error: ...".
        std::string eval(content::AssetDatabase& assets, const std::string& source, const std::function<std::string(Scene&)>& after = {})
        {
            std::string error;
            const auto program = compileProgram({ { "", &source } }, nullptr, error);
            if (!program) return "error: " + error;
            Scene scene;
            ScriptHost host{ &scene, &assets, nullptr, nullptr, nullptr, 0.0, nullptr };
            ScriptInstance i(program, scene.createEntity("Test"));
            i.setup(host);
            Value v;
            const auto f = program->functions.find("f");
            if (f == program->functions.end()) return "error: no f";
            if (!i.run(host, f->second, {}, ecs::kNullEntity, &v)) return "error: " + i.error();
            return after ? after(scene) : v.toString();
        }
    }

    void checkScripts(content::AssetDatabase& assets, const std::function<void(bool, const char*)>& check)
    {
        const auto is = [&](const char* source, std::string_view wanted, const char* what) {
            const std::string got = eval(assets, source);
            if (got != wanted) ACH_LOG_WARN("Script", "'{}' gave '{}', not '{}'", source, got, wanted);
            check(got == wanted, what);
        };
        const auto fails = [&](const char* source, std::string_view part, const char* what) {
            const std::string got = eval(assets, source);
            if (!got.starts_with("error") || got.find(part) == std::string::npos) ACH_LOG_WARN("Script", "'{}' gave '{}', not an error with '{}'", source, got, part);
            check(got.starts_with("error") && got.find(part) != std::string::npos, what);
        };
        // ---- the language ----
        is("fn f() { return 1 + 2 * 3 - 4 / 2 % 3 }", "5", "T21.3: precedence");
        is("fn f() { var a = 5; var b = a + (a = 1); return b * 10 + a }", "61", "T21.3: values are read from left to right");
        is("fn f() { var a = 1; a = a > 0 && a < 5; return a }", "true", "T21.3: a variable in its own condition");
        is("fn f() { var s = 0; for (var i = 0; i < 10; i += 1) { if (i == 3) { continue } if (i == 6) { break } s += i } return s }", "12", "T21.3: break and continue");
        is("fn f() { var s = 0; for (x in [1, 2, 3]) { for (y in 3) { if (y == 2) { continue } s += x * y } } return s }", "6", "T21.3: loops over lists and numbers");
        is("fn f() { var v = vec3(1, 2, 3); v.y = 7; v.z += 1; v *= 2; return v }", "(2.000, 14.000, 8.000)", "T21.3: parts of a vec3");
        is("fn f() { var l = [1, [2, 3], \"x\"]; l[1][0] = 9; l.add(vec3(1).x); return str(l[1]) + l.count + l.contains(\"x\") }", "[9, 3]4true", "T21.3: lists");
        is("fn fib(n) { return n < 2 ? n : fib(n - 1) + fib(n - 2) } fn f() { return fib(15) }", "610", "T21.3: recursion");
        is("var a = 2; var b = a * 3; a = b + 1; fn g(x, y) { return y == nil ? x : y } fn f() { return g(a) * 100 + g(1, b) }", "706", "T21.3: starting values in order, missing arguments");
        is("fn f() { if (true) q = 4; for (var i = 0; i < 2; i = i + 1) q = q + 1; return q }", "6", "T21.3: old scripts make variables by assigning");
        is("fn f() { return clamp(5, 1, 3) + lerp(0, 10, 0.5) + max(1, 2) + (5).abs() }", "15", "T21.3: functions and their dotted form");
        // ---- effects (T25.5) ----
        {
            std::string wrong;
            const u64 id = assets.addEffect("selftest://ScriptSpark", {});
            (void)vfx::updateEffectAsset(assets, id, vfx::writeEffect(vfx::sampleEffect("Sparks")), wrong);
            const std::string got = eval(assets, "fn f() { var e = playEffect(\"selftest://ScriptSpark\", vec3(1, 2, 3), nil, 2); setEffectValue(e, \"size\", 3); setEffectValue(e, \"colour\", vec3(1, 0, 0)); setEmitterPlaying(e, false); restartEffect(e) }",
                [&](Scene& scene) {
                    std::string s = "none";
                    scene.registry().each<world::EffectComponent>([&](EntityId e, world::EffectComponent& c) {
                        const auto v = vfx::readEffectValues(c.values);
                        s = std::format("{} {} {} {} {} {} {}", c.effect.id == id, scene.transform(e).position.y, c.scale * scene.transform(e).scale.x, v.size(), v.empty() ? 0.0f : v[0].second.x, c.playing && c.restart, c.removeWhenDone); });
                    return s; });
            if (got != "true 2 2 2 3 true true") ACH_LOG_WARN("Script", "effects by script: {}", got);
            check(got == "true 2 2 2 3 true true", "T25.5: a script plays an effect and changes it");
            fails("fn f() { playEffect(\"selftest://None\", vec3(0)) }", "there is no effect", "T25.5: a script asks for an effect that is not there");
        }
        fails("fn f() { while (true) { } }", "step limit", "T21.3: endless loops end");
        fails("fn f() { return [1, 2][5] }", "Line 1: the list has 2", "T21.3: a wrong index is an error with its line");
        fails("fn f() {\n\n return nothing }", "Line 3", "T21.3: an unknown name is an error with its line");
        fails("fn f() { return clamp(1) }", "clamp(x, low, high)", "T21.3: wrong arguments show the right ones");
        fails("fn f() { var x = (1 + ; }", "not expected", "T21.3: a syntax error is reported");

        // ---- classes ----
        (void)addScript(assets, "selftest://Interactable.achscript", kInteractableScript);
        (void)addScript(assets, "selftest://Door.achscript", kDoorScript);
        (void)addScript(assets, "selftest://Silent.achscript", kSilentScript);
        (void)addClass(assets, "selftest://Interactable", kInteractable);
        const u64 doorId   = addClass(assets, "selftest://Door", kDoor);
        const u64 silentId = addClass(assets, "selftest://Silent", kSilent);
        entity::ClassLibrary& lib = assets.classLibrary();
        const auto door = lib.find(doorId);
        std::string error;
        const bool compiled = door && compileClass(assets, *door, error);
        if (!compiled) ACH_LOG_WARN("Script", "{}", error);
        const reflect::FieldInfo* angle = door ? door->properties->field("openAngle") : nullptr;
        check(compiled && door->logic.size() == 2 && door->properties->fields.size() == 6 && angle && angle->max == 180.0f && !angle->tooltip.empty(), "T21.3: a script's properties belong to its class");
        if (!compiled) return;

        Scene scene;
        EntityRuntime rt;
        rt.useRates = false;
        const EntityId d = lib.spawn(scene, doorId, {}), s = lib.spawn(scene, silentId, { 1.0, 0.0, 0.0 }), who = scene.createEntity("Visitor");
        const auto value = [&](EntityId e, std::string_view name) { const Value* v = scriptVariable(rt, e, name); return v ? v->toString() : std::string("?"); };
        const auto property = [&](EntityId e, std::string_view name) { return scene.registry().get<entity::ClassInstanceComponent>(e).values.find<i32>(name); };
        const EntityId leaf = scene.childrenOf(d)[0];
        rt.begin(scene, assets);
        const auto run = [&](f32 seconds) { for (i32 i = 0; i < static_cast<i32>(std::lround(seconds * 20.0f)); ++i) rt.tick(0.05f, {}); };
        rt.tick(0.05f, {});
        check(scene.registry().get<world::LightComponent>(leaf).color.y == 0.5f && value(d, "state") == "closed", "T21.3: start, fields of a part's component");
        const entity::MessageType interact = rt.declareMessage("interact");
        rt.send(who, d, interact, { reflect::EntityRef{ scene.uuid(who) } });
        rt.send(who, s, interact, { reflect::EntityRef{ scene.uuid(who) } });
        rt.tick(0.05f, {});
        check(value(d, "state") == "opening" && std::abs(scene.transform(leaf).rotation.toEulerDegrees().y - 40.0f) < 0.01f && *property(d, "uses") == 1 && value(d, "last") != "nil",
              "T21.3: a message reaches the script of the parent class, then the own one");
        check(value(s, "state") == "closed" && *property(s, "uses") == 0, "T21.3: override keeps a message from the parent class");
        run(0.25f);
        const f32 half = scene.transform(leaf).rotation.toEulerDegrees().y;
        run(0.3f);
        check(std::abs(half - 80.0f) < 0.01f && value(d, "state") == "open", "T21.3: a handler waits and goes on");
        check(value(d, "ticks") == "2", "T21.3: every 0.25 seconds");
        run(1.1f);
        check(value(d, "state") == "closed" && value(d, "log2") == "[1, false, true]" && value(d, "ticks") == "4", "T21.3: a delayed message, break ends 'every'");

        *scene.registry().get<entity::ClassInstanceComponent>(s).values.find<bool>("locked") = false;
        rt.send(who, s, interact, {});
        rt.tick(0.05f, {});
        check(value(s, "state") == "opening" && *property(s, "uses") == 1, "T21.3: super passes a message on");
        {
            // Another entity's functions, variables and properties.
            ScriptInstance* i = instanceOf(rt, d);
            ScriptHost host{ &scene, &assets, nullptr, nullptr, &rt, rt.time(), nullptr };
            Value v;
            (void)i->run(host, i->program().functions.at("whoAmI"), {}, ecs::kNullEntity, &v);
            check(v.toString() == "Iron door, not a thing!", "T21.3: functions of a later class are called by the earlier one, super.f()");
            const std::string other = R"(
                property target : Entity
                var got = []
                var hits = 0
                var made = nil
                on look() {
                    got = [target.isOpen(), target.state, target.openAngle, findAll("Door").count, target.isA("Interactable")]
                    target.openAngle = 33
                    target.ticks += 10
                    self.Transform.position.x += 5
                }
                on collision(other, speed) { hits += speed; if (other == target) { hits += 100 } }
                on make() { made = spawn("selftest://Door", vec3(3, 0, 0)); made.Leaf2 = 1 }
                on follow() { wait until target.state == "opening"; got = "seen at once"; wait; got = "a frame later" }
                on bye() { destroy(); target.interact() }
            )";
            (void)addScript(assets, "selftest://Other.achscript", other);
            const u64 otherId = addClass(assets, "selftest://Other", R"({ "format": "AcheronClass", "version": 1, "name": "Other", "settings": { "logic": "selftest://Other.achscript" } })");
            const EntityId o = lib.spawn(scene, otherId, {});
            scene.registry().get<entity::ClassInstanceComponent>(o).values.find<reflect::EntityRef>("target")->uuid = scene.uuid(d);
            scene.registry().get<entity::ClassInstanceComponent>(d).values.find<f32>("openAngle")[0] = 80.0f;
            const auto tell = [&](const char* m) { rt.send(who, o, rt.declareMessage(m)); rt.tick(0.05f, {}); };
            tell("look");
            check(value(o, "got") == "[false, closed, 80, 2, true]" && value(d, "ticks") == "14" && scene.transform(o).position.x == 5.0 &&
                  *scene.registry().get<entity::ClassInstanceComponent>(d).values.find<f32>("openAngle") == 33.0f, "T21.3: functions, variables and properties of another entity");
            rt.collided(leaf, o, 3.0f);
            rt.tick(0.05f, {});
            check(value(o, "hits") == "3", "T21.3: collisions arrive as messages");
            tell("make");
            const Value* made = scriptVariable(rt, o, "made");
            check(made && scene.isValid(made->toEntity()) && value(made->toEntity(), "state") == "closed", "T21.3: a script makes an entity, an error in it stops only the handler");
            tell("follow");
            rt.send(who, d, interact);
            rt.tick(0.05f, {});
            const std::string first = value(o, "got");
            rt.tick(0.05f, {});
            check(first == "seen at once" && value(o, "got") == "a frame later", "T21.3: waiting for a condition and for a frame");
            tell("bye");
            check(!scene.isValid(o), "T21.3: a script ends its entity");
            run(3.0f);
        }

        // ---- reload while running: variables stay, new ones get their value, waiting code is dropped ----
        *property(d, "uses") = 7;
        const std::string logBefore = value(d, "log2");
        (void)assets.addScript("selftest://Door.achscript", [] { content::ScriptAsset a{}; a.source = std::string(kDoorScript) + "\nvar fresh = 5\nproperty extra = 3\non poke() { ticks = 100 + fresh + extra }"; return a; }());
        lib.forgetLogic("selftest://Door.achscript");
        (void)lib.refresh(scene);
        rt.send(who, d, rt.declareMessage("poke"));
        rt.tick(0.05f, {});
        check(value(d, "ticks") == "108" && value(d, "log2") == logBefore && *property(d, "uses") == 7 && rt.stats().reloaded == 3, "T21.3: a script is exchanged while it runs");

        // A broken version: the old one goes on.
        (void)addScript(assets, "selftest://Door.achscript", std::string(kDoorScript) + "\non poke() { nonsense = 1 }");
        lib.forgetLogic("selftest://Door.achscript");
        (void)lib.refresh(scene);
        rt.send(who, d, rt.declareMessage("poke"));
        rt.tick(0.05f, {});
        check(value(d, "ticks") == "108" && value(d, "fresh") == "5", "T21.3: a script that does not compile does not stop the old one");
        rt.end();
        (void)addScript(assets, "selftest://Door.achscript", kDoorScript);
        lib.forgetLogic("selftest://Door.achscript");

        // ---- T26.1: a script asks for weather and for a strike ----
        if (const u64 lights = world::findWeather(assets, "Northern Lights"), snow = world::findWeather(assets, "snow"); lights != 0 && snow != 0)
        {
            world::Scene outside;
            const EntityId sky = outside.createEntity("Sky");
            outside.registry().emplace<world::EnvironmentComponent>(sky);
            outside.registry().emplace<world::WeatherCycleComponent>(sky);
            outside.weatherNow().active = true;
            outside.weatherNow().kind = snow;
            outside.weatherNow().rain = 0.25f;
            (void)addScript(assets, "selftest://Sky.achscript", "var seen = \"\"\non start() { seen = weather() + \" \" + weather(\"rain\")\n setWeather(\"northern lights\", 2)\n strikeLightning(vec3(300, 0, 400)) }");
            const u64 skyClass = addClass(assets, "selftest://SkyMaker", R"({ "format": "AcheronClass", "version": 1, "name": "SkyMaker", "settings": { "logic": "selftest://Sky.achscript" } })");
            const EntityId maker = lib.spawn(outside, skyClass, {});
            rt.begin(outside, assets);
            rt.tick(0.05f, {});
            const world::EnvironmentComponent& env = outside.registry().get<world::EnvironmentComponent>(sky);
            std::vector<world::WeatherStrike>& strikes = outside.weatherNow().strikes;
            u32 chance = 1;
            world::stepStrikes(strikes, {}, {}, 0.0f, chance);
            check(value(maker, "seen") == "Snow 0.25" && env.weatherKind.id == lights && env.weatherEnabled && env.weatherTransitionSeconds == 2.0f && !outside.registry().get<world::WeatherCycleComponent>(sky).enabled &&
                  strikes.size() == 1 && strikes[0].bolt && std::abs(strikes[0].distance - 500.0f) < 0.1f, "T26.1: a script asks for weather and for a strike of lightning");
            rt.end();
        }

        // ---- C++ from the game module: the same door on the same parent class, and a script on top of it ----
        std::error_code ec;
        if (!std::filesystem::exists("GameModule.dll", ec)) { ACH_LOG_WARN("Script", "No GameModule.dll: its tests are left out."); return; }
        entity::GameModule module;
        module.watch("GameModule.dll", "ModuleCache/Test");
        std::vector<std::string> names;
        const bool loaded = module.poll(names);
        const u64 cppId = addClass(assets, "selftest://CppDoor", R"({ "format": "AcheronClass", "version": 1, "name": "CppDoor", "parent": "selftest://Interactable",
            "settings": { "logic": "Door" }, "values": { "openAngle": 60, "seconds": 0.5 }, "children": [ { "id": "Leaf" } ] })");
        (void)addScript(assets, "selftest://Bell.achscript", "var rings = 0\non interact(from) { rings += 1; wait 0.1; rings += 10 }\noverride on collision(o, s) { }");
        const u64 bellId = addClass(assets, "selftest://BellDoor", R"({ "format": "AcheronClass", "version": 1, "name": "BellDoor", "parent": "selftest://CppDoor", "settings": { "logic": "selftest://Bell.achscript" } })");
        const auto cpp = lib.find(cppId);
        const reflect::FieldInfo* cppAngle = cpp ? cpp->properties->field("openAngle") : nullptr;
        check(loaded && cppAngle && cppAngle->max == 180.0f && !cpp->properties->field("open") && cpp->properties->field("uses"), "T21.3: C++ logic from the game module has its fields as properties");
        if (!cppAngle) return;
        const EntityId x = lib.spawn(scene, cppId, {}), y = lib.spawn(scene, bellId, {});
        rt.begin(scene, assets);
        rt.tick(0.05f, {});
        rt.send(who, x, interact, { reflect::EntityRef{ scene.uuid(who) } });
        rt.send(who, y, interact, { reflect::EntityRef{ scene.uuid(who) } });
        run(0.25f);
        const auto leafAngle = [&](EntityId e) { return scene.transform(scene.childrenOf(e)[0]).rotation.toEulerDegrees().y; };
        const f32 onWay = leafAngle(x);
        check(onWay > 25.0f && onWay < 45.0f && *property(x, "uses") == 1 && *property(y, "uses") == 1 && value(y, "rings") == "11" && std::abs(leafAngle(y) - onWay) < 0.01f,
              "T21.3: script below C++ and C++ below script get the same message");

        // The module is loaded again (another copy, as after a build) while the doors move.
        entity::GameModule again;
        again.watch("GameModule.dll", "ModuleCache/Test2");
        names.clear();
        (void)again.poll(names);
        for (const std::string& n : names) lib.forgetLogic(n);
        (void)lib.refresh(scene);
        const entity::EntityLogic* before = rt.logicOf(x);
        rt.tick(0.05f, {});
        const bool exchanged = rt.logicOf(x) != before && rt.stats().reloaded >= 2;
        const f32 next = leafAngle(x);
        run(0.5f);
        check(exchanged && next > onWay && next < onWay + 10.0f && std::abs(leafAngle(x) - 60.0f) < 0.01f && value(y, "rings") == "11", "T21.3: the module is exchanged while its doors move, they go on");
        rt.end();
    }
}
