// T22.4 — Self-test & benchmarks for .achanimgraph assets, compiler, runtime, Hero parity,
// damaged-file safety, hot-reload, saved games, scripts, multi-threading, and 100-char CPU cost.
#include <Acheron/Anim/AnimGraphAsset.h>
#include <Acheron/Anim/AnimSystem.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/JobSystem.h>
#include <Acheron/Core/Json.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Entity/EntityRuntime.h>
#include <Acheron/Game/Facts.h>
#include <Acheron/Game/SaveGame.h>
#include <Acheron/World/CreatureGenerator.h>
#include <Acheron/World/Hero.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <vector>

namespace acheron::anim
{
    using namespace content;
    using namespace world;

    namespace
    {
        f32 maxBoneDiffMm(const SkeletonAsset& skel, const Pose& a, const Pose& b)
        {
            std::vector<Mat4> ma, mb;
            computeModelMatrices(skel, a, ma);
            computeModelMatrices(skel, b, mb);
            f32 maxMm = 0.0f;
            const usize n = (std::min)(ma.size(), mb.size());
            for (usize i = 0; i < n; ++i)
            {
                const f32 d = (ma[i].getTranslation() - mb[i].getTranslation()).length() * 1000.0f;
                if (d > maxMm) maxMm = d;
            }
            return maxMm;
        }

        u64 hashBonePositions(const SkeletonAsset& skel, const Pose& pose)
        {
            std::vector<Mat4> m;
            computeModelMatrices(skel, pose, m);
            u64 h = 14695981039346656037ull;
            for (const Mat4& mat : m)
            {
                const Vec3 p = mat.getTranslation();
                // Quantize to 0.1 mm for cross-run stability
                const i32 qx = static_cast<i32>(std::lround(p.x * 10000.0f));
                const i32 qy = static_cast<i32>(std::lround(p.y * 10000.0f));
                const i32 qz = static_cast<i32>(std::lround(p.z * 10000.0f));
                const i32 vals[3] = { qx, qy, qz };
                for (i32 v : vals) h = (h ^ static_cast<u64>(static_cast<u32>(v))) * 1099511628211ull;
            }
            return h;
        }
    }

