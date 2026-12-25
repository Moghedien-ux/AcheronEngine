// T24.3: tests of quests, conversations and cutscenes, without a window.
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Entity/EntityRuntime.h>
#include <Acheron/Script/LogicGraph.h>
#include <Acheron/Script/ScriptLogic.h>
#include <Acheron/Story/Story.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <cmath>
#include <format>
#include <random>

namespace acheron::story
{
    using Check = std::function<void(bool, const char*)>;

    namespace
    {
        u64 addFile(content::AssetDatabase& assets, const std::string& path, std::string text)
        {
            content::ScriptAsset s{};
            s.source = std::move(text);
            return assets.addScript(path, std::move(s));
        }

        std::string damaged(std::string t, std::mt19937& rng)
        {
            for (u32 n = 0; n <= rng() % 4; ++n)
            {
                const usize at = rng() % t.size();
                if (rng() % 3 == 0) t.erase(at, 1 + rng() % 12);
                else if (rng() % 2) t[at] = static_cast<char>(rng() % 256);
                else t.insert(at, std::string(1, "()\",:->=\n \t{}[]"[rng() % 15]));
                if (t.empty()) t = "x";
            }
            return t;
        }

        // ---- reading ------------------------------------------------------------------------------------------------------
        void checkReading(const Check& check)
        {
            const std::string good = "title \"The \\\"Well\\\"\" // it\nabout \"Water\"\nstarts when well.seen && day > 2\nrepeats\n\n"
                                     "find: \"Find it\"\n    goal \"The key\" when key.gold\n    goal \"Coins\" count coins + max(1, 2) of 10\n    optional \"Fast\" when time() < 5\n    if well.broken -> failed\n\n"
                                     "bring back:\n    goal \"Give\" when given\n    sets well.open = true, coins = coins - 5\n    then find\ndone: \"Good\"\n    sets reward = 3\n";
            std::string error;
            const auto q = readQuest(good, "a/b/Well.achquest", error);
            const bool fine = q && q->name == "Well" && q->title == "The \"Well\"" && q->starts.code && q->repeats && q->stages.size() == 4 && q->stages[0].goals.size() == 3 && q->stages[0].goals[1].of == 10.0 &&
                              q->stages[0].goals[2].optional && q->stages[0].goals[2].when.calls && !q->stages[0].goals[1].when.calls == false && q->stages[0].next == 1 && q->stages[0].ways[0].to == q->find(kFailed) &&
                              q->stages[1].next == 0 && q->stages[1].sets.size() == 2 && q->stages[2].sets.size() == 1 && q->starts.facts == std::vector<std::string>{ "well.seen", "day" };
            if (!fine) ACH_LOG_WARN("Story", "quest: {} {}", error, q ? q->stages.size() : 0);
            struct Bad { const char* text; const char* line; };
            const Bad bad[] = {
                { "", "Line 1" }, { "title \"x\"\n", "Line 1" }, { "done:\n", "Line 1" }, { "title x\na:\n", "Line 1" }, { "a:\n  goal \"x\"\n", "Line 2" }, { "a:\n  goal \"x\" when\n", "Line 2" },
                { "a:\n  goal \"x\" when (b\n", "Line 2" }, { "a:\n  goal \"x\" count b\n", "Line 2" }, { "a:\n  goal \"x\" count b of many\n", "Line 2" }, { "a:\n  goal \"x\" count b of 0\n", "Line 2" },
                { "a:\na:\n", "Line 2" }, { "a:\n  then b\n", "Line 2" }, { "a:\n  if x\n", "Line 2" }, { "a:\n  if x -> nowhere\n", "Line 2" }, { "a:\n  then done\n  then done\n", "Line 3" },
                { "a:\n  sets x\n", "Line 2" }, { "a:\n  sets quest.b = 1\n", "Line 2" }, { "a:\ndone:\n  goal \"x\" when y\n", "Line 3" }, { "  goal \"x\" when y\n", "Line 1" }, { "a: \"x\n", "Line 1" },
                { "a:\n  dance\n", "Line 2" }, { "a:\nabout \"late\"\n", "Line 2" } };
            u32 wrong = readQuest(questTemplate("My Quest 2"), "My Quest 2.achquest", error) && readQuest(questTemplate("7"), "7.achquest", error) ? 0 : 1;
            for (const Bad& b : bad)
                if (error.clear(); readQuest(b.text, "x.achquest", error) || !error.starts_with(b.line)) { ++wrong; ACH_LOG_WARN("Story", "'{}' gives '{}' instead of {}", b.text, error, b.line); }
            std::mt19937 rng(11);
            u32 usable = 0;
            for (u32 i = 0; i < 1000; ++i)
            {
                error.clear();
                const bool ok = readQuest(damaged(good, rng), "x.achquest", error) != nullptr;
                usable += ok;
                if (!ok && error.empty()) ++wrong;
            }
            check(fine && wrong == 0 && usable > 30 && usable < 970, "T24.3: quests are read; what is wrong is said with its line; 1,000 damaged ones");
        }

