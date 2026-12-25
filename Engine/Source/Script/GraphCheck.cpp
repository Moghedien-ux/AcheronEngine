// T21.4: self-test of the logic graphs: what they become, where they fail, watching and stopping them.
#include "ScriptAst.h"
#include "ScriptVm.h"
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Entity/EntityRuntime.h>
#include <Acheron/Script/LogicGraph.h>
#include <Acheron/Script/ScriptLogic.h>
#include <Acheron/World/Scene.h>
#include <chrono>
#include <cmath>

namespace acheron::script
{
    using ecs::EntityId;

    void checkGraphs(content::AssetDatabase& assets, const std::function<void(bool, const char*)>& check)
    {
        LogicGraph g;
        const auto add = [&](const char* kind, const char* name = "", std::vector<std::string> params = {}, std::map<std::string, JsonValue> values = {}) {
            g.nodes.push_back({ g.nextId, kind, name, {}, std::move(params), std::move(values), false });
            return g.nextId++; };
        const auto link = [&](u32 from, const char* out, u32 to, const char* in = "do") { if (!g.connect(from, out, to, in)) ACH_LOG_WARN("Script", "graph test: no wire {}.{} -> {}.{}", from, out, to, in); };
        const auto errorOf = [&] { Script s; std::string error; return graphToScript(g, s, error) ? std::string("none") : error; };

        // ---- one graph with every way of the flow ----
        // on go(n): result = [] ; if (n > 2) { r = pick([n]) } else { r = pick([-n]) } meets; add(result, picked); for each, while, sequence, every, after
        g.variables = { { "result", JsonValue::Array{} }, { "count", 0 }, { "text", "" } };
        const u32 go = add("message", "go", { "n" });
        const u32 more = add("op", ">", {}, { { "b", 2 } });
        const u32 branch = add("branch");
        const u32 yes = add("set", "text", {}, { { "value", "big" } }), no = add("set", "text", {}, { { "value", "small" } });
        const u32 result = add("get", "result"), count = add("get", "count"), text = add("get", "text");
        const u32 note = add("call", "add");  // where both ways meet
        const u32 each = add("foreach");
        const u32 odd = add("expression", "a % 2 == 1");
        const u32 skip = add("branch"), next = add("continue");
        const u32 sum = add("set", "count", { "+=" });
        const u32 loop = add("while"), below = add("op", "<", {}, { { "b", 100 } }), twice = add("set", "count", { "*=" }, { { "value", 2 } });
        const u32 sequence = add("sequence", "3");
        const u32 first = add("call", "add", {}, { { "x", "first" } }), last = add("call", "add", {}, { { "x", "last" } });
        const u32 after = add("after", "", {}, { { "seconds", 0.2 } }), later = add("call", "add", {}, { { "x", "later" } });
        const u32 every = add("every", "", {}, { { "seconds", 0.1 } }), tick = add("call", "add", {}, { { "x", "tick" } });
        const u32 total = add("call", "add");
        link(go, "then", branch); link(go, "n", more, "a"); link(more, "value", branch, "if");
        link(branch, "true", yes); link(branch, "false", no); link(yes, "then", note); link(no, "then", note);
        for (const u32 n : { note, first, last, later, tick, total }) link(result, "value", n, "list");
        link(text, "value", note, "x"); link(note, "then", each); link(go, "n", each, "in");
        link(each, "body", skip); link(each, "element", odd, "a"); link(odd, "value", skip, "if"); link(skip, "true", next); link(skip, "false", sum); link(each, "element", sum, "value");
        link(each, "done", loop); link(count, "value", below, "a"); link(below, "value", loop, "while"); link(loop, "body", twice); link(loop, "done", total);
        link(count, "value", total, "x"); link(total, "then", sequence); link(sequence, "1", first); link(sequence, "2", after); link(after, "later", later); link(sequence, "3", last); link(last, "then", every); link(every, "body", tick);
        const std::string whole = writeGraph(g);
        {
            LogicGraph again;
            std::string error;
            check(readGraph(whole, again, error) && writeGraph(again) == whole && again.nextId == g.nextId, "T21.4: a graph survives saving and loading");
        }
        const auto addScript = [&](const std::string& path, const std::string& source) { content::ScriptAsset s{}; s.name = path; s.source = source; (void)assets.addScript(path, std::move(s)); };
        const auto addClass = [&](const std::string& name, const std::string& logic) {
            content::ClassAsset c{};
            c.name = name;
            c.json = std::format(R"({{ "format": "AcheronClass", "version": 1, "name": "{}", "settings": {{ "logic": "{}" }} }})", name, logic);
            return assets.addClass("selftest://" + name, std::move(c)); };
        addScript("selftest://Flow.achgraph", whole);
        const u64 flow = addClass("Flow", "selftest://Flow.achgraph");
        world::Scene scene;
        entity::EntityRuntime rt;
        entity::ClassLibrary& lib = assets.classLibrary();
        ScriptDebugger& debug = scriptDebugger();
        const ScriptDebugger before = debug;
        debug = {};
        const auto value = [&](EntityId e, std::string_view name) { const Value* v = scriptVariable(rt, e, name); return v ? v->toString() : std::string("?"); };
        const auto run = [&](f32 seconds) { for (i32 i = 0; i < static_cast<i32>(std::lround(seconds * 60.0f)); ++i) rt.tick(1.0f / 60.0f, {}); };
        {
            const EntityId e = lib.spawn(scene, flow, {});
            rt.begin(scene, assets);
            rt.send(e, e, rt.declareMessage("go"), { 5 });  // 2 + 4 = 6, 12, 24, 48, 96, 192
            run(0.05f);
            const std::string now = value(e, "result");
            run(0.4f);
            const std::string then = value(e, "result");
            if (now != "[big, 192, first, last]" || !then.starts_with("[big, 192, first, last, tick, later, tick, tick") ) ACH_LOG_WARN("Script", "flow: {} | {}", now, then);
            check(now == "[big, 192, first, last]" && then.starts_with("[big, 192, first, last, tick, later, tick, tick"), "T21.4: branch, meeting, loops, sequence, after and every");
            rt.end();
        }

        // ---- results that are used behind the block they were made in ----
        g = {};
        {
            g.variables = { { "got", {} } };
            const u32 start = add("start"), way = add("branch", "", {}, { { "if", true } });
            const u32 make = add("call", "removeAt", {}, { { "list", JsonValue::Array{ 7, 8, 9, 10 } }, { "index", 1 } });
            const u32 keep = add("set", "got");
            link(start, "then", way); link(way, "true", make); link(make, "then", keep); link(way, "false", keep); link(make, "result", keep, "value");
            addScript("selftest://Behind.achgraph", writeGraph(g));
            const EntityId e = lib.spawn(scene, addClass("Behind", "selftest://Behind.achgraph"), {});
            rt.begin(scene, assets);
            run(0.05f);
            check(value(e, "got") == "8", "T21.4: a result is there behind the branch that made it");
            rt.end();

            // ---- mistakes ----
            const auto broken = [&](const std::function<void()>& change, std::string_view want) {
                const LogicGraph good = g;
                change();
                const std::string error = errorOf();
                g = good;
                if (!error.starts_with("Node ") || error.find(want) == std::string::npos) { ACH_LOG_WARN("Script", "graph error: {} (wanted: {})", error, want); return false; }
                return true; };
            bool ok = broken([&] { link(keep, "then", way); }, "circle");
            ok &= broken([&] { const u32 n = add("not"), m = add("not"); link(n, "value", m, "a"); link(m, "value", n, "a"); link(n, "value", keep, "value"); }, "circle");
            ok &= broken([&] { std::erase_if(g.links, [&](const GraphLink& l) { return l.to == keep && l.in == "value"; }); }, "'value' needs a value");
            ok &= broken([&] { const u32 u = add("update"); link(u, "dt", keep, "value"); }, "another event");
            ok &= broken([&] { const u32 f = add("foreach", "", {}, { { "in", 3 } }); link(f, "element", keep, "value"); }, "inside of the loop");
            ok &= broken([&] { const u32 x = add("expression", "1 + "); link(x, "value", keep, "value"); }, "");
            ok &= broken([&] { const u32 x = add("expression", "got = 1"); link(x, "value", keep, "value"); }, "Set node");
            ok &= broken([&] { add("start"); }, "exists already");
            ok &= broken([&] { add("nonsense"); }, "nonsense");
            ok &= broken([&] { g.links.push_back({ start, "then", 999, "do" }); }, "999");
            g.nodes.back().name = "nothing";
            addScript("selftest://Unknown.achgraph", writeGraph(g));
            std::string error;
            const auto cls = lib.find(addClass("Unknown", "selftest://Unknown.achgraph"));
            ok &= cls && !compileClass(assets, *cls, error) && error.find(std::format("Node {}:", keep)) != std::string::npos;
            check(ok, "T21.4: mistakes are reported with their node");
        }
        {
            // Every function of the engine can be a node; those that act are in the list by their right names.
            usize actions = 0;
            bool pins = true;
            for (const ScriptFunction& f : scriptFunctions())
            {
                std::vector<GraphPin> in, out;
                graphPins({ 1, "call", std::string(f.name), {}, {}, {}, false }, in, out);
                actions += f.action;
                pins &= !out.empty() && (out[0].type == PinType::Flow) == f.action;
            }
            check(pins && actions == 128, "T21.4: every script function is a node");
        }

        // ---- the door as a graph, next to the door as text ----
        const u64 asGraph = assets.resolve("Content/Classes/Examples/GraphDoor.achclass", reflect::AssetKind::Class);
        const u64 asText  = assets.resolve("Content/Classes/Library/Door.achclass", reflect::AssetKind::Class);
        if (asGraph && asText)
        {
            const auto play = [&](u64 cls, std::vector<f32>& angles, f64& instructions, f64& time) {
                world::Scene s;
                std::vector<EntityId> doors;
                for (u32 i = 0; i < 200; ++i) doors.push_back(lib.spawn(s, cls, { 2.0 * i, 0, 0 }));
                if (!s.isValid(doors[0])) return;
                for (const EntityId e : doors) if (f32* c = s.registry().get<entity::ClassInstanceComponent>(e).values.find<f32>("closeAfter")) *c = 0.5f;
                rt.begin(s, assets);
                for (const EntityId e : doors) rt.send(e, e, rt.declareMessage("interact"), { reflect::EntityRef{ s.uuid(e) } });
                const u64 ran = scriptStats().instructions;
                time = 0.0;
                for (u32 i = 0; i < 180; ++i)
                {
                    const auto t = std::chrono::steady_clock::now();
                    rt.tick(1.0f / 60.0f, {});
                    time += std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t).count();
                    angles.push_back(s.transform(s.childrenOf(doors[0])[0]).rotation.toEulerDegrees().y);
                }
                instructions = static_cast<f64>(scriptStats().instructions - ran);
                rt.end(); };
            std::vector<f32> a, b;
            f64 ia = 0.0, ib = 0.0, ta = 0.0, tb = 0.0;
            play(asText, a, ia, ta);
            play(asGraph, b, ib, tb);
            bool same = a.size() == b.size() && !a.empty();
            f32 most = 0.0f;
            for (usize i = 0; i < a.size() && same; ++i) { same = std::abs(a[i] - b[i]) < 1e-3f; most = (std::max)(most, a[i]); }
            ACH_LOG_INFO("Script", "200 doors, 3 s: text {:.0f} instructions, {:.2f} ms; graph {:.0f} instructions, {:.2f} ms", ia, ta, ib, tb);
            check(same && most > 89.9f && a.back() < 0.01f && ib < ia * 1.05, "T21.4: the door as a graph moves like the one as text and needs as many instructions");

            // ---- watching and stopping ----
            debug.graphs = true;
            lib.forgetLogic("Content/Classes/Examples/GraphDoor.achgraph");
            const std::string path = "Content/Classes/Examples/GraphDoor.achgraph";
            LogicGraph door;
            std::string error;
            (void)readGraph(assets.script(assets.resolve(path, reflect::AssetKind::Script))->source, door, error);
            const auto find = [&](const char* kind, const char* name) { for (const GraphNode& n : door.nodes) if (n.kind == kind && n.name == name) return n.id; return 0u; };
            const EntityId e = lib.spawn(scene, asGraph, {});
            rt.begin(scene, assets);
            debug.breakpoints.insert({ path, find("set", "open") });
            rt.send(e, e, rt.declareMessage("interact"), { reflect::EntityRef{ scene.uuid(e) } });
            run(0.02f);
            const bool stopped = debug.stops.size() == 1 && debug.stops[0].entity == e && debug.stops[0].suspended && debug.stops[0].node == find("set", "open") && value(e, "open") == "false";
            debug.stops.clear();
            debug.step = true;
            debug.stepIn = e;
            run(0.02f);
            const bool stepped = debug.stops.size() == 1 && debug.stops[0].node != find("set", "open") && value(e, "open") == "true";
            debug.stops.clear();
            debug.step = false;
            debug.breakpoints.clear();
            run(0.4f);
            GraphTrace trace;
            const bool traced = graphTrace(rt, e, path, trace);
            const auto angle = trace.values.find({ find("expression", "vec3(0, angle, 0)"), "value" });
            const auto ran = trace.nodes.find(find("while", ""));
            if (!stopped || !stepped || !traced) ACH_LOG_WARN("Script", "watching: stopped {}, stepped {}, traced {}", stopped, stepped, traced);
            check(stopped && stepped && traced && angle != trace.values.end() && angle->second.first.starts_with("(0") && ran != trace.nodes.end() && ran->second > 0.0, "T21.4: breakpoints, single steps and the values on the wires");
            rt.end();
            debug.graphs = false;
            lib.forgetLogic(path);
        }
        debug = before;
    }
}