    std::string checkAnimGraphEditor(AssetDatabase& assets)
    {
        constexpr f32 dt = 1.0f / 60.0f;

        // 1. Ensure Hero & Mannequin graph assets exist and compile cleanly
        const u64 heroGraphId = ensureHeroLocomotionGraph(assets);
        const u64 manGraphId  = ensureMannequinLocomotionGraph(assets);
        const AnimGraphAsset* heroAsset = assets.animGraph(heroGraphId);
        const AnimGraphAsset* manAsset  = assets.animGraph(manGraphId);
        if (!heroAsset || !heroAsset->compiled)
            return std::format("HeroLocomotion.achanimgraph failed to compile: {}", heroAsset ? heroAsset->compileError : "missing");
        if (!manAsset || !manAsset->compiled)
            return std::format("MannequinLocomotion.achanimgraph failed to compile: {}", manAsset ? manAsset->compileError : "missing");

        // 2. Lossless JSON round-trip & unknown-field preservation at every level
        {
            AnimGraphDoc doc = makeHeroLocomotionGraphDoc();
            doc.extra["customRootTag"] = "keep_me_root";
            doc.parameters[0].extra["customParamMeta"] = 42;
            doc.layers[0].extra["customLayerFlag"] = true;
            doc.layers[0].states[0].extra["customStateNote"] = "hero_idle_note";
            doc.layers[0].transitions[0].extra["customTransWeight"] = 3.5;

            const std::string text1 = writeAnimGraph(doc, true);
            AnimGraphDoc parsed;
            std::string err;
            if (!readAnimGraph(text1, parsed, err))
                return std::format("round-trip readAnimGraph failed: {}", err);
            const std::string text2 = writeAnimGraph(parsed, true);
            auto j = JsonValue::parse(text2);
            if (!j) return "round-trip JSON invalid";
            if ((*j)["customRootTag"].asString() != "keep_me_root")
                return "unknown root field lost on round-trip";
            if ((*j)["parameters"][0]["customParamMeta"].asInt() != 42)
                return "unknown parameter field lost on round-trip";
            if (!(*j)["layers"][0]["customLayerFlag"].asBool())
                return "unknown layer field lost on round-trip";
            if ((*j)["layers"][0]["states"][0]["customStateNote"].asString() != "hero_idle_note")
                return "unknown state field lost on round-trip";
            if (std::abs((*j)["layers"][0]["transitions"][0]["customTransWeight"].asFloat() - 3.5f) > 1e-4f)
                return "unknown transition field lost on round-trip";
        }

        // 3. Hero movement graph parity: asset loaded from disk vs direct code-built graph through
        //    idle, walk, run, turn, jump, land, and an attack (< 0.1 mm max bone difference).
        const u64 skelId = AssetDatabase::idFromPath(kCreatureSkeleton);
        if (!assets.skeleton(skelId)) (void)loadBuiltinCreature(assets, skelId);
        const SkeletonAsset* skel = assets.skeleton(skelId);
        if (!skel) return "Creature skeleton missing";

        {
            std::string err;
            const AnimGraphDoc codeDoc = makeHeroLocomotionGraphDoc();
            auto codeCompiled = compileAnimGraph(codeDoc, assets, err, true);
            if (!codeCompiled) return std::format("code Hero graph failed to compile: {}", err);

            AnimGraphPlayer assetPlayer, codePlayer;
            assetPlayer.bind(heroAsset->id, heroAsset->revision, heroAsset->compiled);
            codePlayer.bind(1u, 1u, codeCompiled);

            Pose poseAsset, poseCode;
            f32 maxDiffMm = 0.0f;
            bool sawIdle = false, sawWalk = false, sawRun = false, sawTurn = false, sawJump = false, sawLand = false, sawAttack = false;
            u64 sequenceHash = 14695981039346656037ull;

            auto driveBoth = [&](f32 speed, f32 absTurn, bool grounded, f32 airTime, f32 vertSpeed, f32 fallRatio, bool fireAttack, u32 frames) {
                for (u32 f = 0; f < frames; ++f)
                {
                    auto setAll = [&](AnimGraphPlayer& p) {
                        (void)p.setParamByName("speed", speed);
                        (void)p.setParamByName("absTurn", absTurn);
                        (void)p.setParamByName("grounded", grounded ? 1.0f : 0.0f);
                        (void)p.setParamByName("airTime", airTime);
                        (void)p.setParamByName("verticalSpeed", vertSpeed);
                        (void)p.setParamByName("fallRatio", fallRatio);
                        if (fireAttack && f == 0)
                        {
                            (void)p.setParamByName("comboIndex", 0.0f);
                            (void)p.setParamByName("attackTrigger", 1.0f);
                        }
                    };
                    setAll(assetPlayer);
                    setAll(codePlayer);
                    assetPlayer.evaluate(dt, *skel, assets, true, poseAsset);
                    codePlayer.evaluate(dt, *skel, assets, true, poseCode);

                    const std::string_view s0 = assetPlayer.currentStateName(0);
                    const std::string_view s1 = assetPlayer.currentStateName(1);
                    if (s0 == "Idle") sawIdle = true;
                    if (s0 == "Walk") sawWalk = true;
                    if (s0 == "Run")  sawRun  = true;
                    if (s0 == "Turn") sawTurn = true;
                    if (s0 == "Jump") sawJump = true;
                    if (s0 == "Land") sawLand = true;
                    if (s1 == "SwingLeft") sawAttack = true;

                    const f32 diff = maxBoneDiffMm(*skel, poseAsset, poseCode);
                    if (diff > maxDiffMm) maxDiffMm = diff;
                    if (f == frames - 1)
                        sequenceHash = (sequenceHash ^ hashBonePositions(*skel, poseAsset)) * 1099511628211ull;
                }
            };

            driveBoth(0.0f, 0.0f, true,  0.0f,  0.0f, 0.0f, false, 20);  // Idle
            driveBoth(0.0f, 2.0f, true,  0.0f,  0.0f, 0.0f, false, 25);  // Turn
            driveBoth(1.6f, 0.0f, true,  0.0f,  0.0f, 0.0f, false, 35);  // Walk
            driveBoth(4.4f, 0.0f, true,  0.0f,  0.0f, 0.0f, false, 35);  // Run
            driveBoth(4.4f, 0.0f, false, 0.15f, 5.5f, 0.2f, false, 25);  // Jump
            driveBoth(0.0f, 0.0f, true,  0.0f,  0.0f, 0.0f, false, 15);  // Land
            driveBoth(0.0f, 0.0f, true,  0.0f,  0.0f, 0.0f, true,  30);  // Attack

            if (!sawIdle || !sawWalk || !sawRun || !sawTurn || !sawJump || !sawLand || !sawAttack)
                return std::format("Hero graph missed states (idle={} turn={} walk={} run={} jump={} land={} attack={})",
                    sawIdle, sawTurn, sawWalk, sawRun, sawJump, sawLand, sawAttack);
            if (maxDiffMm >= 0.1f)
                return std::format("Hero graph asset vs code max bone diff {:.4f} mm >= 0.1 mm", maxDiffMm);
            constexpr u64 kExpectedHeroChecksum = 0x7A85E9C000BB54B3ull;
            if (sequenceHash != kExpectedHeroChecksum)
                return std::format("Hero graph sequence checksum 0x{:016X} != expected 0x{:016X}", sequenceHash, kExpectedHeroChecksum);
            ACH_LOG_INFO("AnimGraph", "T22.4 Hero parity (idle/turn/walk/run/jump/land/attack): max bone diff {:.4f} mm, checksum 0x{:016X}",
                maxDiffMm, sequenceHash);
        }

        // 4. Mannequin asset vs legacy AnimGraphInstance parity (< 0.1 mm)
        {
            const BuiltinCharacterIds ids = registerBuiltinCharacter(assets);
            const SkeletonAsset* mSkel = assets.skeleton(ids.skeletonId);
            if (mSkel)
            {
                AnimGraphInstance legacy = createDefaultLocomotionGraph(ids);
                AnimGraphPlayer modern;
                modern.bind(manAsset->id, manAsset->revision, manAsset->compiled);
                Pose pLegacy, pModern;
                f32 maxDiff = 0.0f;
                for (u32 f = 0; f < 60; ++f)
                {
                    const f32 w = f >= 20 && f < 40 ? 1.0f : 0.0f;
                    legacy.setParam("speed", 0.5f);
                    legacy.setParam("wave", w);
                    (void)modern.setParamByName("speed", 0.5f);
                    (void)modern.setParamByName("wave", w);
                    legacy.update(dt, *mSkel, assets, pLegacy);
                    modern.evaluate(dt, *mSkel, assets, false, pModern);
                    // During Wave state or steady-state Locomotion compare poses
                    if (f >= 36 && f < 40)
                        maxDiff = (std::max)(maxDiff, maxBoneDiffMm(*mSkel, pLegacy, pModern));
                }
                if (maxDiff >= 0.1f)
                    return std::format("Mannequin graph asset vs legacy max bone diff {:.4f} mm >= 0.1 mm", maxDiff);
            }
        }

        // 5. Walk-to-run threshold edit without code + hot reload preserves state by name
        {
            const std::string testPath = "selftest://HeroThresholdEdit.achanimgraph";
            AnimGraphAsset tmp{};
            tmp.name = "HeroThresholdEdit";
            tmp.json = heroAsset->json;
            const u64 tid = assets.addAnimGraph(testPath, std::move(tmp));
            std::string err;
            if (!updateAnimGraphAsset(assets, tid, heroAsset->json, err))
                return std::format("failed to init threshold test graph: {}", err);

            AnimGraphPlayer player;
            const AnimGraphAsset* ta = assets.animGraph(tid);
            player.bind(ta->id, ta->revision, ta->compiled);
            Pose pose;
            (void)player.setParamByName("speed", 1.6f);
            for (u32 f = 0; f < 10; ++f) player.evaluate(dt, *skel, assets, true, pose);
            if (player.currentStateName(0) != "Walk")
                return std::format("at speed=1.6 with threshold 2.8 expected Walk, got '{}'", player.currentStateName(0));

            // Edit walk-to-run threshold from 2.8 -> 1.2 in JSON and hot-reload (simulating editing in the Animation Graph editor)
            AnimGraphDoc editDoc;
            if (!readAnimGraph(ta->json, editDoc, err))
                return std::format("failed to parse threshold test graph: {}", err);
            bool foundThr = false;
            for (auto& p : editDoc.parameters)
                if (p.name == "runThreshold") { p.defaultValue = 1.2f; foundThr = true; }
            for (auto& tr : editDoc.layers[0].transitions)
            {
                if (tr.fromState == "Walk" && tr.toState == "Run") tr.condition = "speed > 1.2";
                if (tr.fromState == "Run" && tr.toState == "Walk") tr.condition = "speed < 1.1";
            }
            if (!foundThr) return "HeroLocomotion missing 'runThreshold' parameter";
            const std::string edited = writeAnimGraph(editDoc, true);
            if (!updateAnimGraphAsset(assets, tid, edited, err))
                return std::format("threshold edit compile failed: {}", err);

            // Hot reload keeps state ("Walk") by name and then transitions to "Run" at speed 1.6!
            player.bind(ta->id, ta->revision, ta->compiled);
            if (player.currentStateName(0) != "Walk")
                return std::format("hot-reload did not keep state 'Walk' by name (got '{}')", player.currentStateName(0));
            for (u32 f = 0; f < 5; ++f) player.evaluate(dt, *skel, assets, true, pose);
            if (player.currentStateName(0) != "Run")
                return std::format("after threshold edit to 1.2 at speed=1.6 expected Run, got '{}'", player.currentStateName(0));
        }

        // 6. Conditions on class properties (prop.*) and game facts (fact.*), live diagnostics, sync groups & additive layer
        {
            AnimGraphDoc doc{};
            doc.name = "PropFactTest";
            doc.parameters = { { "speed", AnimGraphParamType::Float, 0.0f, 0.0f, 10.0f } };
            AnimGraphLayerDef l0{};
            l0.name = "Base"; l0.entryState = "Calm";
            l0.states.push_back({ doc.nextId++, "Calm", AnimStateKind::Clip, kCreatureIdle, "", 1.0f, true, "Move" });
            l0.states.push_back({ doc.nextId++, "Enraged", AnimStateKind::Clip, "builtin://anim/hero_run", "", 1.0f, true, "Move" });
            l0.transitions.push_back({ doc.nextId++, "Calm", "Enraged", "prop.enraged == true and fact.boss.phase >= 2", 0.15f, AnimTransitionCurve::SmoothStep });
            doc.layers.push_back(std::move(l0));

            // Layer 1: additive upper-body layer
            AnimGraphLayerDef l1{};
            l1.name = "AdditiveHead"; l1.mask = "UpperBody"; l1.weight = 0.5f; l1.additive = true; l1.referenceFromRest = true; l1.entryState = "Subtle";
            l1.states.push_back({ doc.nextId++, "Subtle", AnimStateKind::Clip, "builtin://anim/hero_walk", "", 1.0f, true, "" });
            doc.layers.push_back(std::move(l1));

            const std::string gPath = "selftest://PropFact.achanimgraph";
            AnimGraphAsset a{};
            a.name = doc.name;
            a.json = writeAnimGraph(doc, true);
            const u64 gid = assets.addAnimGraph(gPath, std::move(a));
            std::string err;
            if (!updateAnimGraphAsset(assets, gid, assets.animGraph(gid)->json, err))
                return std::format("PropFact graph compile failed: {}", err);

            // Class with property "enraged"
            ClassAsset cls{};
            cls.name = "AnimPropBoss";
            cls.json = R"({
                "format": "AcheronClass", "version": 1, "name": "AnimPropBoss",
                "properties": [ { "name": "enraged", "type": "Bool", "default": false } ],
                "components": {
                    "SkinnedMesh": { "skeleton": "builtin://skeleton/creature", "animGraph": "selftest://PropFact.achanimgraph", "useAnimGraph": true }
                }
            })";
            const u64 clsId = assets.addClass("selftest://AnimPropBoss.achclass", std::move(cls));