        // ---- quests -------------------------------------------------------------------------------------------------------
        // Made of numbers, so that what should happen can be worked out without any of the code under test.
        struct Model
        {
            struct Term { u32 fact{ 0 }; bool above{ true }; i32 than{ 0 }; };
            struct Goal { Term term; bool optional{ false }, count{ false }; };
            struct Way { Term term; u32 to{ 0 }; };
            struct Set { u32 fact{ 0 }, from{ 0 }; i32 plus{ 0 }; };
            struct Stage { std::vector<Goal> goals; std::vector<Way> ways; std::vector<Set> sets; u32 next{ kInvalidIndex }; };
            static constexpr u32 kFacts = 5;
            std::vector<Stage> stages;          // then done, then failed
            i32 facts[kFacts]{};
            u32 stage{ kInvalidIndex };
            bool loops{ false };

            bool holds(const Term& t) const { return t.above ? facts[t.fact] > t.than : facts[t.fact] < t.than; }
            void enter(u32 to) { stage = to; if (to < stages.size()) for (const Set& s : stages[to].sets) facts[s.fact] = facts[s.from] + s.plus; }
            void run()
            {
                for (u32 n = 0; stage < stages.size(); ++n)
                {
                    const Stage& s = stages[stage];
                    u32 to = kInvalidIndex;
                    for (const Way& w : s.ways) if (to == kInvalidIndex && holds(w.term)) to = w.to;
                    bool all = true;
                    for (const Goal& g : s.goals) all = all && (g.optional || (g.count ? facts[g.term.fact] >= g.term.than : holds(g.term)));
                    if (to == kInvalidIndex && all) to = s.next;
                    if (to == kInvalidIndex || to == stage) return;
                    if (n == 32) { loops = true; return; }
                    enter(to);
                }
            }
            std::string name(u32 at) const { return at == stages.size() ? "done" : at > stages.size() ? "failed" : std::format("s{}", at); }
        };

