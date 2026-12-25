// T24.2: tasks, groups and the pack of Content/Classes/Library, played without a window.
#include <Acheron/Anim/AnimSystem.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Entity/EntityRuntime.h>
#include <Acheron/Mind/Mind.h>
#include <Acheron/Physics/SimPhysics.h>
#include <Acheron/Script/LogicGraph.h>
#include <Acheron/Script/ScriptLogic.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/Navigation.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <set>

namespace acheron::mind
{
    using namespace world;
    using Check = std::function<void(bool, const char*)>;

    namespace
    {
        // ---- tasks ----------------------------------------------------------------------------------------------------------
        void checkTasks(content::AssetDatabase& assets, const Check& check)
        {
            const auto addScript = [&](const std::string& path, const std::string& source) { content::ScriptAsset s{}; s.name = path; s.source = source; return assets.addScript(path, std::move(s)); };
            (void)addScript("selftest://Worker.achscript", R"(
property patience = 2
var log = ""
var busy = 0
var late = 0
var hungry = false
var tries = 0
on start() { know("free", true) }
fn endTask(task, how) { log = log + task + ":" + how + " " }
fn dig(seconds) { every 0.1 s { busy += 1 } after 0.5 s { late += 1 } wait seconds }
fn fail() { tries += 1; wait 0.05; return false }
fn eat() { hungry = false }
fn idle() { while (true) { wait 0.1 } }
fn whole() { wait 0.5 }
)");
            const u64 planId = addScript("selftest://Worker.achplan", "live:\n  when hungry -> eat\n  when free && patience > 1 -> dig, note, whole\n  when tries < 3 -> fail\n  else -> idle\n"
                                                                     "eat: eat()\ndig: dig(0.45)\nnote: wait(0.1) sets free = false\nwhole: whole() finishes\nfail: fail()\nidle: idle() while tries < 100\n");
            content::ClassAsset c{};
            c.name = "Worker";
            const std::string at = "selftest://Worker";
            c.json = R"({ "format": "AcheronClass", "version": 1, "name": "Worker", "components": { "Mind": { "plan": "selftest://Worker.achplan" } }, "settings": { "logic": "selftest://Worker.achscript" } })";
            const u64 cls = assets.addClass(at, std::move(c));
            Scene scene;
            MindSystem minds;
            entity::EntityRuntime rt;
            rt.minds = &minds;
            const EntityId e = assets.classLibrary().spawn(scene, cls, {});
            if (!scene.isValid(e)) { check(false, "T24.2: tasks"); return; }
            scene.updateTransforms();
            rt.begin(scene, assets);
            const auto value = [&](std::string_view name) { const script::Value* v = script::scriptVariable(rt, e, name); return v ? v->toString() : std::string("?"); };
            const auto run = [&](f32 seconds) { for (i32 i = 0; i < static_cast<i32>(std::lround(seconds * 60.0f)); ++i) rt.tick(1.0f / 60.0f, {}); };
            const auto set = [&](std::string_view name, const script::Value& v) { *const_cast<script::Value*>(script::scriptVariable(rt, e, name)) = v; };
            run(0.4f);
            const bool digs = minds.task(e) == "dig" && value("log").empty();
            run(0.3f);
            const std::string busy = value("busy");
            run(0.2f);
            const bool after = value("busy") == busy && value("log").starts_with("dig:done ") && value("late") == "1" && minds.task(e) == "whole";  // every ended with its task, after did not
            set("hungry", script::Value(true));
            run(0.1f);
            const bool finishes = minds.task(e) == "whole" && value("hungry") == "true";
            run(0.5f);
            const bool ate = value("hungry") == "false" && value("log").find("whole:done eat:done ") != std::string::npos;
            if (!digs || !after || !finishes || !ate) ACH_LOG_WARN("Mind", "tasks: {} {} {} {}: '{}' busy {} now {}", digs, after, finishes, ate, value("log"), value("busy"), minds.task(e));
            check(digs && after && finishes && ate, "T24.2: tasks wait, end with what they started, hand on, finish before something better begins");

            minds.know(e, "free", {});
            set("log", script::Value(""));
            run(1.0f);
            const f64 early = std::stod(value("tries"));
            run(2.0f);
            const bool failed = early >= 1.0 && early <= 2.0 && value("tries") == "3" && minds.task(e) == "idle" && value("log").find("fail:failed") != std::string::npos;
            set("hungry", script::Value(true));
            run(0.3f);
            const bool stopped = value("log").find("idle:stopped eat:done") != std::string::npos && minds.task(e) == "idle";
            if (!failed || !stopped) ACH_LOG_WARN("Mind", "failing: {} ({} early) {}: '{}' tries {}", failed, early, stopped, value("log"), value("tries"));
            check(failed && stopped, "T24.2: a task that fails rests a little; a better one stops the one that runs");

            // Saved in the middle of a task: afterwards it runs once, not twice.
            const JsonValue saved = rt.saveState();
            rt.end();
            rt.begin(scene, assets, &saved);
            rt.tick(1.0f / 60.0f, {});
            const bool resumed = value("tries") == "3";
            set("log", script::Value(""));
            minds.know(e, "free", script::Value(true));
            set("busy", script::Value(0));
            run(0.42f);
            const bool once = resumed && minds.task(e) == "dig" && std::stod(value("busy")) <= 5.0 && std::stod(value("busy")) >= 3.0;
            if (!once) ACH_LOG_WARN("Mind", "saved: '{}' busy {} log '{}'", minds.task(e), value("busy"), value("log"));

            // Another plan while it runs; then one with a mistake, which is not taken.
            content::ScriptAsset* s = assets.script(planId);
            s->source = "live: idle()\n";
            run(1.0f);
            const bool fresh = minds.task(e) == "live";
            s->source = "live: idle(\n";
            run(1.0f);
            MindSystem::Why w;
            const bool kept = minds.task(e) == "live" && minds.why(e, w) && w.error.starts_with("Line 1");
            s->source = "live: nothingLikeThis()\n";
            run(1.0f);
            const bool says = minds.why(e, w) && w.error.find("nothingLikeThis") != std::string::npos;
            if (!once || !fresh || !kept || !says) ACH_LOG_WARN("Mind", "plans: once {} fresh {} kept {} says {}: '{}' ({}), now {}", once, fresh, kept, says, w.error, w.plan, minds.task(e));
            check(once && fresh && kept && says, "T24.2: tasks after loading, a plan changed while it runs, a plan with mistakes");
            rt.end();
        }

