// T22.4 — Self-test of what a graph shows while it blends. The clips move one bone in a way that tells what is played:
// "at 1", "at 2", ... keep it at x = 1, 2, ...; "ramp" moves it from 0 to 1 while it plays.
#include <Acheron/Anim/AnimGraphAsset.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/Logger.h>
#include <algorithm>
#include <cmath>
#include <format>
#include <random>

namespace acheron::anim
{
    using namespace content;

    namespace
    {
        constexpr f32 kStep = 1.0f / 60.0f;

        struct Bench
        {
            AssetDatabase& assets;
            u64 skeleton{ 0 };
            u32 made{ 0 };
            std::string wrong;

            void expect(bool ok, const std::string& what)
            {
                if (!ok) wrong += (wrong.empty() ? "" : "; ") + what;
            }
            u64 add(const std::string& json, const std::string& name = {})
            {
                const std::string path = "selftest://blend/" + (name.empty() ? std::to_string(made++) : name) + ".achanimgraph";
                AnimGraphAsset g{};
                g.name = "Blend";
                g.json = json;
                const u64 id = assets.addAnimGraph(path, std::move(g));
                std::string err;
                if (!updateAnimGraphAsset(assets, id, json, err)) expect(false, "graph refused: " + err);
                return id;
            }
        };

        struct Run
        {
            Bench& bench;
            AnimGraphPlayer player;
            Pose pose;
            RootMotionDelta move;
            std::vector<std::pair<std::string, f32>> events;
            f32 x{ 0.0f }, jump{ 0.0f };  // where the bone is, the furthest it went in a frame

            Run(Bench& b, const std::string& json) : bench(b)
            {
                const AnimGraphAsset* g = b.assets.animGraph(b.add(json));
                player.bind(g->id, g->revision, g->compiled);
            }
            void set(const char* name, f32 v) { (void)player.setParamByName(name, v); }
            f32 step(u32 frames = 1, f32 dt = kStep)
            {
                for (u32 i = 0; i < frames; ++i)
                {
                    const f32 last = x;
                    player.evaluate(dt, *bench.assets.skeleton(bench.skeleton), bench.assets, true, pose, &move, &events);
                    x = pose.positions[0].x;
                    jump = (std::max)(jump, std::abs(x - last));
                }
                return x;
            }
            bool in(std::string_view state, u32 layer = 0) const { return player.currentStateName(layer) == state; }
            usize count(std::string_view name) const
            {
                return static_cast<usize>(std::count_if(events.begin(), events.end(), [&](const auto& e) { return e.first == name; }));
            }
        };