        void checkQuests(content::AssetDatabase& assets, const Check& check)
        {
            constexpr u32 kCount = 500, kSteps = 60;
            std::mt19937 rng(5);
            const auto pick = [&](u32 n) { return static_cast<u32>(rng() % n); };
            std::vector<Model> models(kCount);
            for (u32 i = 0; i < kCount; ++i)
            {
                Model& m = models[i];
                m.stages.resize(1 + pick(5));
                const u32 ends = static_cast<u32>(m.stages.size()) + 2;
                std::string text;
                const auto fact = [&](u32 f) { return std::format("rq{}.f{}", i, f); };
                const auto term = [&] { return Model::Term{ pick(Model::kFacts), pick(3) > 0, static_cast<i32>(pick(7)) }; };
                const auto say = [&](const Model::Term& t) { return std::format("{} {} {}", fact(t.fact), t.above ? '>' : '<', t.than); };
                for (u32 s = 0; s < m.stages.size(); ++s)
                {
                    Model::Stage& stage = m.stages[s];
                    text += std::format("s{}: \"Stage\"\n", s);
                    bool aims = false;
                    for (u32 n = pick(4); n-- > 0;)
                    {
                        Model::Goal g{ term(), pick(4) == 0, pick(3) == 0 };
                        if (g.count) g.term.than = 1 + g.term.than;
                        aims = aims || !g.optional;
                        text += std::format("  {} \"g\" {}\n", g.optional ? "optional" : "goal", g.count ? std::format("count {} of {}", fact(g.term.fact), g.term.than) : "when " + say(g.term));
                        stage.goals.push_back(g);
                    }
                    for (u32 n = pick(3); n-- > 0;)
                    {
                        const Model::Way w{ term(), pick(ends) };
                        text += std::format("  if {} -> {}\n", say(w.term), m.name(w.to));
                        stage.ways.push_back(w);
                    }
                    if (pick(2))
                    {
                        const Model::Set a{ pick(Model::kFacts), pick(Model::kFacts), static_cast<i32>(pick(5)) - 2 }, b{ pick(Model::kFacts), pick(Model::kFacts), 1 };
                        text += std::format("  sets {} = {} + {}, {} = {} + {}\n", fact(a.fact), fact(a.from), a.plus, fact(b.fact), fact(b.from), b.plus);
                        stage.sets = { a, b };
                    }
                    if (pick(3) == 0) { stage.next = pick(ends); text += std::format("  then {}\n", m.name(stage.next)); }
                    else if (aims) stage.next = s + 1;  // the last one: done
                }
                (void)addFile(assets, std::format("selftest://Rq{}.achquest", i), std::move(text));
            }

            world::Scene scene;
            entity::EntityRuntime rt;
            StorySystem story;
            story.quiet = true;
            rt.story = &story;
            const auto begin = [&](const JsonValue* told, const JsonValue* state) { rt.begin(scene, assets, state); story.begin(rt, scene, assets, told); };
            begin(nullptr, nullptr);
            u32 wrong = 0, loops = 0, unseen = 0, over = 0, loads = 0;
            for (u32 i = 0; i < kCount; ++i)
            {
                if (!story.beginQuest(std::format("Rq{}", i))) ++wrong;
                models[i].enter(0);
            }
            for (u32 step = 0; step < kSteps; ++step)
            {
                for (u32 i = 0; i < kCount; ++i)
                {
                    Model& m = models[i];
                    if (m.loops) continue;
                    for (u32 n = pick(3); n-- > 0;)
                    {
                        const u32 f = pick(Model::kFacts);
                        m.facts[f] = static_cast<i32>(pick(9));
                        rt.facts.set(std::format("rq{}.f{}", i, f), static_cast<f64>(m.facts[f]));
                    }
                    m.run();
                }
                rt.tick(1.0f / 60.0f, {});
                for (u32 i = 0; i < kCount; ++i)
                {
                    Model& m = models[i];
                    if (m.loops && m.stage == kInvalidIndex) continue;
                    const StorySystem::QuestView* q = story.quest(std::format("Rq{}", i));
                    if (m.loops) { ++loops; unseen += !q || !q->tooFast; m.stage = kInvalidIndex; continue; }  // it is left alone from here on
                    bool same = q && q->stage != kInvalidIndex && q->quest->stages[q->stage].name == m.name(m.stage) && !q->tooFast;
                    for (u32 f = 0; f < Model::kFacts; ++f) same = same && rt.facts.number(std::format("rq{}.f{}", i, f)) == m.facts[f];
                    if (!same && ++wrong < 4)
                    {
                        std::string facts;
                        for (u32 f = 0; f < Model::kFacts; ++f) facts += std::format(" {}/{}", rt.facts.number(std::format("rq{}.f{}", i, f)), m.facts[f]);
                        ACH_LOG_WARN("Story", "random quest {} step {}: '{}' instead of '{}', circles {}, facts{}\n{}", i, step, q && q->stage != kInvalidIndex ? q->quest->stages[q->stage].name : "-", m.name(m.stage), q && q->tooFast, facts,
                                     assets.script(assets.resolve(std::format("selftest://Rq{}.achquest", i), reflect::AssetKind::Script))->source);
                    }
                    if (step + 1 == kSteps) over += m.stage >= m.stages.size();
                }
                if (step % 6 == 5)  // through a saved game
                {
                    const JsonValue facts = rt.facts.save(), told = story.save(), state = rt.saveState();
                    story.end();
                    rt.end();
                    rt.facts.restart();
                    rt.facts.load(facts);
                    begin(&told, &state);
                    ++loads;
                }
            }
            ACH_LOG_INFO("Story", "{} random quests, {} steps, {} saved games: {} differ, {} go in circles, {} are over", kCount, kSteps, loads, wrong, loops, over);
            check(wrong == 0 && unseen == 0 && loops > 3 && over > 100 && over < kCount, "T24.3: 500 random quests go where a slow reference says, through saved games too; circles are noticed");
            story.end();
            rt.end();

            // What only happens now and then: starts, repeats, setQuest, a new version of the file, a function in a condition.
            (void)addFile(assets, "selftest://StA.achquest", "starts when sta.go\nrepeats\none: goal\n");
            const u64 id = addFile(assets, "selftest://StA.achquest", "starts when sta.go\nrepeats\none:\n  goal \"a\" when sta.a\n");
            (void)addFile(assets, "selftest://StB.achquest", "one:\n  goal \"wait\" when time() > stb.at\n");
            (void)addFile(assets, "selftest://StC.achquest", "one:\n  goal \"a\" when stc.on && stc.rounds >= 0\n  sets stc.rounds = stc.rounds + 1\ntwo:\n  goal \"b\" when stc.on\n  then one\n");
            rt.facts.restart();
            begin(nullptr, nullptr);
            const auto stage = [&](const char* name) { const game::FactValue* f = rt.facts.find(std::string("quest.") + name); return f ? game::factToString(*f) : std::string("-"); };
            const auto tick = [&] { rt.tick(0.1f, {}); };
            tick();
            bool ok = stage("StA") == "-";
            rt.facts.set("sta.go", true); tick();
            ok = ok && stage("StA") == "one" && !story.beginQuest("StA");
            rt.facts.set("sta.a", 1.0); tick();
            ok = ok && stage("StA") == "done";
            rt.facts.set("sta.a", 0.0); tick();
            ok = ok && stage("StA") == "done" && story.beginQuest("StA") && stage("StA") == "one";  // repeats, but not by itself
            ok = ok && story.setQuest("StA", "failed") && stage("StA") == "failed" && !story.setQuest("StA", "nowhere") && !story.beginQuest("Nobody");
            const bool begins = ok;
            rt.facts.set("stb.at", rt.time() + 0.35);
            ok = story.beginQuest("StB");
            for (u32 i = 0; i < 3; ++i) { tick(); ok = ok && stage("StB") == "one" && story.stats().conditions <= 2; }
            for (u32 i = 0; i < 3; ++i) tick();
            const bool lives = ok && stage("StB") == "done";
            (void)story.beginQuest("StA");
            assets.script(id)->source = "one:\n  goal \"b\" when\n";
            tick();
            const bool kept = story.quest("StA")->error.starts_with("Line 2") && story.quest("StA")->quest && stage("StA") == "one";
            assets.script(id)->source = "one:\n  goal \"another one\" when sta.b\nmore:\n  goal \"c\" when sta.c\n";
            rt.facts.set("sta.b", true);
            tick();
            const bool fresh = story.quest("StA")->error.empty() && stage("StA") == "more";
            if (!begins || !lives || !kept || !fresh) ACH_LOG_WARN("Story", "quests: begins {} lives {} kept {} fresh {}: {} {}", begins, lives, kept, fresh, stage("StA"), stage("StB"));
            check(begins && lives && kept && fresh, "T24.3: quests begin by themselves, repeat, wait for functions; the file changes while they run");
            // A quest that goes in circles and changes its own facts rests until something else changes one.
            rt.facts.set("stc.on", 1.0);
            (void)story.beginQuest("StC");
            tick();
            const f64 first = rt.facts.number("stc.rounds");
            for (u32 i = 0; i < 20; ++i) tick();
            const f64 later = rt.facts.number("stc.rounds");
            rt.facts.set("stc.on", 2.0); tick();
            const f64 again = rt.facts.number("stc.rounds");
            if (first < 2.0 || first > 40.0 || later != first || again <= later) ACH_LOG_WARN("Story", "circle: {} rounds, {} later, {} after a change", first, later, again);
            check(first >= 2.0 && first <= 40.0 && later == first && again > later, "T24.3: a quest that goes in circles rests until a fact changes");
            story.enabled = false;
            check(!story.beginQuest("StB"), "T24.3: --no-story: quests stand still");
            story.end();
            rt.end();
        }