        // A task made in a graph.
        void checkGraphTask(content::AssetDatabase& assets, const Check& check)
        {
            const auto addScript = [&](const std::string& path, const std::string& source) { content::ScriptAsset s{}; s.name = path; s.source = source; return assets.addScript(path, std::move(s)); };
            // fn walk(n) { steps += n; wait 0.2; steps += n }
            script::LogicGraph g;
            std::string error;
            g.variables = { { "steps", 0 } };
            const auto add = [&](const char* kind, const char* name, std::vector<std::string> params, std::map<std::string, JsonValue> values = {}) {
                g.nodes.push_back({ g.nextId, kind, name, {}, std::move(params), std::move(values), false });
                return g.nextId++; };
            const u32 walk = add("function", "walk", { "n" }), one = add("set", "steps", { "+=" }), wait = add("wait", "", {}, { { "seconds", 0.2 } }), two = add("set", "steps", { "+=" });
            const bool made = g.connect(walk, "then", one, "do") && g.connect(walk, "n", one, "value") && g.connect(one, "then", wait, "do") && g.connect(wait, "then", two, "do") && g.connect(walk, "n", two, "value");
            (void)addScript("selftest://Graph.achgraph", script::writeGraph(g));
            (void)addScript("selftest://Graph.achplan", "live:\n  when steps < 6 -> go\n  else -> rest\ngo: walk(3)\nrest: nothing()\n");
            content::ClassAsset c{};
            c.name = "Graph";
            const std::string at = "selftest://GraphMind";
            c.json = R"({ "format": "AcheronClass", "version": 1, "name": "GraphMind", "components": { "Mind": { "plan": "selftest://Graph.achplan" } }, "settings": { "logic": "selftest://Graph.achgraph" } })";
            const u64 cls = assets.addClass(at, std::move(c));
            Scene scene;
            MindSystem minds;
            entity::EntityRuntime rt;
            rt.minds = &minds;
            const EntityId e = assets.classLibrary().spawn(scene, cls, {});
            rt.begin(scene, assets);
            for (u32 i = 0; i < 60; ++i) rt.tick(1.0f / 60.0f, {});
            const script::Value* v = script::scriptVariable(rt, e, "steps");
            const bool fine = made && v && v->toNumber() == 6.0 && minds.task(e) == "rest";
            if (!fine) ACH_LOG_WARN("Mind", "graph: {} '{}', steps {}, task '{}'", made, error, v ? v->toString() : "?", minds.task(e));
            check(fine, "T24.2: a function of a graph is a task");
            rt.end();
        }
    }

