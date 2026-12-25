// T24.2: tests of senses, plans and groups.
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Entity/EntityRuntime.h>
#include <Acheron/Mind/Mind.h>
#include <Acheron/Physics/SimPhysics.h>
#include <Acheron/Script/Expression.h>
#include <Acheron/Script/ScriptLogic.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/Navigation.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <map>
#include <random>
#include <set>

namespace acheron::mind
{
    using namespace world;
    using script::Value;
    using Check = std::function<void(bool, const char*)>;

    namespace
    {
        constexpr f32 kStep = 1.0f / 60.0f;

        // ---- reading ------------------------------------------------------------------------------------------------------
        void checkReading(const Check& check)
        {
            const char* const good = "// a hunter\nlive:\n    when enemy && sees -> go near, hit it // both\n    else -> sleep\n\n"
                                     "go near: goTo(place, max(1, 2), \"a, b // c\") while enemy sets distance = 2, tired = tired + 1\n"
                                     "hit it:\n  hit()\n  needs distance < 3  uses turn\n  finishes rests 1 + 1\nsleep: nothing()\n";
            std::string error;
            const auto p = readPlan(good, error);
            const bool fine = p && p->tasks.size() == 4 && p->tasks[0].methods.size() == 2 && p->tasks[0].methods[0].steps == std::vector<u32>{ 1, 2 } && p->tasks[1].args.size() == 3 &&
                              p->tasks[1].sets.size() == 2 && p->tasks[1].holds.code && p->tasks[2].usesTurn && p->tasks[2].finishes && p->tasks[2].needs.code && p->tasks[2].rests.text == "1 + 1" && p->usesTurns;
            if (!fine) ACH_LOG_WARN("Mind", "plan: {}", error);
            struct Bad { const char* text; const char* line; };
            const Bad bad[] = {
                { "", "Line 1" }, { "    when a -> b", "Line 1" }, { "live\n", "Line 1" }, { "live:\n  when a -> b\n", "Line 2" }, { "live:\n  when a\nb: x()\n", "Line 2" },
                { "live:\n  else -> b\n  when c -> b\nb: x()\n", "Line 3" }, { "b: x()\nb: y()\n", "Line 2" }, { "live:\n  when (a -> b\nb: x()\n", "Line 2" }, { "live: x() needs\n", "Line 1" },
                { "live: x() soon\n", "Line 1" }, { "live: x(\n", "Line 1" }, { "live: x() uses magic\n", "Line 1" }, { "live: x() sets 3\n", "Line 1" }, { "live: x()\n  when a -> live\n", "Line 2" },
                { "live: x(1, 2, 3, 4, 5)\n", "Line 1" }, { "live: x() while a while b\n", "Line 1" }, { "live:\n\n", "Line 1" }, { "live: x() needs a + \n", "Line 1" }, { "live:\n  when a -> \n", "Line 2" } };
            u32 wrong = readPlan(planTemplate("Test"), error) ? 0 : 1;
            for (const Bad& b : bad)
                if (error.clear(); readPlan(b.text, error) || !error.starts_with(b.line)) { ++wrong; ACH_LOG_WARN("Mind", "'{}' gives '{}' instead of {}", b.text, error, b.line); }
            // Damaged files: a message or a plan, never a crash.
            std::mt19937 rng(7);
            const std::string whole = good;
            u32 usable = 0;
            for (u32 i = 0; i < 1500; ++i)
            {
                std::string t = whole;
                for (u32 n = 0; n <= rng() % 4; ++n)
                {
                    const usize at = rng() % t.size();
                    if (rng() % 3 == 0) t.erase(at, 1 + rng() % 12);
                    else if (rng() % 2) t[at] = static_cast<char>(rng() % 256);
                    else t.insert(at, std::string(1, "()\",:->=\n \t"[rng() % 11]));
                    if (t.empty()) t = "x";
                }
                error.clear();
                const auto q = readPlan(t, error);
                usable += q != nullptr;
                if (!q && error.empty()) ++wrong;
            }
            check(fine && wrong == 0 && usable > 50 && usable < 1450, "T24.2: plans are read; what is wrong with a file is said with its line; 1,500 damaged ones");
        }

        // ---- thinking -----------------------------------------------------------------------------------------------------
        // The slow way: every order of tasks the methods allow, the most important first; the first one that works.
        struct Slow
        {
            const Plan& plan;
            const std::set<u32>& resting;
            const std::function<bool(const PlanExpr&, std::span<const Value>, Value&)>& ask;
            std::vector<Value> start;
            u32 tried{ 0 };