        // ---- cost ---------------------------------------------------------------------------------------------------------
        void checkCost(content::AssetDatabase& assets, const Check& check)
        {
            for (u32 i = 0; i < 200; ++i)
            {
                std::string t = "a:\n";
                for (u32 g = 0; g < 5; ++g) t += std::format("  goal \"Goal\" when cost{}.f{} > 5 && !cost.over\n", i, g);
                (void)addFile(assets, std::format("selftest://Cost{}.achquest", i), std::move(t));
            }
            world::Scene scene;
            entity::EntityRuntime rt;
            StorySystem story;
            story.quiet = true;
            rt.story = &story;
            rt.begin(scene, assets);
            story.begin(rt, scene, assets);
            for (u32 i = 0; i < 200; ++i)
            {
                (void)story.beginQuest(std::format("Cost{}", i));
                for (u32 g = 0; g < 5; ++g) rt.facts.set(std::format("cost{}.f{}", i, g), 1.0);
            }
            f64 still = 1e9, changed = 1e9;
            u32 looked = 0;
            for (u32 i = 0; i < 60; ++i)
            {
                const bool other = i % 2 == 1;
                if (other) rt.facts.set("cost7.f1", static_cast<f64>(i % 5));
                rt.tick(1.0f / 60.0f, {});
                if (i < 10) continue;
                (other ? changed : still) = (std::min)(other ? changed : still, story.stats().milliseconds);
                if (other) looked = (std::max)(looked, story.stats().conditions);
            }
            ACH_LOG_INFO("Story", "200 quests with 1,000 goals: {:.4f} ms a frame, {:.4f} ms when a fact changed ({} conditions)", still, changed, looked);
            check(story.stats().active == 200 && still < 0.15 && changed < 0.9, "T24.3: cost of 200 quests");
            story.end();
            rt.end();
        }