    void checkPack(content::AssetDatabase& assets, const Check& check)
    {
        checkTasks(assets, check);
        checkGraphTask(assets, check);
        const std::string folder = "Content/Classes/Library/";
        std::error_code ec;
        if (!std::filesystem::exists(assets.contentRoot() + folder + "Hunter.achclass", ec)) { ACH_LOG_WARN("Mind", "No class library: the pack is left out."); return; }
        const auto classOf = [&](const std::string& name) { return assets.resolve(folder + name + ".achclass", reflect::AssetKind::Class); };
        Scene scene;
        MindSystem minds;
        entity::EntityRuntime rt;
        rt.minds = &minds;
        physics::SimPhysics physics;
        Navigation nav;
        const auto box = [&](const DVec3& at, const Vec3& half) {
            const EntityId e = scene.createEntity("Box");
            scene.transform(e).position = at;
            scene.registry().emplace<ColliderComponent>(e).halfExtents = half;
        };
        box({ 0, -0.5, 0 }, { 60, 0.5f, 60 });
        box({ -3, 1.5, -13 }, { 9, 1.5f, 0.4f });
        box({ 4, 1.3, -5 }, { 1.1f, 1.3f, 1.1f });
        box({ -20, 1.5, -25 }, { 0.4f, 1.5f, 12 });
        auto& lib = assets.classLibrary();
        const EntityId player = lib.spawn(scene, classOf("PlayerFighter"), { 0, 0, -20 });
        std::vector<EntityId> pack;
        const DVec3 homes[4]{ { -3, 0, 8 }, { 2, 0, 10 }, { 6, 0, 5 }, { -2, 0, 16 } };
        for (const DVec3& at : homes)
        {
            pack.push_back(lib.spawn(scene, classOf("Hunter"), at));
            scene.name(pack.back()) = std::format("Hunter {}", pack.size());
            scene.transform(pack.back()).rotation = Quat::fromEulerDegrees({ 0, 180, 0 });
        }
        scene.updateTransforms();
        rt.begin(scene, assets);
        std::vector<std::string> told, last(pack.size());
        std::vector<u32> strikes(pack.size(), 0), known(pack.size(), 0), forgot(pack.size(), 0);
        for (const char* n : { "noticed", "lostSight", "forgot", "died" })
            rt.listen(rt.declareMessage(n), 0, [&, n](const entity::Message& m) {
                told.push_back(std::format("{:6.2f} {} {}", rt.time(), n, scene.isValid(m.to) ? scene.name(m.to) : "?"));
                for (usize h = 0; h < pack.size(); ++h) if (m.to == pack[h]) { known[h] += n[0] == 'n'; forgot[h] += n[0] == 'f'; }
            });
        // The player goes from place to place.
        std::vector<DVec3> route;
        f64 pace = 0.0, spread = 0.0, ms = 0.0;
        u32 most = 0, spreads = 0, frames = 0;
        const auto run = [&](f32 seconds) {
            for (i32 i = 0; i < static_cast<i32>(std::lround(seconds * 60.0f)); ++i)
            {
                if (!route.empty())
                {
                    DVec3& at = scene.transform(player).position;
                    const DVec3 to{ route.front().x - at.x, 0.0, route.front().z - at.z };
                    const f64 left = std::sqrt(to.lengthSq()), step = pace / 60.0;
                    if (left <= step) route.erase(route.begin());
                    else at = at + to * (step / left);
                }
                (void)changeAttribute(scene.registry().get<AttributesComponent>(player), "health", 100.0f);
                physics.step(scene, 1.0f / 60.0f);
                rt.tick(1.0f / 60.0f, {});
                ms += minds.stats().milliseconds;
                ++frames;
                anim::updateSceneAnimations(scene, assets, 1.0f / 60.0f, true, nullptr, true, nullptr, &rt.facts);
                scene.updateTransforms();
                nav.update(scene, 1.0f / 60.0f);
                nav.clearEvents();
                rt.afterAnimation();
                u32 striking = 0, circling = 0, attacking = 0;
                std::vector<f64> angles;
                for (usize h = 0; h < pack.size(); ++h)
                {
                    const std::string t = minds.task(pack[h]);
                    striking += t == "strike";
                    attacking += t == "strike" || t == "approach";
                    circling += t == "circle";
                    const DVec3 d = scene.transform(pack[h]).position - scene.transform(player).position;
                    angles.push_back(std::atan2(d.x, d.z));
                    if (t == last[h]) continue;
                    strikes[h] += t == "strike";
                    told.push_back(std::format("{:6.2f} Hunter {}: {}", rt.time(), h + 1, t));
                    last[h] = t;
                }
                most = (std::max)(most, attacking);
                if (circling + striking < pack.size() - 1) continue;
                std::sort(angles.begin(), angles.end());
                f64 widest = angles.front() + 6.283185307 - angles.back();
                for (usize a = 1; a < angles.size(); ++a) widest = (std::max)(widest, angles[a] - angles[a - 1]);
                spread += widest * 57.29578;
                ++spreads;
            }
        };
        const auto all = [&](std::string_view task) { return std::all_of(last.begin(), last.end(), [&](const std::string& t) { return t == task; }); };
        run(6.0f);
        const bool calm = all("patrol") && known == std::vector<u32>(4, 0);
        pace  = 5.0;
        route = { { 9, 0, -14 }, { 6, 0, -9 }, { 0, 0, -4 } };
        const auto everyone = [&] { return std::all_of(known.begin(), known.end(), [](u32 n) { return n == 1; }); };
        run(3.0f);
        for (u32 s = 0; s < 60 && !everyone(); ++s) run(1.0f);  // whenever one of them looks that way
        const bool noticed = everyone();
        run(16.0f);
        const u32 one = most;
        const bool turns = std::all_of(strikes.begin(), strikes.end(), [](u32 n) { return n >= 1; }) && one == 1;
        const f64 widest = spread / (std::max)(spreads, 1u);
        for (const EntityId e : pack) { scene.registry().get<MindComponent>(e).attackers = 2; scene.registry().get<MindComponent>(e).attackPause = 0.1f; }
        run(10.0f);
        const bool two = most == 2;
        pace  = 12.0;
        route = { { 9, 0, -9 }, { 9, 0, -16 }, { -26, 0, -38 }, { -52, 0, -50 } };
        run(9.0f);
        const bool searches = std::any_of(told.begin(), told.end(), [](const std::string& s) { return s.find(": search") != std::string::npos; });
        // Who searches may find: only one that has left the place is lost for good.
        route.clear();
        scene.transform(player).position = { 400, 0, 400 };
        f64 off = 1e9;
        for (u32 s = 0; s < 80 && (off > 9.0 || !all("patrol")); ++s)  // they walk home, some a long way
        {
            run(1.0f);
            off = 0.0;
            for (usize h = 0; h < pack.size(); ++h) off = (std::max)(off, std::sqrt((scene.transform(pack[h]).position - homes[h]).lengthSq()));
        }
        const bool gone = std::all_of(forgot.begin(), forgot.end(), [](u32 n) { return n == 1; }) && everyone() && all("patrol") && off < 9.0;
        const bool fine = calm && noticed && turns && widest < 190.0 && two && searches && gone;
        if (!fine)
        {
            ACH_LOG_WARN("Mind", "pack: calm {}, noticed {}, turns {} (most {}), widest gap {:.0f} degrees, two {}, searches {}, gone {} ({:.1f} m from home)", calm, noticed, turns, one, widest, two, searches, gone, off);
            for (const std::string& s : told) ACH_LOG_WARN("Mind", "{}", s);
        }
        ACH_LOG_INFO("Mind", "a pack of 4 for {:.0f} s: strikes {} {} {} {}, widest gap around the player {:.0f} degrees on average, {:.4f} ms a frame", rt.time(), strikes[0], strikes[1], strikes[2], strikes[3], widest, ms / frames);
        check(calm && noticed, "T24.2: a pack that saw nothing patrols; one sees the player and the others know");
        check(turns && two && widest < 190.0, "T24.2: they surround the player and take turns: one, then two at once, everybody gets one");
        check(searches && gone, "T24.2: out of sight they search, give up and go home");
        rt.end();
    }