        std::string graphOf(std::string params, std::string layers)
        {
            return R"({"format":"AcheronAnimGraph","version":1,"name":"G","parameters":[)" + std::move(params) + "],\"layers\":[" + std::move(layers) + "]}";
        }
        std::string number(const char* n) { return std::format(R"({{"name":"{}","type":"Float","default":0}})", n); }
        std::string clip(const char* name, const char* c, const char* more = "") { return std::format(R"({{"name":"{}","kind":"Clip","clip":"selftest://clip/{}"{}}})", name, c, more); }
        std::string go(const char* from, const char* to, const char* when, f32 time, const char* more = "")
        {
            return std::format(R"({{"from":"{}","to":"{}","condition":"{}","duration":{}{}}})", from, to, when, time, more);
        }
        std::string layer(const char* name, std::string states, std::string ways, const char* more = "")
        {
            return std::format(R"({{"name":"{}","states":[{}],"transitions":[{}]{}}})", name, states, ways, more);
        }
    }

    std::string checkAnimGraphBlending(AssetDatabase& assets)
    {
        Bench b{ assets };
        {
            SkeletonAsset s{};
            s.name = "Blend";
            s.bones.push_back({ "Root", -1 });
            b.skeleton = assets.addSkeleton("selftest://blend/skeleton", std::move(s));
            const auto add = [&](const std::string& name, f32 seconds, bool loops, f32 from, f32 to, const char* event) {
                AnimClipAsset c{};
                c.name = name;
                c.duration = seconds;
                c.looping = loops;
                BoneTrack t{};
                t.boneIndex = 0;
                t.boneName = "Root";
                t.positions = { { 0.0f, { from, 0.0f, 0.0f } }, { seconds, { to, 0.0f, 0.0f } } };
                c.tracks.push_back(std::move(t));
                if (event) c.events.push_back({ seconds * 0.5f, event, 1.0f });
                (void)assets.addAnimClip("selftest://clip/" + name, std::move(c));
            };
            for (i32 i = 0; i < 6; ++i) add("at" + std::to_string(i), 1.0f, true, static_cast<f32>(i), static_cast<f32>(i), nullptr);
            add("ramp", 1.0f, true, 0.0f, 1.0f, "slowStep");
            add("rampFast", 0.5f, true, 0.0f, 1.0f, "fastStep");
            add("once", 0.5f, false, 3.0f, 3.0f, "hit");
        }
        const std::string back = R"(,"looping":false)";

        // A blend takes the time it is given, while its condition stays true.
        {
            Run r(b, graphOf(number("go"), layer("Base", clip("A", "at0") + "," + clip("B", "at1"), go("A", "B", "go > 0.5", 0.5f) + "," + go("B", "A", "go < 0.5", 0.5f))));
            r.step(5);
            r.set("go", 1.0f);
            const f32 half = r.step(16);
            b.expect(half > 0.35f && half < 0.65f, std::format("half way through a blend it is at {:.2f}", half));
            b.expect(r.step(20) > 0.999f, "a blend does not end");
            b.expect(r.jump < 0.06f, std::format("a blend jumps {:.2f}", r.jump));
        }
        // Another blend that begins in the middle of one goes on from what is seen.
        for (const char* mode : { "Current", "Next", "Both" })
        {
            const std::string more = std::format(R"(,"interruptMode":"{}")", mode);
            Run r(b, graphOf(number("go"), layer("Base", clip("A", "at0") + "," + clip("B", "at1") + "," + clip("C", "at2"),
                go("A", "B", "go == 1", 0.5f, more.c_str()) + "," + go("A", "C", "go == 2", 0.5f) + "," + go("B", "C", "go == 2", 0.5f))));
            r.set("go", 1.0f);
            r.step(12);
            r.set("go", 2.0f);
            r.step(60);
            b.expect(r.in("C") && r.x > 1.999f, std::format("interrupted by {}: ends in {}", mode, r.player.currentStateName()));
            b.expect(r.jump < 0.12f, std::format("interrupted by {}: jumps {:.2f}", mode, r.jump));
        }
        // A layer above that is interrupted while it fades in.
        {
            Run r(b, graphOf(number("go"), layer("Base", clip("A", "at0"), "") + "," +
                layer("Top", R"({"name":"None","kind":"Empty"},)" + clip("B", "at1") + "," + clip("C", "at2"),
                      go("None", "B", "go == 1", 0.5f, R"(,"interruptMode":"Both")") + "," + go("B", "C", "go == 2", 0.5f) + "," + go("C", "None", "go == 0", 0.5f))));
            r.set("go", 1.0f);
            r.step(12);
            r.set("go", 2.0f);
            r.step(60);
            b.expect(r.x > 1.999f, std::format("a layer that fades in and changes ends at {:.2f}", r.x));
            r.set("go", 0.0f);
            r.step(60);
            b.expect(r.x < 0.001f, std::format("a layer that fades out ends at {:.2f}", r.x));
            b.expect(r.jump < 0.12f, std::format("a layer that is interrupted jumps {:.2f}", r.jump));
        }
        // An inertial blend out of nothing fades in too, also the second time.
        {
            Run r(b, graphOf(number("go"), layer("Base", clip("A", "at0"), "") + "," +
                layer("Top", R"({"name":"None","kind":"Empty"},)" + clip("B", "at1"),
                      go("None", "B", "go == 1", 0.5f, R"(,"curve":"Inertial")") + "," + go("B", "None", "go == 0", 0.5f))));
            for (u32 i = 0; i < 2; ++i)
            {
                r.set("go", 1.0f);
                r.step(50);
                r.set("go", 0.0f);
                r.step(50);
            }
            b.expect(r.jump < 0.08f, std::format("an inertial blend into a layer jumps {:.2f}", r.jump));
        }
        // Between a slow and a fast clip the step goes on where it was when the speed changes, and is heard.
        {
            Run r(b, graphOf(number("speed"), layer("Base",
                R"({"name":"Walk","kind":"Blend1D","paramX":"speed","samples1D":[{"coord":0,"clip":"selftest://clip/ramp"},{"coord":1,"clip":"selftest://clip/rampFast"}]})", "")));
            r.step(60 * 30);
            f32 worst = 0.0f;
            for (u32 i = 0; i < 300; ++i)
            {
                r.set("speed", 0.5f + 0.5f * std::sin(static_cast<f32>(i) * 0.05f));
                const f32 last = r.x;
                f32 went = r.step() - last;
                went -= std::floor(went);
                worst = (std::max)(worst, went);
            }
            b.expect(worst < 0.05f, std::format("a walk that gets faster jumps {:.2f} of a step", worst));
            r.events.clear();
            r.set("speed", 0.8f);
            r.step(60 * 6);
            b.expect(r.count("fastStep") >= 9 && r.count("fastStep") <= 11 && r.count("slowStep") == 0,
                     std::format("in 6 s of walking {} + {} steps are heard", r.count("slowStep"), r.count("fastStep")));
        }
        // Two walks of a group stay in step while one becomes the other.
        {
            Run r(b, graphOf(number("go"), layer("Base", clip("Walk", "ramp", R"(,"syncGroup":"feet")") + "," + clip("Run", "rampFast", R"(,"syncGroup":"feet")"), go("Walk", "Run", "go > 0.5", 0.6f))));
            r.step(20);
            r.set("go", 1.0f);
            f32 apart = 0.0f;
            for (u32 i = 0; i < 34; ++i)
            {
                r.step();
                const auto& l = r.player.layers[0];
                f32 d = l.prevStateTime / 1.0f - l.stateTime / 0.5f;
                d -= std::round(d);
                apart = (std::max)(apart, std::abs(d));
            }
            b.expect(apart < 0.01f, std::format("two walks of a group are {:.2f} of a step apart", apart));
        }
        // Between points on a plane: exact at the points, nowhere a jump.
        {
            std::string points;
            const f32 at[5][2] = { { 0, 0 }, { 0, 1 }, { 1, 0 }, { 0, -1 }, { -1, 0 } };
            for (i32 i = 0; i < 5; ++i) points += std::format(R"({}{{"coord":[{},{}],"clip":"selftest://clip/at{}"}})", i ? "," : "", at[i][0], at[i][1], i);
            Run r(b, graphOf(number("px") + "," + number("py"), layer("Base", R"({"name":"Move","kind":"Blend2D","paramX":"px","paramY":"py","samples2D":[)" + points + "]}", "")));
            for (i32 i = 0; i < 5; ++i)
            {
                r.set("px", at[i][0]);
                r.set("py", at[i][1]);
                b.expect(std::abs(r.step() - static_cast<f32>(i)) < 0.001f, std::format("at point {} it is {:.2f}", i, r.x));
            }
            r.set("px", 0.3f);
            r.set("py", 0.0f);
            r.step();
            r.jump = 0.0f;
            for (i32 i = 0; i <= 2000; ++i)
            {
                const f32 a = static_cast<f32>(i) * 0.00314159f, d = 0.75f + 0.45f * std::cos(a * 3.0f);
                r.set("px", std::cos(a) * d);
                r.set("py", std::sin(a) * d);
                r.step();
                if (i == 0) r.jump = 0.0f;
            }
            b.expect(r.jump < 0.05f, std::format("a walk that turns jumps {:.2f}", r.jump));
        }
        // "At the end" of a clip is not missed between two frames.
        {
            Run r(b, graphOf("", layer("Base", clip("A", "rampFast") + "," + clip("B", "at1"), go("A", "B", "", 0.1f, R"(,"hasExitTime":true,"exitTime":0.99)"))));
            r.step(6, 0.1f);
            b.expect(r.in("B"), "the end of a loop is missed at 10 fps");
        }
        // A graph in a state: its triggers are used up, it begins anew when the state is entered, it sees facts, two of them can blend.
        {
            const std::string blow = R"({"name":"hit","type":"Trigger","default":0})";
            for (const char* name : { "one", "two" })
                (void)b.add(graphOf(blow, layer("Base", clip("Wait", name[0] == 'o' ? "at1" : "at2") + "," + clip("Hit", "once", back.c_str()),
                    go("Wait", "Hit", "hit", 0.1f) + "," + go("Hit", "Wait", "", 0.1f, R"(,"hasExitTime":true,"exitTime":0.9)") + "," + go("Wait", "Hit", "fact.storm == true", 0.1f))), name);
            const auto sub = [](const char* n) { return std::format(R"({{"name":"{}","kind":"SubGraph","subGraph":"selftest://blend/{}.achanimgraph"}})", n, n); };
            Run r(b, graphOf(blow + "," + number("go"), layer("Base", sub("one") + "," + sub("two"), go("one", "two", "go == 1", 0.5f) + "," + go("two", "one", "go == 0", 0.5f))));
            r.step(3);
            r.set("hit", 1.0f);
            r.step(120);
            b.expect(r.count("hit") == 1, std::format("one trigger makes {} blows in a graph in a state", r.count("hit")));
            r.jump = 0.0f;
            r.set("go", 1.0f);
            const f32 half = r.step(16);
            r.step(30);
            b.expect(half > 1.3f && half < 1.7f && r.jump < 0.06f && std::abs(r.x - 2.0f) < 0.001f,
                     std::format("two graphs in states blend to {:.2f} half way, {:.2f} at the end, jump {:.2f}", half, r.x, r.jump));
        }
        // More "Any State" ways without a duration are no circle; a deep condition is right or refused.
        {
            std::string err;
            AnimGraphDoc doc;
            const std::string two = graphOf(number("a") + "," + number("c"), layer("Base", clip("A", "at0") + "," + clip("B", "at1") + "," + clip("C", "at2"),
                go("*", "B", "a > 0", 0.0f) + "," + go("*", "C", "c > 0", 0.0f)));
            b.expect(readAnimGraph(two, doc, err) && compileAnimGraph(doc, assets, err), "two ways from Any State are refused: " + err);
            for (const u32 deep : { 20u, 40u, 100u, 200000u })
            {
                std::string when;
                for (u32 i = 0; i < (std::min)(deep, 100u); ++i) when += "a == 0 and (";
                if (deep > 100u) when = std::string(deep, '(');
                when += "a == 1";
                when += std::string(deep, ')');
                err.clear();
                const bool taken = readAnimGraph(graphOf(number("a"), layer("Base", clip("A", "at0") + "," + clip("B", "at1"), go("A", "B", when.c_str(), 0.1f))), doc, err) && compileAnimGraph(doc, assets, err);
                if (!taken) { b.expect(!err.empty(), "a condition is refused without a word"); continue; }
                Run r(b, writeAnimGraph(doc));
                r.step(3);
                b.expect(r.in("A"), std::format("a condition {} deep is wrong", deep));
            }
        }
        // Damaged files: whatever is changed, no crash, and what is accepted can be played.
        u32 taken = 0;
        {
            const AnimGraphAsset* hero = assets.animGraph(AssetDatabase::idFromPath(kHeroLocomotionGraphPath));
            std::mt19937 rng(224);
            const std::string_view bits[] = { "1e39", "-1", "0", "null", "\"\"", "[]", "{}", "\"*\"", "4294967295", "true", "999999", "\"Idle\"", "\"SubGraph\"" };
            for (u32 i = 0; hero && i < 1500; ++i)
            {
                std::string text = hero->json;
                for (u32 k = 0; k < 1 + i % 3; ++k)
                {
                    const usize at = rng() % text.size();
                    if (i % 2) text[at] = static_cast<char>(rng() % 96 + 32);
                    else if (const usize v = text.find(": ", at); v != std::string::npos)
                        if (const usize end = text.find_first_of(",\n", v); end != std::string::npos) text.replace(v + 2, end - v - 2, bits[rng() % std::size(bits)]);
                }
                AnimGraphDoc doc;
                std::string err;
                if (!readAnimGraph(text, doc, err)) continue;
                const auto g = compileAnimGraph(doc, assets, err, i % 4 != 0);
                if (!g) { b.expect(!err.empty(), "refused without a word"); continue; }
                ++taken;
                AnimGraphPlayer p;
                p.bind(1, i + 1, g);
                Pose pose;
                for (f32& v : p.params) v = static_cast<f32>(rng() % 5) - 1.0f;
                for (u32 k = 0; k < 6; ++k) p.evaluate(k == 3 ? 5.0f : 0.1f, *assets.skeleton(b.skeleton), assets, true, pose);
                b.expect(!pose.positions.empty() && std::isfinite(pose.positions[0].x), std::format("a damaged file ({}) gives no number", i));
                if (b.wrong.size() > 2000) break;
            }
        }
        if (b.wrong.empty()) ACH_LOG_INFO("AnimGraph", "T22.4 blending: ok, {} of 1500 damaged files still played", taken);
        return b.wrong;
    }
}