        // ---- conversations ------------------------------------------------------------------------------------------------
        constexpr const char* kTalker = R"(
var log = []
var other = nil
var closed = false
var pings = 0
on go() {
    say "one"
    say "A voice": "two"
    say other: "three" for 2
    choice "Which?" {
        "never" if closed { add(log, "never") }
        "left" { add(log, "left"); say "went left" }
        "right" { add(log, "right") }
    }
    choice { "nobody" if closed { add(log, "nobody") } }
    add(log, "end")
}
on ping(n) { pings += n }
)";

        struct Stagehand
        {
            content::AssetDatabase& assets;
            u64 cls;
            world::Scene scene;
            entity::EntityRuntime rt;
            StorySystem story;
            std::vector<EntityId> people;
            std::string seen;      // what the player was shown
            std::string last;

            Stagehand(content::AssetDatabase& a, u64 c, u32 count) : assets(a), cls(c)
            {
                rt.story = &story;
                story.quiet = true;
                for (u32 i = 0; i < count; ++i)
                {
                    people.push_back(assets.classLibrary().spawn(scene, cls, {}));
                    scene.name(people.back()) = std::format("P{}", i);
                }
                scene.updateTransforms();
                rt.begin(scene, assets);
                story.begin(rt, scene, assets);
                rt.tick(1.0f / 60.0f, {});  // scripts get their variables in their first frame
            }
            ~Stagehand() { story.end(); rt.end(); }
            std::string value(u32 who, std::string_view name) { const script::Value* v = script::scriptVariable(rt, people[who], name); return v ? v->toString() : std::string("?"); }
            void set(u32 who, std::string_view name, script::Value v) { *const_cast<script::Value*>(script::scriptVariable(rt, people[who], name)) = std::move(v); }
            void go(u32 who) { rt.send(ecs::kNullEntity, people[who], rt.declareMessage("go")); }
            void reload()
            {
                const JsonValue facts = rt.facts.save(), told = story.save(), state = rt.saveState();
                story.end();
                rt.end();
                rt.facts.restart();
                rt.facts.load(facts);
                rt.begin(scene, assets, &state);
                story.begin(rt, scene, assets, &told);
            }
            // The player reads each thing for `patience` frames; answers with `answer`.
            void play(u32 frames, f32 dt, i32 answer, u32 patience, bool saves = false)
            {
                u32 looking = 0;
                for (u32 i = 0; i < frames; ++i)
                {
                    rt.tick(dt, {});
                    const StorySystem::Talk& t = story.talk();
                    const std::string now = !t.active ? std::string() : t.speaker + ":" + t.text + (t.choosing ? std::format("[{}]", t.answers.size()) : "");
                    if (now != last) { if (!now.empty()) seen += now + " "; last = now; looking = 0; }
                    if (t.active && ++looking >= patience) { looking = 0; if (t.choosing) story.choose(answer); else story.next(); }
                    else if (saves) reload();
                }
                if (saves) rt.tick(dt, {});
            }
        };