            bool yes(const PlanExpr& e, const std::vector<Value>& s) { Value v; return !e.code || (ask(e, s, v) && v.truthy()); }
            // Replays from the beginning: `choice` says which method the n-th compound task takes.
            enum class End { Works, Fails };
            End replay(const std::vector<u32>& choice, std::vector<u32>& steps, usize& used, bool& more)
            {
                std::vector<Value> state = start;
                std::vector<u32> open{ 0 };
                steps.clear();
                used = 0;
                more = false;
                while (!open.empty())
                {
                    const PlanTask& t = plan.tasks[open.back()];
                    const u32 at = open.back();
                    open.pop_back();
                    if (!t.methods.empty())
                    {
                        if (used == choice.size()) { more = true; return End::Fails; }
                        const PlanTask::Method& m = t.methods[choice[used++]];
                        if (!m.always && !yes(m.when, state)) return End::Fails;
                        for (usize i = m.steps.size(); i-- > 0;) open.push_back(m.steps[i]);
                        continue;
                    }
                    if (resting.contains(at) || (t.usesTurn && !state[5].truthy()) || !yes(t.needs, state)) return End::Fails;
                    for (const PlanTask::Effect& e : t.sets) if (Value v; ask(e.value, state, v)) state[e.name] = v;
                    steps.push_back(at);
                }
                return End::Works;
            }
            [[nodiscard]] usize methodsOf(const std::vector<u32>& choice)  // of the compound task that comes after these choices
            {
                std::vector<u32> open{ 0 };
                usize used = 0;
                while (!open.empty())
                {
                    const PlanTask& t = plan.tasks[open.back()];
                    open.pop_back();
                    if (t.methods.empty()) continue;
                    if (used == choice.size()) return t.methods.size();
                    const auto& m = t.methods[choice[used++]];
                    for (usize i = m.steps.size(); i-- > 0;) open.push_back(m.steps[i]);
                }
                return 0;
            }
            bool solve(std::vector<u32>& choice, std::vector<u32>& steps)
            {
                ++tried;
                usize used = 0;
                bool more = false;
                if (replay(choice, steps, used, more) == End::Works) return true;
                if (!more) return false;
                const usize n = methodsOf(choice);
                for (u32 i = 0; i < n; ++i)
                {
                    choice.push_back(i);
                    if (solve(choice, steps)) return true;
                    choice.pop_back();
                }
                return false;
            }
        };