    // What it costs: 100 with eyes, ears and the plan of the Hunter, in groups of five, all of them in a fight.
    void checkMindCost(content::AssetDatabase& assets, const Check& check)
    {
        const u64 cls = assets.resolve("Content/Classes/Library/Hunter.achclass", reflect::AssetKind::Class), other = assets.resolve("Content/Classes/Library/PlayerFighter.achclass", reflect::AssetKind::Class);
        if (!cls || !other) return;
        Scene scene;
        MindSystem minds;
        entity::EntityRuntime rt;
        rt.minds = &minds;
        for (u32 i = 0; i < 300; ++i)
        {
            const EntityId e = scene.createEntity("Pillar");
            scene.transform(e).position = { 4.0 * (i % 20) - 38.0, 1.0, 5.0 * (i / 20) - 35.0 };
            scene.registry().emplace<ColliderComponent>(e).halfExtents = { 0.3f, 1.0f, 0.3f };
        }
        (void)assets.classLibrary().spawn(scene, other, {});
        for (u32 i = 0; i < 100; ++i)
        {
            const f64 a = 0.0628318 * i, r = 5.0 + 1.2 * (i % 9);
            const EntityId e = assets.classLibrary().spawn(scene, cls, { std::sin(a) * r, 0.0, std::cos(a) * r });
            scene.registry().get<MindComponent>(e).group = std::format("pack {}", i / 5);
            scene.registry().get<SensesComponent>(e).sightAngle = 360.0f;
        }
        scene.updateTransforms();
        rt.begin(scene, assets);
        f64 sum = 0.0, most = 0.0;
        u32 rays = 0, thoughts = 0, late = 0, knowing = 0;
        for (u32 i = 0; i < 420; ++i)
        {
            rt.tick(1.0f / 60.0f, {});
            if (i < 120) continue;
            const MindStats& s = minds.stats();
            sum += s.milliseconds;
            most = (std::max)(most, s.milliseconds);
            rays += s.rays;
            thoughts += s.thoughts;
            late += s.late;
        }
        scene.registry().each<SensesComponent>([&](EntityId, const SensesComponent& s) { knowing += scene.isValid(s.enemy); });
        ACH_LOG_INFO("Mind", "100 hunters among 300 colliders: {:.3f} ms a frame ({:.3f} at most), {:.1f} rays and {:.1f} thoughts a frame, {} put off, {} of them know the player", sum / 300.0, most, rays / 300.0, thoughts / 300.0, late, knowing);
        check(knowing > 90 && sum / 300.0 < 2.0, "T24.2: 100 minds");
        rt.end();
    }
}