        void checkTalk(content::AssetDatabase& assets, const Check& check)
        {
            (void)addFile(assets, "selftest://Talks.achscript", kTalker);
            content::ClassAsset c{};
            c.name = "Talks";
            c.json = R"({ "format": "AcheronClass", "version": 1, "name": "Talks", "properties": [ { "name": "speakerName", "type": "String" } ], "settings": { "logic": "selftest://Talks.achscript" } })";
            const u64 cls = assets.addClass("selftest://Talks", std::move(c));
            const std::string whole = "P0:one A voice:two P1:three P1:Which?[2] P0:went left ";
            u32 wrong = 0;
            const auto expect = [&](const char* what, const std::string& got, const std::string& want) { if (got != want) { ++wrong; ACH_LOG_WARN("Story", "talk, {}: '{}' instead of '{}'", what, got, want); } };
            // "Which?" is asked by whoever has the script; P0 again.
            const std::string right = "P0:one A voice:two P1:three P0:Which?[2] P0:went left ";
            for (const auto& [name, dt, frames, saves] : { std::tuple{ "60 a second", 1.0f / 60.0f, 80u, false }, { "1 a second", 1.0f, 80u, false }, { "240 a second", 1.0f / 240.0f, 80u, false }, { "saved in every frame", 1.0f / 60.0f, 80u, true } })
            {
                Stagehand s(assets, cls, 2);
                s.set(0, "other", script::Value(s.people[1]));
                s.go(0);
                s.play(frames, dt, 1, name == std::string_view("1 a second") ? 1 : 4, saves);
                expect(name, s.seen, right);
                expect(name, s.value(0, "log"), "[left, end]");
                if (s.story.talk().active || s.rt.facts.find("temp.talking")) { ++wrong; ACH_LOG_WARN("Story", "talk, {}: it is still open", name); }
            }
            check(wrong == 0, "T24.3: a conversation is the same with 1, 60 and 240 frames a second and when it is saved in every one");

            wrong = 0;
            {
                Stagehand s(assets, cls, 2);  // two at once: one after the other
                for (u32 i : { 0u, 1u }) { s.set(i, "other", script::Value(std::string("X"))); s.go(i); }
                s.play(160, 1.0f / 60.0f, 2, 3);
                expect("two at once", s.seen, "P0:one A voice:two X:three P0:Which?[2] P1:one A voice:two X:three P1:Which?[2] ");
                expect("two at once", s.value(0, "log") + s.value(1, "log"), "[right, end][right, end]");
            }
            {
                Stagehand s(assets, cls, 2);  // the first one is destroyed while it speaks
                for (u32 i : { 0u, 1u }) { s.set(i, "other", script::Value(std::string("X"))); s.go(i); }
                s.play(2, 1.0f / 60.0f, 2, 100);
                s.rt.destroy(s.people[0]);
                s.play(80, 1.0f / 60.0f, 2, 3);
                expect("destroyed", s.seen, "P0:one P1:one A voice:two X:three P1:Which?[2] ");
            }
            {
                Stagehand s(assets, cls, 2);  // the one it lets speak is destroyed
                s.set(0, "other", script::Value(s.people[1]));
                s.go(0);
                s.play(3, 1.0f / 60.0f, 2, 100);
                s.rt.destroy(s.people[1]);
                s.play(80, 1.0f / 60.0f, 2, 3);
                expect("speaker gone", s.seen, "P0:one A voice:two P0:Which?[2] ");
                expect("speaker gone", s.value(0, "log"), "[right, end]");
            }
            {
                Stagehand s(assets, cls, 2);  // two seconds, and nobody reads
                s.set(0, "other", script::Value(std::string("X")));
                s.go(0);
                s.play(1, 1.0f / 60.0f, 1, 100);
                for (u32 i = 0; i < 2; ++i) { s.story.next(); s.play(2, 1.0f / 60.0f, 1, 100); }
                s.play(110, 1.0f / 60.0f, 1, 1000);
                const bool waits = s.last == "X:three";
                s.play(20, 1.0f / 60.0f, 1, 1000);
                if (!waits || s.last != "P0:Which?[2]") { ++wrong; ACH_LOG_WARN("Story", "talk, by itself: {} '{}'", waits, s.last); }
                s.story.choose(0);  // not open
                s.play(3, 1.0f / 60.0f, 1, 1000);
                if (s.value(0, "log") != "[]") { ++wrong; ACH_LOG_WARN("Story", "talk: an answer that is not open was taken"); }
                s.set(0, "closed", script::Value(true));  // now it is
                s.play(2, 1.0f / 60.0f, 1, 1000);
                s.story.choose(0);
                s.play(2, 1.0f / 60.0f, 1, 1000);
                expect("opened later", s.value(0, "log"), "[never]");
            }
            {
                Stagehand s(assets, cls, 2);
                s.story.enabled = false;
                s.go(0);
                s.play(12, 1.0f / 60.0f, 1, 1000);
                expect("switched off", s.seen + s.value(0, "log"), "[left, end]");
            }
            check(wrong == 0, "T24.3: two conversations at once, speakers that disappear, lines with a time, answers that open and close, --no-story");

            // The same as nodes.
            script::LogicGraph g;
            const auto add = [&](const char* kind, const char* name, std::vector<std::string> params = {}, std::map<std::string, JsonValue> values = {}) { g.nodes.push_back({ g.nextId, kind, name, {}, std::move(params), std::move(values), false }); return g.nextId++; };
            g.variables = { { "log", JsonValue::Array{} } };
            const u32 go = add("message", "go"), one = add("say", "", {}, { { "text", "one" } }), two = add("say", "", {}, { { "text", "two" }, { "seconds", 0.5 } });
            const u32 which = add("choice", "3", {}, { { "question", "Which?" }, { "answer 1", "never" }, { "if 1", false }, { "answer 2", "left" }, { "answer 3", "right" } });
            const u32 log = add("get", "log"), left = add("call", "add", {}, { { "x", "left" } }), end = add("call", "add", {}, { { "x", "end" } });
            bool wires = g.connect(go, "then", one, "do") && g.connect(one, "then", two, "do") && g.connect(two, "then", which, "do") && g.connect(which, "2", left, "do") && g.connect(which, "then", end, "do");
            wires = wires && g.connect(log, "value", left, "list") && g.connect(log, "value", end, "list");
            (void)addFile(assets, "selftest://Talks2.achgraph", script::writeGraph(g));
            content::ClassAsset d{};
            d.name = "Talks2";
            d.json = R"({ "format": "AcheronClass", "version": 1, "name": "Talks2", "settings": { "logic": "selftest://Talks2.achgraph" } })";
            Stagehand s(assets, assets.addClass("selftest://Talks2", std::move(d)), 1);
            wrong = 0;
            s.go(0);
            s.play(60, 1.0f / 60.0f, 1, 4);
            expect("graph", s.seen + s.value(0, "log"), "P0:one P0:two P0:Which?[2] [left, end]");
            check(wires && wrong == 0, "T24.3: 'say' and 'choice' as nodes");
        }