        void checkThinking(const Check& check)
        {
            std::mt19937 rng(42);
            u32 differ = 0, solved = 0, back = 0;
            f64 us = 0.0;
            u32 thoughts = 0;
            for (u32 n = 0; n < 400; ++n)
            {
                // Tasks only use later ones, so every plan ends.
                const u32 compounds = 1 + rng() % 5, simple = 3 + rng() % 5;
                const auto cond = [&] { return std::format("{} {} {}", static_cast<char>('a' + rng() % 4), rng() % 2 ? "<" : ">=", rng() % 4); };
                std::string text;
                for (u32 c = 0; c < compounds; ++c)
                {
                    text += std::format("c{}:\n", c);
                    const u32 methods = 1 + rng() % 3;
                    for (u32 k = 0; k < methods; ++k)
                    {
                        text += k + 1 == methods && rng() % 2 ? "  else -> " : std::format("  when {} -> ", cond());
                        const u32 steps = 1 + rng() % 3;
                        for (u32 s = 0; s < steps; ++s)
                        {
                            const u32 later = compounds - c - 1, pick = rng() % (later + simple);
                            text += (s ? ", " : "") + (pick < later ? std::format("c{}", c + 1 + pick) : std::format("p{}", pick - later));
                        }
                        text += "\n";
                    }
                }
                for (u32 p = 0; p < simple; ++p)
                {
                    text += std::format("p{}: f()", p);
                    if (rng() % 2) text += " needs " + cond();
                    if (rng() % 2) { const char v = static_cast<char>('a' + rng() % 4); text += std::format(" sets {} = {} + {}", v, v, static_cast<i32>(rng() % 5) - 2 < 0 ? "0" : "1"); }
                    if (rng() % 6 == 0) text += " uses turn";
                    text += "\n";
                }
                std::string error;
                const auto plan = readPlan(text, error);
                if (!plan) { ++differ; ACH_LOG_WARN("Mind", "{} in\n{}", error, text); break; }
                const std::function<bool(const PlanExpr&, std::span<const Value>, Value&)> ask = [](const PlanExpr& e, std::span<const Value> s, Value& out) {
                    for (usize i = 0; i < e.inputs.size(); ++i) e.code->set(static_cast<u32>(i), s[e.inputs[i]]);
                    return e.code->evaluate({}, out);
                };
                for (u32 k = 0; k < 5; ++k)
                {
                    std::vector<Value> state(plan->names.size());
                    for (Value& v : state) v = Value(static_cast<i32>(rng() % 4));
                    std::set<u32> resting;
                    if (rng() % 3 == 0) resting.insert(rng() % static_cast<u32>(plan->tasks.size()));
                    Thought t;
                    const auto t0 = std::chrono::steady_clock::now();
                    think(*plan, state, [&](u32 i) { return !resting.contains(i); }, ask, t, false);
                    us += std::chrono::duration<f64, std::micro>(std::chrono::steady_clock::now() - t0).count();
                    ++thoughts;
                    if (t.tooLong) continue;
                    Slow slow{ *plan, resting, ask, state };
                    std::vector<u32> choice, steps;
                    const bool found = slow.solve(choice, steps);
                    solved += found;
                    back += found && slow.tried > choice.size() + 1;
                    if (found ? (t.steps != steps || t.way != choice) : !t.steps.empty()) ++differ;
                }
            }
            // One that never comes to an end.
            std::string error;
            const auto loop = readPlan("live:\n  when a -> live, x\n  else -> x\nx: f()\n", error);
            Thought t;
            std::vector<Value> state(loop ? loop->names.size() : 0, Value(1));
            if (loop) think(*loop, state, [](u32) { return true; }, [](const PlanExpr&, std::span<const Value>, Value& out) { out = Value(true); return true; }, t, false);
            if (differ) ACH_LOG_WARN("Mind", "{} of {} plans differ from the slow planner", differ, thoughts);
            ACH_LOG_INFO("Mind", "{} random plans, {} with a solution, {} of them not at the first try: {:.2f} us on average", thoughts, solved, back, us / (std::max)(thoughts, 1u));
            check(differ == 0 && solved > 400 && back > 100 && loop && t.tooLong && t.steps.empty(), "T24.2: 2,000 random plans as a slow planner finds them; an endless one is given up");
        }

        // ---- a little world -------------------------------------------------------------------------------------------------
        struct World
        {
            content::AssetDatabase& assets;
            Scene scene;
            MindSystem minds;
            entity::EntityRuntime rt;
            std::vector<std::string> told;  // "noticed 3": message and entity index

            explicit World(content::AssetDatabase& a) : assets(a) { rt.minds = &minds; }
            void begin()
            {
                scene.updateTransforms();
                rt.begin(scene, assets);
                for (const char* n : { "noticed", "lostSight", "forgot", "heardNoise" })
                    rt.listen(rt.declareMessage(n), 0, [this, n](const entity::Message& m) { told.push_back(std::format("{} {}", n, scene.name(m.to))); });
            }
            void run(f32 seconds)
            {
                for (i32 i = 0; i < static_cast<i32>(std::lround(seconds / kStep)); ++i) { scene.updateTransforms(); rt.tick(kStep, {}); }
            }
            EntityId box(const DVec3& at, const Vec3& half)
            {
                const EntityId e = scene.createEntity("Box");
                scene.transform(e).position = at;
                scene.registry().emplace<ColliderComponent>(e).halfExtents = half;
                return e;
            }
            EntityId someone(const char* name, const DVec3& at, const char* team)
            {
                const EntityId e = scene.createEntity(name);
                scene.transform(e).position = at;
                scene.registry().emplace<NoticeableComponent>(e).team = team;
                return e;
            }
            SensesComponent& watcher(const char* name, const DVec3& at, EntityId* out = nullptr)
            {
                const EntityId e = scene.createEntity(name);
                scene.transform(e).position = at;
                if (out) *out = e;
                return scene.registry().emplace<SensesComponent>(e);
            }
            u32 count(std::string_view what) const { return static_cast<u32>(std::count(told.begin(), told.end(), what)); }
        };