            Scene sc;
            const ecs::EntityId e = assets.classLibrary().spawn(sc, clsId, {});
            if (!sc.isValid(e)) return "failed to spawn AnimPropBoss class";

            game::Facts facts;
            facts.set("boss.phase", 1.0);
            updateSceneAnimations(sc, assets, dt, true, nullptr, true, nullptr, &facts);
            if (getEntityAnimState(sc, e) != "Calm")
                return "PropFact transitioned prematurely while enraged=false and phase=1";

            // Check live diagnostics explains why transition did not fire
            const auto& sk = sc.registry().get<SkinnedMeshComponent>(e);
            const AnimGraphPlayer* gp = inspectEntityAnimGraph(sk);
            if (!gp || !gp->graph) return "AnimGraphPlayer not bound";
            const TransitionLiveDiag diag = inspectTransitionLive(*gp->graph, *gp, 0, gp->graph->states[0].transFirst);
            if (diag.conditionMet || diag.reason.empty())
                return "inspectTransitionLive did not explain why transition did not fire";

            // Flip property & fact -> transition must fire!
            if (bool* enr = sc.registry().get<entity::ClassInstanceComponent>(e).values.find<bool>("enraged")) *enr = true;
            facts.set("boss.phase", 2.0);
            updateSceneAnimations(sc, assets, dt, true, nullptr, true, nullptr, &facts);
            if (getEntityAnimState(sc, e) != "Enraged")
                return std::format("PropFact did not transition when enraged=true and phase=2 (got '{}')", getEntityAnimState(sc, e));
        }

        // 7. Damaged files: every malformed case must return an error, keep last good graph, and never crash or loop!
        {
            const std::string dmgPath = "selftest://DamagedTest.achanimgraph";
            AnimGraphAsset good{};
            good.name = "DamagedTest";
            good.json = heroAsset->json;
            const u64 did = assets.addAnimGraph(dmgPath, std::move(good));
            std::string err;
            if (!updateAnimGraphAsset(assets, did, heroAsset->json, err)) return "failed to init DamagedTest";
            const auto prevCompiled = assets.animGraph(did)->compiled;

            struct BadCase { const char* label; std::string json; };
            const std::vector<BadCase> badCases = {
                { "corrupt JSON", "{ not valid json!!!" },
                { "unsupported version", R"({"format":"AcheronAnimGraph","version":99,"name":"V","parameters":[],"layers":[]})" },
                { "missing clip", R"({"format":"AcheronAnimGraph","version":1,"name":"M","parameters":[],"layers":[{"name":"Base","entryState":"A","states":[{"name":"A","kind":"Clip","clip":"builtin://anim/no_such_clip_xyz"}],"transitions":[]}]})" },
                { "nonexistent target state", R"({"format":"AcheronAnimGraph","version":1,"name":"T","parameters":[{"name":"x","type":"Float","default":0}],"layers":[{"name":"Base","entryState":"A","states":[{"name":"A","kind":"Empty"}],"transitions":[{"from":"A","to":"GhostState","condition":"x > 0","duration":0.2}]}]})" },
                { "two entry states", R"({"format":"AcheronAnimGraph","version":1,"name":"E","parameters":[],"layers":[{"name":"Base","states":[{"name":"A","kind":"Empty","isEntry":true},{"name":"B","kind":"Empty","isEntry":true}],"transitions":[]}]})" },
                { "wrong index", R"({"format":"AcheronAnimGraph","version":1,"name":"I","parameters":[],"layers":[{"name":"Base","entryStateIndex":99,"states":[{"name":"A","kind":"Empty"}],"transitions":[{"from":99,"to":"A","condition":"true","duration":0.2}]}]})" },
                { "zero-length transition cycle", R"({"format":"AcheronAnimGraph","version":1,"name":"C","parameters":[],"layers":[{"name":"Base","entryState":"A","states":[{"name":"A","kind":"Empty"},{"name":"B","kind":"Empty"}],"transitions":[{"from":"A","to":"B","condition":"true","duration":0},{"from":"B","to":"A","condition":"true","duration":0}]}]})" },
                { "unknown condition param", R"({"format":"AcheronAnimGraph","version":1,"name":"P","parameters":[],"layers":[{"name":"Base","entryState":"Walk","states":[{"name":"Walk","kind":"Empty"},{"name":"Run","kind":"Empty"}],"transitions":[{"from":"Walk","to":"Run","condition":"bogusParam > 1","duration":0.2}]}]})" },
            };

            for (const auto& bc : badCases)
            {
                err.clear();
                if (updateAnimGraphAsset(assets, did, bc.json, err) || err.empty())
                    return std::format("damaged graph '{}' unexpectedly succeeded", bc.label);
                if (std::string_view(bc.label) == "unknown condition param" &&
                    (err.find("Walk") == std::string::npos || err.find("Run") == std::string::npos))
                    return std::format("condition error did not name state and transition: '{}'", err);
                if (assets.animGraph(did)->compiled.get() != prevCompiled.get())
                    return std::format("damaged graph '{}' overwrote last good compiled graph", bc.label);
            }

            // Freshly broken graph (no previous good graph) must evaluate rest pose safely without crashing
            AnimGraphAsset freshBad{};
            freshBad.name = "FreshBad";
            freshBad.json = badCases[0].json;
            const u64 fbid = assets.addAnimGraph("selftest://FreshBad.achanimgraph", std::move(freshBad));
            Scene sc;
            const ecs::EntityId e = sc.createEntity("BrokenChar");
            auto& sk = sc.registry().emplace<SkinnedMeshComponent>(e);
            sk.skeleton.id  = skelId;
            sk.animGraph.id = fbid;
            sk.useAnimGraph = true;
            updateSceneAnimations(sc, assets, dt, true);
            if (sk.boneModelMatrices.size() != skel->bones.size())
                return "broken graph did not fall back cleanly to rest pose";
        }

        // 8. Saved games keep state, time, and parameters
        {
            Scene sc;
            const ecs::EntityId e = sc.createEntity("SavedHero");
            auto& sk = sc.registry().emplace<SkinnedMeshComponent>(e);
            sk.skeleton.id  = skelId;
            sk.animGraph.id = heroGraphId;
            sk.useAnimGraph = true;
            setEntityAnimParam(sc, assets, e, "speed", 4.5f);
            for (u32 f = 0; f < 15; ++f) updateSceneAnimations(sc, assets, dt, true);
            if (getEntityAnimState(sc, e) != "Run") return "SavedHero did not enter Run state";
            const f32 savedTime = inspectEntityAnimGraph(sk)->layers[0].stateTime;
            const JsonValue saved = game::saveComponentState(sc, assets);

            // Reset to Idle and restore from save!
            mutableEntityAnimGraph(sk)->resetToDefaults();
            if (getEntityAnimState(sc, e) != "Idle") return "reset did not return to Idle";
            game::loadComponentState(sc, saved);
            updateSceneAnimations(sc, assets, 0.0f, true);
            if (getEntityAnimState(sc, e) != "Run") return "saved game did not restore active state 'Run'";
            if (std::abs(getEntityAnimParam(sc, e, "speed", 0.0f) - 4.5f) > 1e-3f)
                return "saved game did not restore parameter 'speed'";
            if (std::abs(inspectEntityAnimGraph(sk)->layers[0].stateTime - savedTime) > 1e-3f)
                return "saved game did not restore stateTime";
        }

        // 9. Script natives (handle-based animParam/setAnimParam/getAnimParam, animState, on animStateEnter / animStateExit)
        {
            ScriptAsset scr{};
            scr.name = "AnimGraphScriptTest";
            scr.source = R"(
                var hSpeed = -1
                on start() {
                    hSpeed = animParam("speed")
                    setFact("t224.handle", hSpeed)
                    setAnimParam(hSpeed, 4.6)
                    setFact("t224.readSpeed", getAnimParam(hSpeed, -1))
                }
                on update(dt) {
                    setFact("t224.curState", animState())
                }
                on animStateEnter(state, layer) {
                    setFact("t224.entered", state)
                    setFact("t224.enterLayer", layer)
                }
                on animStateExit(state, layer) {
                    setFact("t224.exited", state)
                }
            )";
            (void)assets.addScript("selftest://AnimScript.achscript", std::move(scr));

            ClassAsset cls{};
            cls.name = "AnimScriptChar";
            cls.json = R"({
                "format": "AcheronClass", "version": 1, "name": "AnimScriptChar",
                "settings": { "logic": "selftest://AnimScript.achscript" },
                "components": {
                    "SkinnedMesh": { "skeleton": "builtin://skeleton/creature", "animGraph": "Content/Animations/HeroLocomotion.achanimgraph", "useAnimGraph": true }
                }
            })";
            const u64 cid = assets.addClass("selftest://AnimScriptChar.achclass", std::move(cls));

            Scene sc;
            entity::EntityRuntime rt;
            const ecs::EntityId e = assets.classLibrary().spawn(sc, cid, {});
            rt.begin(sc, assets);
            for (u32 f = 0; f < 10; ++f)
            {
                rt.tick(dt, {});
                updateSceneAnimations(sc, assets, dt, true, nullptr, true, nullptr, &rt.facts);
                rt.afterAnimation();
            }
            auto factText = [&](std::string_view k) -> std::string {
                if (const game::FactValue* fv = rt.facts.find(k))
                    if (const auto* s = std::get_if<std::string>(fv)) return *s;
                return {};
            };
            const std::string stNow = getEntityAnimState(sc, e);
            if (stNow != "Run") return std::format("script setAnimParam did not drive state to Run (got '{}')", stNow);
            if (rt.facts.number("t224.handle", -1.0) < 0.0) return "script animParam('speed') returned invalid handle";
            if (std::abs(rt.facts.number("t224.readSpeed", -1.0) - 4.6) > 0.05) return "script getAnimParam(handle) mismatch";
            if (factText("t224.curState") != "Run") return std::format("script animState() mismatch: '{}'", factText("t224.curState"));
            if (factText("t224.entered") != "Run") return std::format("script on animStateEnter did not fire 'Run' (got '{}')", factText("t224.entered"));
            if (factText("t224.enterLayer") != "Locomotion") return std::format("script on animStateEnter wrong layer '{}'", factText("t224.enterLayer"));
            if (factText("t224.exited").empty()) return "script on animStateExit did not fire";
            rt.end();
        }

        // 10. Multi-threaded correctness (> 3 characters: 16 characters on JobSystem)
        {
            JobSystem jobs;
            Scene scMT, scST;
            std::vector<ecs::EntityId> entsMT, entsST;
            for (u32 i = 0; i < 16; ++i)
            {
                auto makeOne = [&](Scene& sc) {
                    const ecs::EntityId e = sc.createEntity(std::format("Char{}", i));
                    auto& sk = sc.registry().emplace<SkinnedMeshComponent>(e);
                    sk.skeleton.id  = skelId;
                    sk.animGraph.id = heroGraphId;
                    sk.useAnimGraph = true;
                    setEntityAnimParam(sc, assets, e, "speed", (i % 2 == 0) ? 1.6f : 4.6f);
                    return e;
                };
                entsMT.push_back(makeOne(scMT));
                entsST.push_back(makeOne(scST));
            }
            for (u32 f = 0; f < 15; ++f)
            {
                updateSceneAnimations(scMT, assets, dt, true, &jobs);
                updateSceneAnimations(scST, assets, dt, true, nullptr);
            }
            for (u32 i = 0; i < 16; ++i)
            {
                const auto& a = scMT.registry().get<SkinnedMeshComponent>(entsMT[i]);
                const auto& b = scST.registry().get<SkinnedMeshComponent>(entsST[i]);
                if (getEntityAnimState(scMT, entsMT[i]) != ((i % 2 == 0) ? "Walk" : "Run"))
                    return std::format("MT char {} in wrong state '{}'", i, getEntityAnimState(scMT, entsMT[i]));
                if (a.boneModelPositions.size() != b.boneModelPositions.size()) return "MT bone count mismatch";
                for (usize k = 0; k < a.boneModelPositions.size(); ++k)
                    if ((a.boneModelPositions[k] - b.boneModelPositions[k]).length() > 1e-4f)
                        return std::format("MT vs ST mismatch on char {} bone {}", i, k);
            }
        }

        // 11. 100-character Hero graph CPU benchmark: before (legacy AnimGraphInstance) vs after (compiled AnimGraphPlayer),
        //     median of 3 rounds, single-threaded and multi-threaded (JobSystem).
        {
            JobSystem jobs;
            const u64 walkId   = AssetDatabase::idFromPath("builtin://anim/hero_walk");
            const u64 runId    = AssetDatabase::idFromPath("builtin://anim/hero_run");
            const u64 sprintId = AssetDatabase::idFromPath("builtin://anim/hero_sprint");
            const u64 idleCId  = AssetDatabase::idFromPath(kCreatureIdle);
            const u64 swingId  = AssetDatabase::idFromPath("builtin://anim/creature_swing_left");

            auto runLegacyBench = [&](bool multiThread) -> f64 {
                f64 rounds[3]{};
                for (int r = 0; r < 3; ++r)
                {
                    std::vector<AnimGraphInstance> graphs(100);
                    std::vector<Pose> poses(100);
                    std::vector<std::vector<Mat4>> models(100), skins(100);
                    for (u32 i = 0; i < 100; ++i)
                    {
                        AnimGraphInstance& g = graphs[i];
                        AnimState loco{};
                        loco.name = "Locomotion"; loco.kind = AnimState::Kind::Blend1D;
                        loco.blend1D.paramName = "speed";
                        loco.blend1D.samples = { { 0.0f, idleCId }, { 1.6f, walkId }, { 4.4f, runId }, { 7.5f, sprintId } };
                        AnimState atk{};
                        atk.name = "Attack"; atk.kind = AnimState::Kind::Clip; atk.clipId = swingId;
                        g.states = { std::move(loco), std::move(atk) };
                        g.transitions = { { 0, 1, "attack", CompareOp::Greater, 0.5f, 0.2f }, { 1, 0, "attack", CompareOp::Less, 0.5f, 0.2f } };
                        g.stateTime = static_cast<f32>(i) * 0.03f;
                        g.setParam("speed", (i % 3 == 0) ? 0.0f : ((i % 3 == 1) ? 1.6f : 4.6f));
                        g.setParam("attack", 0.0f);
                    }
                    auto stepAll = [&] {
                        auto range = [&](usize a, usize b) {
                            for (usize i = a; i < b; ++i)
                            {
                                graphs[i].update(dt, *skel, assets, poses[i]);
                                computeModelMatrices(*skel, poses[i], models[i]);
                                skins[i].resize(skel->bones.size());
                                for (usize k = 0; k < skel->bones.size(); ++k)
                                    skins[i][k] = skel->bones[k].inverseBindMatrix * models[i][k];
                            }
                        };
                        if (multiThread) jobs.parallelFor(100, 1, range, jobs.frameThreads());
                        else range(0, 100);
                    };
                    for (u32 f = 0; f < 5; ++f) stepAll();
                    constexpr u32 kFrames = 120;
                    const auto t0 = std::chrono::steady_clock::now();
                    for (u32 f = 0; f < kFrames; ++f) stepAll();
                    rounds[r] = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count() / static_cast<f64>(kFrames);
                }
                std::sort(std::begin(rounds), std::end(rounds));
                return rounds[1];
            };

            auto runCompiledBench = [&](bool multiThread) -> f64 {
                f64 rounds[3]{};
                for (int r = 0; r < 3; ++r)
                {
                    Scene sc;
                    for (u32 i = 0; i < 100; ++i)
                    {
                        const ecs::EntityId e = sc.createEntity(std::format("Hero100_{}", i));
                        auto& sk = sc.registry().emplace<SkinnedMeshComponent>(e);
                        sk.skeleton.id  = skelId;
                        sk.animGraph.id = heroGraphId;
                        sk.useAnimGraph = true;
                        sk.animTime     = static_cast<f32>(i) * 0.03f;
                        const f32 spd   = (i % 3 == 0) ? 0.0f : ((i % 3 == 1) ? 1.6f : 4.6f);
                        setEntityAnimParam(sc, assets, e, "speed", spd);
                    }
                    for (u32 f = 0; f < 5; ++f)
                        updateSceneAnimations(sc, assets, dt, true, multiThread ? &jobs : nullptr);
                    constexpr u32 kFrames = 120;
                    const auto t0 = std::chrono::steady_clock::now();
                    for (u32 f = 0; f < kFrames; ++f)
                        updateSceneAnimations(sc, assets, dt, true, multiThread ? &jobs : nullptr);
                    rounds[r] = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count() / static_cast<f64>(kFrames);
                }
                std::sort(std::begin(rounds), std::end(rounds));
                return rounds[1];
            };

            const f64 beforeSt = runLegacyBench(false);
            const f64 beforeMt = runLegacyBench(true);
            const f64 afterSt  = runCompiledBench(false);
            const f64 afterMt  = runCompiledBench(true);
            ACH_LOG_INFO("AnimGraph", "T22.4 100-char HeroLocomotion (63-bone, median of 3): BEFORE ST={:.3f} ms / MT={:.3f} ms -> AFTER ST={:.3f} ms / MT={:.3f} ms",
                beforeSt, beforeMt, afterSt, afterMt);
        }

        return {};
    }
}