        // ---- cutscenes ----------------------------------------------------------------------------------------------------
        constexpr const char* kCut = R"({ "duration": 4, "blendIn": 0.5, "keys": [ { "t": 0, "pos": [0, 2, -5], "lookAt": [0, 1, 0], "weather": { "cloudCoverage": 0.9 } }, { "t": 2, "pos": [5, 2, 0], "lookAt": [0, 1, 0], "cut": true }, { "t": 4, "pos": [6, 2, 0], "lookAt": [0, 1, 0] } ],
  "tracks": [ { "entity": "Box", "move": [ { "t": 0, "pos": [0, 0, 0] }, { "t": 1, "pos": [4, 1, 0], "rot": [0, 90, 0] }, { "t": 3, "pos": [4, 1, 6], "scale": [2, 2, 2] } ],
                "fields": [ { "field": "Light.intensity", "keys": [ { "t": 1, "value": 2 }, { "t": 3.5, "value": 9 } ] } ] } ],
  "lines": [ { "t": 0.5, "seconds": 1, "who": "P0", "text": "Look" } ],
  "messages": [ { "t": 0, "to": "P0", "message": "ping", "value": 1 }, { "t": 2, "to": "P0", "message": "ping", "value": 10 }, { "t": 4, "to": "P0", "message": "ping", "value": 100 } ],
  "fade": [ { "t": 0, "value": 1 }, { "t": 1, "value": 0 } ] })";

        void checkCutscenes(content::AssetDatabase& assets, const Check& check)
        {
            std::string error;
            std::mt19937 rng(3);
            u32 wrong = checkStoryFile("x.achcut", kCut, error) ? 0 : 1, usable = 0;
            for (u32 i = 0; i < 1000; ++i)
            {
                error.clear();
                const std::string text = damaged(kCut, rng);
                const bool ok = checkStoryFile("x.achcut", text, error);
                usable += ok;
                if (!ok && error.empty()) ++wrong;
                CinematicSequence s;
                if (const auto json = JsonValue::parse(text); ok && json && s.read(*json, error))
                    for (f32 t = -1.0f; t < 6.0f; t += 0.37f)
                    {
                        const CinematicSample at = s.sample(t);
                        if (!std::isfinite(at.position.x + at.yaw + at.pitch + at.fovDegrees)) { ++wrong; ACH_LOG_WARN("Story", "a camera without a place at {}: {}", t, text); break; }
                    }
            }
            // Between two keys a curve stays between them.
            for (u32 i = 0; i < 300; ++i)
            {
                Curve c;
                f32 t = 0.0f;
                for (u32 k = 0; k < 6; ++k) c.keys.push_back({ t += 0.01f + static_cast<f32>(rng() % 100) * 0.02f, { static_cast<f32>(rng() % 21) - 10.0f }, rng() % 4 == 0, rng() % 4 == 0 });
                for (u32 k = 0; k + 1 < c.keys.size(); ++k)
                    for (f32 f = 0.0f; f <= 1.0f; f += 0.05f)
                    {
                        f32 v[4]{};
                        c.sample(std::lerp(c.keys[k].time, c.keys[k + 1].time, f), v, 1);
                        const auto [lo, hi] = std::minmax(c.keys[k].value[0], c.keys[k + 1].value[0]);
                        if (!(v[0] >= lo - 1e-3f && v[0] <= hi + 1e-3f)) ++wrong;
                    }
            }
            check(wrong == 0 && usable > 20, "T24.3: cutscenes are read, 1,000 damaged ones too; curves stay between their keys");

            (void)addFile(assets, "selftest://Test.achcut", kCut);
            const u64 cls = assets.resolve("selftest://Talks", reflect::AssetKind::Class);
            {   // T26.2: the story says when a look counts
                Stagehand s(assets, cls, 1);
                auto& zone = s.scene.registry().emplace<world::LookZoneComponent>(s.scene.createEntity("Danger"));
                zone.when = "alarm == true && enemies > 2";
                const auto after = [&](bool alarm, f64 enemies) { s.rt.facts.set("alarm", alarm); s.rt.facts.set("enemies", enemies); s.rt.tick(1.0f / 60.0f, {}); return zone.holds; };
                s.rt.tick(1.0f / 60.0f, {});
                const bool before = zone.holds, few = after(true, 2.0), many = after(true, 3.0), over = after(false, 3.0);
                check(!before && !few && many && !over, "T26.2: facts switch a look zone on and off");
            }
            enum class How { Watched, Slow, Skipped, SkippedLater, Saved, Off };
            std::string first;
            bool same = true, shown = true;
            for (const How how : { How::Watched, How::Slow, How::Skipped, How::SkippedLater, How::Saved, How::Off })
            {
                Stagehand s(assets, cls, 1);
                const EntityId box = s.scene.createEntity("Box");
                s.scene.registry().emplace<world::LightComponent>(box).intensity = 1.0f;
                auto& env = s.scene.registry().emplace<world::EnvironmentComponent>(s.scene.createEntity("Air"));
                env.cloudCoverage = 0.25f;
                const auto air = [&] { f32 v = -1.0f; s.scene.registry().each<world::EnvironmentComponent>([&](EntityId, world::EnvironmentComponent& e) { v = e.cloudCoverage; }); return v; };
                s.story.enabled = how != How::Off;
                bool played = s.story.playCutscene("selftest://Test.achcut", s.people[0]);
                const f32 dt = how == How::Slow ? 0.7f : 1.0f / 60.0f;
                if (how == How::Skipped) s.story.stopCutscene();
                for (u32 i = 0; i < 300; ++i)
                {
                    s.rt.tick(dt, {});
                    if (how == How::Watched && i == 60)
                    {
                        const auto& t = s.scene.transform(box);
                        shown = shown && s.story.inCutscene() && s.story.shot() && s.story.shot()->number == 0 && std::abs(t.position.x - 4.0) < 0.05 && std::abs(air() - 0.9f) < 1e-4f && s.rt.facts.truthy("temp.cutscene");
                    }
                    if (how == How::Watched && i == 150) shown = shown && s.story.shot() && s.story.shot()->number == 1;
                    if (how == How::SkippedLater && i == 130) s.story.stopCutscene();
                    if (how == How::Saved && i % 7 == 3) s.reload();
                }
                const auto& t = s.scene.transform(box);
                const std::string end = std::format("{:.3f} {:.3f} {:.3f} | {:.3f} {:.3f} | {:.2f} | {:.2f} | {:.2f} | {} {}", t.position.x, t.position.y, t.position.z, std::abs(t.rotation.y), std::abs(t.rotation.w), t.scale.x,
                                                    s.scene.registry().get<world::LightComponent>(box).intensity, air(), s.value(0, "pings"), s.story.inCutscene() || s.rt.facts.truthy("temp.cutscene"));
                if (first.empty()) { first = end; ACH_LOG_INFO("Story", "after the cutscene: {}", end); }
                if (end != first || !played) { same = false; ACH_LOG_WARN("Story", "cutscene, way {}: {} instead of {}", static_cast<u32>(how), end, first); }
            }
            const bool right = first == "4.000 1.000 6.000 | 0.707 0.707 | 2.00 | 9.00 | 0.25 | 111 false";
            check(shown && same && right, "T24.3: watched, with long frames, skipped, saved or switched off: a cutscene leaves the same behind");

            // Looking at one in the editor changes nothing.
            world::Scene scene;
            const EntityId box = scene.createEntity("Box");
            scene.registry().emplace<world::LightComponent>(box).intensity = 1.0f;
            scene.transform(box).position = { 7, 8, 9 };
            CinematicSequence sequence;
            const auto json = JsonValue::parse(kCut);
            bool ok = json && sequence.read(*json, error);
            SequenceStage stage;
            stage.bind(sequence, scene);
            stage.pose(scene, 2.0f);
            ok = ok && scene.transform(box).position.x < 5.0;
            stage.restore(scene);
            ok = ok && scene.transform(box).position.x == 7.0 && scene.transform(box).scale.x == 1.0f && scene.registry().get<world::LightComponent>(box).intensity == 1.0f;
            check(ok, "T24.3: a preview puts everything back");
        }
    }

    void checkStories(content::AssetDatabase& assets, const Check& check)
    {
        checkReading(check);
        checkQuests(assets, check);
        checkCost(assets, check);
        checkTalk(assets, check);
        checkCutscenes(assets, check);
    }
}