        void checkSenses(content::AssetDatabase& assets, const Check& check)
        {
            {
                World w(assets);
                w.watcher("front", { 0, 0, 0 });
                w.watcher("behind", { 0, 0, 14 });               // looks away from it
                w.watcher("walled", { 30, 0, 0 });
                w.watcher("low wall", { 60, 0, 0 });
                w.watcher("too far", { 90, 0, 0 });
                w.watcher("near behind", { 120, 0, 11.2 });
                w.watcher("other team", { 150, 0, 0 }).enemies = "wolves; bears";
                w.watcher("bear hunter", { 180, 0, 0 }).enemies = "wolves; bears";
                w.box({ 30, 1.5, 5 }, { 3, 1.5f, 0.2f });
                w.box({ 60, 0.5, 5 }, { 3, 0.5f, 0.2f });          // the head is above it
                for (const f64 x : { 0.0, 30.0, 60.0, 120.0, 150.0 }) (void)w.someone("prey", { x, 0, 10 }, "player");
                (void)w.someone("prey", { 90, 0, 18.5 }, "player");
                (void)w.someone("bear", { 180, 0, 10 }, "bears");
                w.begin();
                w.run(0.3f);
                const bool early = w.count("noticed front") == 0 && w.count("noticed near behind") == 1;
                w.run(2.5f);
                const bool seen = w.count("noticed front") == 1 && w.count("noticed low wall") == 1 && w.count("noticed bear hunter") == 1;
                const bool unseen = !w.count("noticed behind") && !w.count("noticed walled") && !w.count("noticed too far") && !w.count("noticed other team");
                if (!early || !seen || !unseen) for (const std::string& s : w.told) ACH_LOG_WARN("Mind", "senses: {}", s);
                check(early && seen && unseen, "T24.2: sight: in front, not behind, not through a wall but over a low one, not too far, only enemies, after a moment");
                w.rt.end();
            }
            {
                // Lost behind a wall: follows it for a moment, then keeps the last place, then forgets.
                World w(assets);
                EntityId e{};
                auto& s = w.watcher("guard", {}, &e);
                s.memory = 3.0f;
                (void)w.box({ 0, 1.5, 6 }, { 2, 1.5f, 0.2f });
                const EntityId prey = w.someone("prey", { 4, 0, 10 }, "player");
                w.begin();
                w.run(2.0f);
                const bool first = w.count("noticed guard") == 1;
                w.scene.transform(prey).position = { 0, 0, 10 };  // behind the wall
                w.run(1.2f);
                auto& known = w.scene.registry().get<SensesComponent>(e);
                const bool lost = w.count("lostSight guard") == 1 && known.known.size() == 1 && !known.known[0].visible && known.enemy == prey;
                w.scene.transform(prey).position = { 1, 0, 14 };
                w.run(1.0f);
                const bool believes = lost && known.known.size() == 1 && std::abs(known.known[0].place.x) < 0.01 && std::abs(known.known[0].place.z - 10.0) < 0.01;
                w.run(1.5f);
                const bool gone = w.count("forgot guard") == 1 && known.known.empty() && !known.enemy;
                // Alerted (it was hit) and made to forget.
                w.minds.alert(w.scene, e, prey, w.rt.time());
                const bool told = known.enemy == prey;
                w.minds.forget(w.scene, e, prey);
                // Nobody of its own team, whatever it did.
                EntityId mate{};
                known.team = "guards";
                w.watcher("mate", { 0, 0, -30 }, &mate).team = "guards";
                w.scene.updateTransforms();
                w.minds.alert(w.scene, e, mate, w.rt.time());
                const bool friends = !w.scene.registry().get<SensesComponent>(e).enemy && MindSystem::sameTeam(w.scene, e, mate) && !MindSystem::sameTeam(w.scene, e, prey);
                // The dead do not count.
                w.scene.transform(prey).position = { 4, 0, 6 };
                auto& a = w.scene.registry().emplace<AttributesComponent>(prey);
                a.list = "health 10";
                (void)readAttributes(a);
                (void)changeAttribute(a, "health", -10.0f);
                w.run(2.0f);
                const bool deadOnes = w.scene.registry().get<SensesComponent>(e).known.empty() && w.count("noticed guard") == 1;
                if (!first || !lost || !believes || !gone || !told || !friends || !deadOnes) ACH_LOG_WARN("Mind", "memory: {} {} {} {} {} {} {}", first, lost, believes, gone, told, friends, deadOnes);
                check(first && lost && believes && gone && told && friends && deadOnes, "T24.2: memory: lost from sight, the last place, forgotten; alert, forget, teammates, the dead");
                w.rt.end();
            }
            {
                World w(assets);
                for (const auto& [name, x] : std::initializer_list<std::pair<const char*, f64>>{ { "open", 0.0 }, { "wall", 40.0 }, { "wall near", 80.0 }, { "deaf", 120.0 }, { "steps", 160.0 }, { "creeps", 200.0 } })
                    w.watcher(name, { x, 0, 0 }).hearing = std::string_view(name) == "deaf" ? 0.0f : 1.0f;
                w.box({ 40, 2, -5 }, { 6, 2, 0.2f });
                w.box({ 80, 2, -2 }, { 6, 2, 0.2f });
                // Both walk behind the watcher; only one of them fast.
                EntityId walkers[2];
                for (u32 i = 0; i < 2; ++i)
                {
                    walkers[i] = w.someone("walker", { 160.0 + 40.0 * i, 0, -5 }, "player");
                    w.scene.registry().emplace<CharacterControllerComponent>(walkers[i]).velocity = { i ? 0.8f : 5.0f, 0, 0 };
                }
                w.begin();
                w.run(0.2f);
                w.minds.noise({ 0, 0, -9 }, 10.0f, {});
                w.minds.noise({ 40, 0, -9 }, 10.0f, {});
                w.minds.noise({ 80, 0, -4 }, 10.0f, {});
                w.minds.noise({ 120, 0, -2 }, 10.0f, {});
                w.run(0.3f);
                const bool heard = w.count("heardNoise open") == 1 && w.count("heardNoise wall near") == 1 && w.count("heardNoise steps") >= 1;
                const bool quiet = !w.count("heardNoise wall") && !w.count("heardNoise deaf") && !w.count("heardNoise creeps");
                if (!heard || !quiet) for (const std::string& s : w.told) ACH_LOG_WARN("Mind", "hearing: {}", s);
                check(heard && quiet, "T24.2: hearing: noises and steps, half as far through walls");
                w.rt.end();
            }
            {
                // T24.2: raycasts leave out colliders whose ball the ray does not touch. A child of an entity at 0 takes the long way.
                Scene plain, parts;
                const EntityId root = parts.createEntity("Root");
                std::mt19937 rng(5);
                std::uniform_real_distribution<f32> r(-1.0f, 1.0f);
                for (u32 i = 0; i < 300; ++i)
                {
                    const DVec3 at{ 20.0 * r(rng), 20.0 * r(rng), 20.0 * r(rng) };
                    const Quat q = Quat{ r(rng), r(rng), r(rng), r(rng) }.normalized();
                    const Vec3 scale{ 1.2f + r(rng), 1.2f + r(rng), 1.2f + r(rng) }, half{ 1.1f + r(rng), 1.1f + r(rng), 1.1f + r(rng) }, off{ r(rng), r(rng), r(rng) };
                    const f32 radius = 0.6f + 0.5f * r(rng), height = 1.5f + r(rng);
                    for (Scene* s : { &plain, &parts })
                    {
                        const EntityId e = s->createEntity(std::to_string(i));
                        if (s == &parts) s->setParent(e, root);
                        s->transform(e).position = at;
                        s->transform(e).rotation = q;
                        s->transform(e).scale    = scale;
                        auto& c = s->registry().emplace<ColliderComponent>(e);
                        c.shape = static_cast<ColliderShape>(i % 3);
                        c.halfExtents = half;
                        c.radius = radius;
                        c.height = height;
                        c.offset = off;
                    }
                }
                plain.updateTransforms();
                parts.updateTransforms();
                u32 differ = 0, hits = 0;
                for (u32 i = 0; i < 4000; ++i)
                {
                    const Vec3 from{ 25.0f * r(rng), 25.0f * r(rng), 25.0f * r(rng) }, way{ r(rng), r(rng), r(rng) };
                    if (way.lengthSq() < 0.01f) continue;
                    physics::RayHit a{}, b{};
                    const bool x = physics::SimPhysics::raycast(plain, from, way, 15.0f, a), y = physics::SimPhysics::raycast(parts, from, way, 15.0f, b);
                    hits += y;
                    differ += x != y || (x && std::abs(a.distance - b.distance) > 1e-3f);
                }
                ACH_LOG_INFO("Mind", "{} of 4000 rays hit something", hits);
                if (differ) ACH_LOG_WARN("Mind", "{} of 4000 rays differ", differ);
                check(differ == 0 && hits > 600, "T24.2: rays find the same with and without the quick look at each collider");
            }
        }
    }

    void checkPack(content::AssetDatabase& assets, const Check& check);      // PackCheck.cpp
    void checkMindCost(content::AssetDatabase& assets, const Check& check);

    void checkMinds(content::AssetDatabase& assets, const Check& check)
    {
        checkReading(check);
        checkThinking(check);
        checkSenses(assets, check);
        checkPack(assets, check);
        checkMindCost(assets, check);
    }
}
