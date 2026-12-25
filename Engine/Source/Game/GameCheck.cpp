// Self-test of T21.7: facts, differences, files, and a level that is saved in the middle of everything, loaded and goes on.
#include <Acheron/Audio/SpatialAudio.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/JobSystem.h>
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Entity/EntityRuntime.h>
#include <Acheron/Game/GameScreens.h>
#include <Acheron/Game/Texts.h>
#include <Acheron/Game/GameSession.h>
#include <Acheron/Physics/SimPhysics.h>
#include <Acheron/Platform/AppWindow.h>
#include <Acheron/Script/ScriptRuntime.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/Levels.h>
#include <Acheron/World/Scene.h>
#include <chrono>
#include <cmath>
#include <format>
#include <fstream>
#include <random>
#include <thread>

namespace acheron::game
{
    namespace
    {
        using namespace world;

        JsonValue parse(const std::string& text)
        {
            auto j = JsonValue::parse(text);
            return j ? std::move(*j) : JsonValue();
        }
        std::string text(const JsonValue& j) { return json::write(j, false); }

        // Where two texts part; empty when they are the same.
        std::string different(const std::string& now, const std::string& wanted)
        {
            if (now == wanted) return {};
            usize i = 0;
            while (i < now.size() && i < wanted.size() && now[i] == wanted[i]) ++i;
            const usize from = i < 120 ? 0 : i - 120;
            return std::format("; at {}: ...{} instead of ...{}", i, now.substr(from, 240), wanted.substr(from, 240));
        }

        JsonValue withoutIds(const JsonValue& j)
        {
            if (j.isArray()) { JsonValue::Array a; for (const JsonValue& v : j.asArray()) a.push_back(withoutIds(v)); return JsonValue(std::move(a)); }
            if (!j.isObject()) return j;
            JsonValue::Object o;
            for (const auto& [k, v] : j.asObject()) o[k] = k == "entity" ? JsonValue(!v.asString().empty()) : withoutIds(v);
            return JsonValue(std::move(o));
        }

        // ---- differences ----
        JsonValue randomJson(std::mt19937& rng, u32 depth)
        {
            const u32 kind = rng() % (depth > 0 ? 7u : 4u);
            if (kind == 0) return JsonValue(static_cast<f64>(rng() % 10));
            if (kind == 1) return JsonValue(std::format("t{}", rng() % 5));
            if (kind == 2) return JsonValue(rng() % 2 == 0);
            if (kind == 3) return JsonValue();
            if (kind == 4)
            {
                JsonValue::Object o;
                for (u32 i = 0, n = rng() % 5; i < n; ++i) o[std::format("k{}", rng() % 6)] = randomJson(rng, depth - 1);
                return JsonValue(std::move(o));
            }
            JsonValue::Array a;
            for (u32 i = 0, n = rng() % 6; i < n; ++i)
            {
                if (kind == 5) { a.push_back(randomJson(rng, depth - 1)); continue; }
                JsonValue::Object o;  // named elements, now and then two with one name
                o[rng() % 2 ? "uuid" : "id"] = std::format("e{}", rng() % 8);
                o["v"] = randomJson(rng, depth - 1);
                a.emplace_back(std::move(o));
            }
            return JsonValue(std::move(a));
        }

        JsonValue changed(std::mt19937& rng, const JsonValue& j, u32 depth)
        {
            if (rng() % 12 == 0) return randomJson(rng, depth);
            if (j.isObject())
            {
                JsonValue::Object o;
                for (const auto& [k, v] : j.asObject()) if (rng() % 8) o[k] = k == "uuid" || k == "id" ? v : changed(rng, v, depth ? depth - 1 : 0);
                if (rng() % 6 == 0) o[std::format("k{}", rng() % 9)] = randomJson(rng, 1);
                return JsonValue(std::move(o));
            }
            if (j.isArray())
            {
                JsonValue::Array a;
                for (const JsonValue& v : j.asArray()) if (rng() % 8) a.push_back(changed(rng, v, depth ? depth - 1 : 0));
                if (rng() % 5 == 0) std::shuffle(a.begin(), a.end(), rng);
                if (rng() % 5 == 0) { JsonValue::Object o; o["uuid"] = std::format("n{}", rng() % 99); a.insert(a.begin() + static_cast<std::ptrdiff_t>(a.empty() ? 0 : rng() % a.size()), JsonValue(std::move(o))); }
                return JsonValue(std::move(a));
            }
            return j;
        }

        std::string checkDifferences()
        {
            std::mt19937 rng(17);
            for (u32 i = 0; i < 4000; ++i)
            {
                const JsonValue a = randomJson(rng, 4), b = rng() % 4 ? changed(rng, a, 3) : randomJson(rng, 4);
                const std::optional<JsonValue> d = jsonDifference(a, b);
                if (d.has_value() == jsonEqual(a, b)) return std::format("a difference of equal ones, or none of different ones: {} {}", text(a), text(b));
                // Through a file, as it is used.
                if (d && !jsonEqual(jsonApply(a, parse(text(*d))), b)) return std::format("the difference does not lead from {} to {}: {}", text(a), text(b), text(*d));
            }
            // An old save on a newer level: what the player did stays, what the level brings arrives.
            const JsonValue v1 = parse(R"({"entities":[{"uuid":"a","open":false,"x":1},{"uuid":"b","x":2},{"uuid":"c"}]})");
            const JsonValue left = parse(R"({"entities":[{"uuid":"a","open":true,"x":1},{"uuid":"c"},{"uuid":"mine"}]})");
            const JsonValue v2 = parse(R"({"entities":[{"uuid":"new"},{"uuid":"a","open":false,"x":7},{"uuid":"b","x":3}]})");
            const std::string now = text(jsonApply(v2, *jsonDifference(v1, left)));
            const std::string wanted = text(parse(R"({"entities":[{"uuid":"new"},{"uuid":"a","open":true,"x":7},{"uuid":"mine"}]})"));
            return now == wanted ? std::string() : std::format("an old save on a newer level: {}", now);
        }

        std::string checkFacts()
        {
            Facts f;
            std::vector<std::string> told;
            f.declare(parse(R"([{"name":"coins","value":5,"note":"in the purse"},{"name":"quest.bridge.done","value":false},{"name":"hero","value":"Mira"}])"));
            f.changed = [&](const std::string& n, const FactValue& v) { told.push_back(n + "=" + factToString(v)); };
            f.set("coins", 5.0);  // nothing new
            f.add("coins", 3.0);
            f.set("quest.bridge.done", true);
            f.set("temp.near", true);
            f.set("met.smith", std::string("yes"));
            if (told != std::vector<std::string>{ "coins=8", "quest.bridge.done=yes", "temp.near=yes", "met.smith=yes" }) return "who watches facts hears the wrong thing";
            if (f.number("coins") != 8.0 || !f.truthy("quest.bridge.done") || f.number("nobody", -1.0) != -1.0 || f.truthy("nobody")) return "facts by name";
            const std::string saved = text(f.save());
            if (saved != R"({"coins":8,"met.smith":"yes","quest.bridge.done":true})") return std::format("facts are saved as {}", saved);
            Facts g;  // an update of the game: another start value, a new fact
            g.declare(parse(R"([{"name":"coins","value":0},{"name":"hero","value":"Mira the Brave"},{"name":"keys","value":1}])"));
            g.load(parse(saved));
            if (g.number("coins") != 8.0 || g.number("keys") != 1.0 || factToString(*g.find("hero")) != "Mira the Brave" || !g.truthy("quest.bridge.done")) return "facts of an old save";
            g.restart();
            if (g.number("coins") != 0.0 || g.find("met.smith")) return "a new game";
            if (!factMatches("quest.*", "quest.bridge.done") || factMatches("quest.*", "quests") || !factMatches("coins", "coins")) return "patterns of facts";
            return {};
        }

        std::string checkFiles(const std::filesystem::path& folder)
        {
            SaveInfo info, read;
            info.slot = "one"; info.project = "Test"; info.level = "Level \"1\"\n"; info.playTime = 12.5; info.gameVersion = 3; info.savedAt = 1700000000; info.needs = { "Island" };
            std::string error;
            JsonValue body;
            const JsonValue first = parse(R"({"a":1})"), second = parse(R"({"a":2})");
            if (!writeSave(folder, info, first, error) || !readSave(folder, "one", read, &body, error)) return error;
            if (!jsonEqual(body, first) || read.level != info.level || read.playTime != 12.5 || read.gameVersion != 3 || read.savedAt != info.savedAt || read.needs != info.needs || read.fromBackup) return "a save does not come back as it was";
            if (!writeSave(folder, info, second, error)) return error;
            const std::filesystem::path file = folder / "one.achsave";
            {
                std::fstream f(file, std::ios::binary | std::ios::in | std::ios::out);  // one wrong byte near the end
                f.seekp(-2, std::ios::end);
                f.put('9');
            }
            if (!readSave(folder, "one", read, &body, error) || !read.fromBackup || !jsonEqual(body, first)) return "a damaged save does not fall back to the one before it";
            if (!writeSave(folder, info, second, error) || !readSave(folder, "one", read, &body, error) || !jsonEqual(body, second)) return "a damaged save cannot be replaced";
            std::filesystem::resize_file(file, 10);
            if (!readSave(folder, "one", read, &body, error) || !jsonEqual(body, first)) return "a damaged save took the place of the good backup";
            { std::ofstream f(folder / "later.achsave", std::ios::binary); f << "{\"format\":\"AcheronSave\",\"version\":" << kSaveFormat + 1 << "}\n{}"; }
            if (readSave(folder, "later", read, &body, error) || error.find("newer version") == std::string::npos) return "a save of a newer engine is opened";
            if (validSlot("../x") || validSlot("") || validSlot("a b") || !validSlot("slot-1_b") || writeSave(folder, { "a/b" }, first, error)) return "names of saves";
            info.slot = "two"; info.savedAt += 5;
            if (!writeSave(folder, info, first, error)) return error;
            const std::vector<SaveInfo> all = listSaves(folder);
            if (all.size() != 2 || all[0].slot != "two" || all[1].slot != "one") return "the list of saves";
            return eraseSave(folder, "one") && listSaves(folder).size() == 1 ? std::string() : "a save cannot be deleted";
        }

        // Everything a game needs besides pictures.
        struct World
        {
            Scene scene;
            entity::EntityRuntime entities;
            physics::SimPhysics physics;
            script::ScriptRuntime scripts;
            audio::SpatialAudio audio;
            GameSession session;
            platform::InputState input;

            World(content::AssetDatabase& assets, JobSystem& jobs, const std::filesystem::path& folder)
                : session({ scene, assets, entities, physics, scripts, audio, jobs })
            {
                audio.setMuted(true);
                entities.useRates = false;
                session.folder = folder;
            }
            void run(u32 frames, f32 dt = 1.0f / 60.0f)
            {
                static const entity::Viewer kViewer{ {}, { 0, 0, 1 }, -1.0f };
                for (u32 i = 0; i < frames; ++i)
                {
                    (void)session.update(dt, &input);
                    scene.tick(dt);
                    physics.step(scene, dt, &input, { 0, 0, 1 });
                    for (const physics::OverlapEvent& e : physics.overlaps()) entities.overlapped(e.trigger, e.other, e.entered);
                    entities.tick(dt, { &kViewer, 1 }, &input);
                    scene.updateTransforms();
                    input.keyPressed.fill(false);
                }
            }
            bool save(const std::string& slot)
            {
                const u32 before = session.saved();
                session.requestSave(slot, "", ecs::kNullEntity);
                (void)session.update(0.0f, nullptr);
                session.finishSaving();
                return session.saved() == before + 1;
            }
            bool load(const std::string& slot)
            {
                const u32 before = session.loaded();
                session.requestLoad(slot);
                return session.update(0.0f, nullptr).levelOpened && session.loaded() == before + 1;
            }
            [[nodiscard]] std::string logic() const { return text(entities.saveState()); }
            [[nodiscard]] EntityId named(const char* name) const { return scene.findByName(name); }
        };

        constexpr const char* kClock = R"(
var beats = 0
var log = []
var same = nil
var pair = nil
property seconds : Float = 0.25
fn slow(n) { var sum = 0; for (i in n) { wait 0.05; sum += i }; return sum }
on start() {
    same = log
    pair = vec3(1, 2, 3)
    watchFact("quest.*")
    after 1.5 s { add(log, "late"); send self.ring("in time") }
    every 0.2 s { beats += 1; add(log, floor(rand() * 1000)) }
    while (true) { var got = slow(4); add(log, got); wait seconds }
}
on ring(what) { add(same, what); addFact("rings"); setFact("quest.bell", true) }
on factChanged(name, value) { add(log, name) }
)";
    }

    // T25.4: a walk through a world of cells with a tower that is a level of its own, away and back, and from a saved game.
    namespace
    {
        std::string checkPieces(content::AssetDatabase& assets, JobSystem& jobs, const std::filesystem::path& folder, u64 clock, std::string& report)
        {
            constexpr f64 kCell = 32.0;
            const auto thing = [&](Scene& s, const std::string& name, const DVec3& at, const Vec3& scale, bool falls) {
                const EntityId e = s.createEntity(name);
                s.transform(e).position = at;
                s.transform(e).scale    = scale;
                s.registry().emplace<MeshRendererComponent>(e).mesh.id = assets.cube;
                s.registry().emplace<ColliderComponent>(e);
                if (falls) s.registry().emplace<RigidBodyComponent>(e);
                return e; };
            Scene towerScene;
            const EntityId wall = thing(towerScene, "Wall", { 10, 3, 0 }, { 1, 6, 4 }, false), sentry = assets.classLibrary().spawn(towerScene, clock, { 5, 0, 0 });
            towerScene.name(sentry) = "Sentry";
            (void)thing(towerScene, "Loot", { 5, 0.5, 5 }, { 1, 1, 1 }, true);
            const EntityId sky = towerScene.createEntity("Sky");
            towerScene.registry().emplace<EnvironmentComponent>(sky);
            const u64 wallId = towerScene.uuid(wall);
            towerScene.updateTransforms();
            const JsonValue tower(world::cutLevel(towerScene, assets, world::CutFor::Part).document);
            const auto reader = [tower](const std::string& path) { return path == "selftest://Tower" ? std::optional<JsonValue>(tower) : std::nullopt; };

            World w(assets, jobs, folder);
            Scene& s = w.scene;
            w.session.stream().readPiece     = reader;
            w.session.stream().readOnWorkers = true;
            (void)thing(s, "Ground", { 0, -0.5, 0 }, { 4000, 1, 400 }, false);
            WorldCellsComponent& cells = s.registry().emplace<WorldCellsComponent>(s.createEntity("World Cells"));
            cells.cellSize = static_cast<f32>(kCell); cells.distance = 40.0f; cells.farDistance = 200.0f; cells.farSize = 3.0f;
            for (i32 i = 0; i < 30; ++i)
            {
                const DVec3 at{ (i + 0.5) * kCell, 0, 16 };
                (void)thing(s, std::format("Crate {}", i), at + DVec3{ 4, 0.5, 0 }, { 1, 1, 1 }, true);
                (void)thing(s, std::format("Stone {}", i), at + DVec3{ 0, 0.5, 4 }, { 1, 1, 1 }, false);
                (void)thing(s, std::format("House {}", i), at + DVec3{ -8, 2, 8 }, { 5, 4, 5 }, false);
                const EntityId c = assets.classLibrary().spawn(s, clock, at);
                s.name(c) = std::format("Clock {}", i);
                s.registry().emplace<LightComponent>(c);  // without anything to see or touch it would be logic of the whole level
            }
            const auto part = [&](const char* name, const DVec3& at, f32 yaw, PartLoad load) {
                const EntityId e = s.createEntity(name);
                LevelPartComponent& p = s.registry().emplace<LevelPartComponent>(e);
                p.level = "selftest://Tower"; p.load = load; p.distance = 60.0f; p.farDistance = 150.0f;
                s.transform(e).position = at;
                s.transform(e).rotation = Quat::fromEulerDegrees({ 0, yaw, 0 }); };
            part("Tower 1", { 400, 0, -30 }, 90.0f, PartLoad::Near);
            part("Tower 2", { 700, 0, -30 }, 0.0f, PartLoad::Near);
            part("Hidden Tower", { 16, 0, -60 }, 0.0f, PartLoad::Logic);
            s.updateTransforms();
            const std::string levelText = text(JsonValue(s.serializeDocument(&assets.resolver())));
            const u64 tower1 = s.uuid(w.named("Tower 1")), hidden = s.uuid(w.named("Hidden Tower"));

            const auto there = [](World& x, const std::string& name) { return x.scene.isValid(x.scene.findByName(name)); };
            const auto placeOf = [](World& x, const std::string& name) { const EntityId e = x.scene.findByName(name); return x.scene.isValid(e) ? x.scene.transform(e).position : DVec3{ -1e6, 0, 0 }; };
            const auto beats = [](World& x, const std::string& name) -> f64 {
                const EntityId e = x.scene.findByName(name);
                entity::EntityLogic* l = x.scene.isValid(e) ? x.entities.logicOf(e) : nullptr;
                entity::MessageValue v;
                if (!l || !l->read(x.entities.contextOf(e), "beats", v)) return -1.0;
                if (const f32* f = std::get_if<f32>(&v)) return *f;
                if (const i32* i = std::get_if<i32>(&v)) return *i;
                return -2.0; };
            const auto settle = [](World& x) {
                for (u32 i = 0; i < 400; ++i) { x.run(1); if (x.session.stream().idle()) return true; std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
                return false; };
            u32 most = 0;
            const auto walk = [&](World& x, f64 to) {
                for (;;)
                {
                    DVec3& at = *x.session.viewer;
                    const f64 left = to - at.x;
                    at.x += std::clamp(left, -1.0, 1.0);
                    x.run(1);
                    most = (std::max)(most, static_cast<u32>(x.scene.entityCount()));
                    if (std::abs(left) < 1e-6) return settle(x);
                } };

            w.session.viewer = DVec3{ 16, 1, 16 };
            w.session.begin("selftest://World");
            if (!there(w, "Crate 0") || !there(w, "Clock 1") || there(w, "Crate 5") || !there(w, "Ground")) return "the wrong cells are there at the start";
            if (!settle(w)) return "it does not come to rest at the start";
            if (!there(w, "[far] House 5") || there(w, "[far] Stone 5") || there(w, "[far] House 12")) return "what is seen from far away";
            if (there(w, "[far] House 0")) return "the picture of a house that is here";
            if (w.scene.registry().has<ColliderComponent>(w.named("[far] House 5"))) return "a picture that can be touched";

            // The player changes things.
            w.scene.transform(w.named("Crate 0")).position = { 20, 0.5, 18 };
            w.scene.destroyEntity(w.named("Stone 1"));
            w.scene.transform(w.named("Crate 1")).position = { 5.5 * kCell, 0.5, 11 };
            (void)thing(s, "Dropped", { 12, 0.5, 12 }, { 1, 1, 1 }, false);
            w.entities.send(w.named("Clock 0"), w.named("Clock 0"), w.entities.declareMessage("ring"), { std::string("x") });
            w.run(30);
            const f64 heard = beats(w, "Clock 0");
            if (heard < 1.0) return std::format("the clock does not run ({})", heard);
            const DVec3 crate0 = placeOf(w, "Crate 0");

            if (!walk(w, 380.0)) return "it does not come to rest on the way";
            for (const char* name : { "Crate 0", "Clock 0", "Dropped" }) if (there(w, name)) return std::format("'{}' is far away and still here", name);
            if (!there(w, "[far] House 5") || !there(w, "House 10")) return "houses on the way";
            const EntityId wall1 = w.scene.findByUuid(world::uuidInPart(wallId, tower1));
            if (!w.scene.isValid(wall1)) { const auto& st = w.session.stream().stats(); return std::format("the tower is not there ({} of {} pieces)", st.here, st.parts); }
            // A quarter turn: what lay 10 m along x lies along z now.
            const DVec3 wallAt = w.scene.transform(wall1).position;
            if ((wallAt - DVec3{ 400, 3, -40 }).length() > 0.01) return std::format("the wall of the tower is at {:.2f} {:.2f} {:.2f}", wallAt.x, wallAt.y, wallAt.z);
            if (there(w, "Sky")) return "the tower brought its sky";
            if (!there(w, "Sentry") || beats(w, "Sentry") < 0.0) return "nobody runs in the tower";
            if (!w.scene.registry().get<LevelPartComponent>(w.named("Tower 1")).here) return "the tower does not know that it is here";

            if (!walk(w, 900.0)) return "it does not come to rest at the end";
            if (w.scene.isValid(w.scene.findByUuid(world::uuidInPart(wallId, tower1)))) return "the tower is still here";
            if (!w.save("pieces")) return "it is not saved";
            const u32 mostGoing = most;

            const auto asLeft = [&](World& x) -> std::string {
                if (!walk(x, 5.5 * kCell)) return "it does not come to rest on the way back";
                if (const DVec3 at = placeOf(x, "Crate 1"); std::abs(at.x - 5.5 * kCell) > 0.3 || std::abs(at.y - 0.5) > 0.05) return std::format("the crate that was carried away is at {:.2f} {:.2f} {:.2f}", at.x, at.y, at.z);
                if (!walk(x, 16.0)) return "it does not come to rest at home";
                if (const DVec3 at = placeOf(x, "Crate 0"); (at - crate0).length() > 0.02) return std::format("the moved crate is at {:.2f} {:.2f} {:.2f}", at.x, at.y, at.z);
                if (there(x, "Stone 1") || !there(x, "Stone 0")) return "what was destroyed is there again";
                if (there(x, "Crate 1")) return "a crate is in two cells";
                if (!there(x, "Dropped")) return "what was dropped is gone";
                if (const f64 b = beats(x, "Clock 0"); b < heard) return std::format("the clock began again ({} beats after {})", b, heard);
                if (there(x, "[far] House 0")) return "a picture stays when the house is back";
                return {}; };
            if (const std::string e = asLeft(w); !e.empty()) return "on the way back: " + e;

            // By logic
            w.scene.registry().get<LevelPartComponent>(w.named("Hidden Tower")).wanted = true;
            if (!settle(w) || !w.scene.isValid(w.scene.findByUuid(world::uuidInPart(wallId, hidden)))) return "a part that the logic asks for";
            const f64 sentry1 = beats(w, "Sentry");
            w.run(30);
            w.scene.registry().get<LevelPartComponent>(w.named("Hidden Tower")).wanted = false;
            if (!settle(w) || there(w, "Sentry")) return "a part that the logic sends away";
            w.scene.registry().get<LevelPartComponent>(w.named("Hidden Tower")).wanted = true;
            if (!settle(w) || beats(w, "Sentry") <= sentry1) return "a part forgets how it was left";
            // Jumping: the ground below is there in the same frame.
            const u32 before = w.session.stream().stats().atOnce;
            w.session.viewer = DVec3{ 20.5 * kCell, 1, 16 };
            w.run(1);
            if (!there(w, "Crate 20") || w.session.stream().stats().atOnce == before) return "after a jump the cell is not there";

            // Another run of the program
            World v(assets, jobs, folder);
            v.session.stream().readPiece     = reader;
            v.session.stream().readOnWorkers = true;
            v.session.readLevel = [levelText](const std::string& path) -> std::optional<JsonValue> { return path == "selftest://World" ? std::optional<JsonValue>(parse(levelText)) : std::nullopt; };
            v.session.viewer = DVec3{ 900, 1, 16 };
            v.session.begin("selftest://Empty");
            if (!v.load("pieces")) return "the save does not load";
            v.session.viewer = DVec3{ 900, 1, 16 };  // no camera and no player in this level
            if (!settle(v) || there(v, "Crate 0") || !there(v, "Crate 27")) return "a loaded game has the wrong cells";
            if (const std::string e = asLeft(v); !e.empty()) return "from the save: " + e;
            report += std::format("; pieces: at most {} of {} entities, {:.2f} ms of a frame", mostGoing, 30 * 4 + 40, w.session.stream().stats().mostMs);
            return {};
        }
    }

    // T24.4: the HUD, the menu with what it changes, and interfaces a script opens.
    namespace
    {
        std::string checkScreens(content::AssetDatabase& assets, JobSystem& jobs, const std::filesystem::path& folder, u64 shop)
        {
            World w(assets, jobs, folder);
            GameScreens& ui = w.session.ui();
            render::RenderSettings graphics;
            bool vsync = false;
            ui.setUpload([](ui::Font& f) { f.textureSrv = ui::kFontTexture | 1u; });
            ui.graphics = &graphics;
            ui.vsync = &vsync;
            ui.settingsFile = folder / "settings.json";
            ui.loadControls();
            w.input.map = &w.session.controls;
            const auto frame = [&](u32 n = 1) {
                for (u32 i = 0; i < n; ++i)
                {
                    GameScreens::Frame f;
                    f.input = &w.input;
                    f.dt = 1.0f / 60.0f;
                    ui.update(f);
                    w.input.keyPressed.fill(false);
                    w.input.pad.pressed = 0;
                }
            };
            const auto press = [&](int key) { w.input.keyDown[static_cast<u8>(key)] = w.input.keyPressed[static_cast<u8>(key)] = true; frame(); };
            const auto release = [&](int key) { w.input.keyDown[static_cast<u8>(key)] = false; frame(); };
            const auto tap = [&](int key) { press(key); release(key); };

            const EntityId player = assets.classLibrary().spawn(w.scene, shop, {});
            w.scene.registry().get<NameComponent>(player).name = "Keeper";
            w.session.begin("selftest://Shop.achscene");
            if (!ui.screens.find("Hud") || ui.takesInput() || ui.pausesGame()) return "the HUD is not open, or it holds the game";

            // ---- the menu ----
            frame(3);
            press(VK_ESCAPE);
            if (!ui.takesInput() || !ui.pausesGame() || !ui.showsMouse()) return "Esc does not open the menu";
            w.input.keyPressed[VK_ESCAPE] = true;  // still held: Windows sends it again
            frame(30);
            if (!ui.takesInput()) return "Esc closes the menu it has just opened";
            release(VK_ESCAPE);
            press(VK_ESCAPE);
            for (u32 i = 0; i < 30; ++i) { w.input.keyPressed[VK_ESCAPE] = true; frame(); }
            release(VK_ESCAPE);
            if (ui.takesInput()) return "Esc does not close the menu, or opens it again while it is held";

            // ---- settings ----
            const auto choose = [&](const std::string& action) {  // a button over the menu
                achui::Runtime* r = ui.screens.openText("selftest://Choose.achui", std::format(R"({{"format":"AcheronInterface","takesInput":true,"root":{{"type":"button","id":1,"label":"Do","size":[100,40],"events":{{"clicked":"{}"}}}}}})", action));
                if (!r) return;
                frame();
                r->focus(1);
                tap(VK_RETURN);
                (void)ui.screens.close("selftest://Choose.achui");
                frame();
            };
            ui.openMenu(1);
            frame(2);
            const achui::Runtime* menu = ui.screens.find("GameMenu");
            if (!menu || ui.settings.number("renderScale") != std::round(graphics.renderScale * 100.0f)) return "the menu does not show the settings";
            choose("set:setting.quality=0");
            if (render::activeQualityPreset(graphics) != render::QualityPreset::Low || ui.preset != render::QualityPreset::Low || !ui.takeGraphicsChange() || ui.takeGraphicsChange()) return "the quality of the menu is not taken";
            graphics.renderScale = 0.7f;
            frame();
            if (ui.settings.number("renderScale") != 70.0) return "the menu does not follow the program";
            const bool clouds = !graphics.volumetricClouds;
            choose("set:setting.renderScale=85;toggle:setting.clouds;set:setting.vsync=true;set:setting.fpsLimit=2");
            if (std::abs(graphics.renderScale - 0.85f) > 1e-4f || graphics.volumetricClouds != clouds || !vsync || graphics.fpsLimit != 60.0f) return "a setting of the menu is not taken";
            if (ui.settings.number("quality") != 0.0 && ui.settings.number("quality") != static_cast<f64>(render::kQualityPresets)) return "the quality after single switches";
            render::RenderSettings again;
            bool sync = false;
            std::optional<render::QualityPreset> preset;
            if (!GameScreens::loadSettings(ui.settingsFile, again, sync, preset)) return "the settings are not kept";
            if (preset != render::QualityPreset::Low || !sync || again.volumetricClouds != clouds || again.fpsLimit != 60.0f || std::abs(again.renderScale - 0.85f) > 1e-4f) return "the settings come back as others";
            // T25.10: what has to do with the player, not with the picture
            choose("set:setting.brightness=120;set:setting.colorVision=2;set:setting.textSize=130;set:setting.volume.Music=40;set:setting.cameraShake=0;set:setting.vibration=30;set:setting.subtitleSize=150");
            if (std::abs(graphics.brightness - 1.2f) > 1e-3f || graphics.colorVision != 2 || std::abs(ui.options.textScale - 1.3f) > 1e-3f || std::abs(ui.options.volumes["Music"] - 0.4f) > 1e-3f || ui.options.shake != 0.0f || std::abs(ui.options.vibration - 0.3f) > 1e-3f || std::abs(ui.options.subtitleScale - 1.5f) > 1e-3f) return "a choice of the player is not taken";
            if (graphics.playerDisplay() == 0 || render::RenderSettings{}.playerDisplay() != 0) return "the finished picture is not changed, or without being asked";
            PlayerOptions kept;
            if (!GameScreens::loadSettings(ui.settingsFile, again, sync, preset, &kept) || json::write(kept.toJson(), false) != json::write(ui.options.toJson(), false) || again.colorVision != 2 || std::abs(again.brightness - 1.2f) > 1e-3f) return "the player's choices are not kept";
            {
                Texts& t = texts();
                const Texts before = t;
                t.set({ "en", "English", {} }, { Language{ "de", "Deutsch", { { "Menu", "Speisekarte" }, { "Hello. | [Rain]", "Hallo. | [Regen]" } } } });
                choose("set:setting.language=1");
                const bool other = t.code() == "de" && ui.options.language == "de";
                ui.subtitle("Hello. | [Rain]", 4.0f, "Alda");
                frame();
                const achui::Runtime* lines = ui.screens.find("Subtitles");
                const std::string first = lines ? lines->valueText(5, 0) : std::string();
                f32 waited = 0.0f;
                for (; ui.screens.find("Subtitles") && waited < 12.0f; waited += 1.0f / 60.0f) { ui.closeMenu(); frame(); }
                const bool gone = !ui.screens.find("Subtitles");
                ui.openMenu(1);
                frame(2);
                choose("set:setting.language=0");
                const bool back = t.code() == "en";
                t = before;
                ui.options.language = "-";
                if (!other || !back) return "the language cannot be chosen in the menu";
                if (first != "Alda: Hallo.") return "a subtitle shows '" + first + "'";
                if (!gone) return "a subtitle stays";
            }
            choose("set:setting.brightness=100;set:setting.colorVision=0;set:setting.textSize=100;set:setting.cameraShake=100");
            { std::ofstream f(ui.settingsFile, std::ios::binary | std::ios::trunc); f << "{\"preset\":"; }
            if (GameScreens::loadSettings(ui.settingsFile, again, sync, preset)) return "a damaged file of settings is read";

            // ---- keys ----
            ui.act("rebind:Jump 0 key");
            if (!ui.waitsForKey()) return "a key cannot be changed";
            w.input.mouseDown[0] = true;  // the click that asked for it
            frame();
            w.input.mouseDown[0] = false;
            frame();
            tap(VK_ESCAPE);
            if (ui.waitsForKey() || !ui.takesInput() || w.session.controls.find("Jump")->keys[0] != w.session.project.input.find("Jump")->keys[0]) return "Esc while a key is chosen";
            ui.act("rebind:Jump 0 key");
            frame(2);
            tap('E');
            const std::vector<std::string>& keys = w.session.controls.find("Jump")->keys[0];
            if (ui.waitsForKey() || keys.empty() || keys.front() != "E" || !std::any_of(keys.begin(), keys.end(), platform::isPadKey)) return "the new key, or the gamepad's button is lost with it";
            if (const FactValue* note = ui.settings.find("note"); !note || factToString(*note).find("E also does") == std::string::npos) return "no word that the key does something else too: " + (note ? factToString(*note) : std::string());
            const auto was = w.session.controls;
            w.session.controls = {};
            ui.loadControls();
            if (w.session.controls.find("Jump")->keys != was.find("Jump")->keys) return "the keys are not kept";
            ui.act("standardKeys");
            if (w.session.controls.find("Jump")->keys != w.session.project.input.find("Jump")->keys) return "the standard keys do not come back";

            // ---- what the logic opens, a list, a message with a value ----
            ui.closeMenu();
            frame(30);
            if (ui.takesInput() || ui.screens.find("GameMenu")) return "the menu does not end";
            w.run(3);
            frame(2);
            const achui::Runtime* open = ui.screens.find("selftest://Shop.achui");
            if (!open || !w.session.isScreenOpen("selftest://Shop.achui")) return "showUi";
            if (open->valueText(2) != "Welcome 3" || open->valueText(4, 1) != "Bow 20" || open->placedOf(4, 2)) return "setUiValue or setUiList: '" + open->valueText(2) + "', '" + open->valueText(4, 1) + "'";
            ui.act("message:Keeper.sold(7)");
            ui.act("message:Keeper.sold");
            ui.act("message:Nobody.sold(1)");
            ui.act("nonsense");
            w.run(3);
            if (w.entities.facts.number("temp.sold") != 7.0 || w.entities.facts.number("temp.asked") != 1.0) return "a message of an interface does not arrive";

            // ---- without a menu ----
            w.session.project.menu = "selftest://None.achui";
            tap(VK_ESCAPE);
            if (!ui.takesInput() || !ui.screens.find("selftest://None.achui") || !ui.screens.find("selftest://None.achui")->placedOf(5)) return "a game without a menu cannot be left";
            w.session.end();
            return ui.screens.size() == 0 && !ui.takesInput() ? std::string() : "interfaces stay open after the game";
        }
    }

    std::string checkGame(content::AssetDatabase& assets, JobSystem& jobs, std::string& report)
    {
        if (std::string e = platform::checkInputMap(); !e.empty()) return "Input actions: " + e;
        if (std::string e = checkFacts(); !e.empty()) return "Facts: " + e;
        if (std::string e = checkDifferences(); !e.empty()) return "Differences: " + e;
        std::error_code ec;
        const std::filesystem::path folder = std::filesystem::temp_directory_path(ec) / std::format("AcheronSaveCheck{}", GetCurrentProcessId());
        struct Tidy { const std::filesystem::path& f; ~Tidy() { std::error_code e; std::filesystem::remove_all(f, e); } } tidy{ folder };
        if (std::string e = checkFiles(folder); !e.empty()) return "Files: " + e;

        const auto addScript = [&](const std::string& path, const std::string& source) { content::ScriptAsset s{}; s.name = path; s.source = source; (void)assets.addScript(path, std::move(s)); };
        const auto addClass = [&](const std::string& name) {
            content::ClassAsset c{};
            c.name = name;
            c.json = std::format(R"({{ "format": "AcheronClass", "version": 1, "name": "{}", "settings": {{ "logic": "selftest://{}.achscript" }} }})", name, name);
            return assets.addClass("selftest://" + name, std::move(c)); };
        addScript("selftest://Clock.achscript", kClock);
        addScript("selftest://Shop.achscript", R"(
on start() {
    showUi("selftest://Shop.achui")
    setUiValue("selftest://Shop.achui", "coins", 3)
    setUiList("wares", ["name", "price"], [["Sword", 10], ["Bow", 20]])
}
on sold(count) { if (count == nil) { setFact("temp.asked", 1) } else { setFact("temp.sold", count) } }
)");
        addScript("selftest://Shop.achui", R"({ "format": "AcheronInterface", "version": 1, "root": { "type": "column", "id": 1, "children": [
            { "type": "text", "id": 2, "bindings": { "text": "= \"Welcome \" + param.coins" } },
            { "type": "list", "id": 3, "list": "wares", "size": [300, 200], "children": [ { "type": "text", "id": 4, "bindings": { "text": "= row.name + \" \" + row.price" } } ] } ] } })");
        const u64 clock = addClass("Clock");
        const auto classOf = [&](const char* name) { return assets.resolve(std::format("Content/Classes/Library/{}.achclass", name), reflect::AssetKind::Class); };
        const u64 door = classOf("Door"), spawner = classOf("Spawner"), duelist = classOf("Duelist"), debris = classOf("Debris");
        if (!clock || !door || !spawner || !duelist || !debris) return "a class of the library is missing";

        std::string pieces;
        if (std::string e = checkPieces(assets, jobs, folder, clock, pieces); !e.empty()) return "Levels in pieces (T25.4): " + e;
        if (std::string e = checkScreens(assets, jobs, folder, addClass("Shop")); !e.empty()) return "Interfaces of a game (T24.4): " + e;

        // ---- one level with everything in motion ----
        World a(assets, jobs, folder);
        entity::ClassLibrary& lib = assets.classLibrary();
        const auto place = [&](World& w, u64 cls, const char* name, const DVec3& at) {
            const EntityId e = lib.spawn(w.scene, cls, at);
            w.scene.registry().get<NameComponent>(e).name = name;
            return e; };
        const EntityId floor = a.scene.createEntity("Floor");
        a.scene.transform(floor).position = { 0, -0.5, 0 };
        a.scene.registry().emplace<ColliderComponent>(floor).halfExtents = { 50.0f, 0.5f, 50.0f };
        const EntityId crate = a.scene.createEntity("Crate");
        a.scene.transform(crate).position = { 5, 6, 0 };
        a.scene.registry().emplace<ColliderComponent>(crate);
        a.scene.registry().emplace<RigidBodyComponent>(crate);
        const EntityId gate = a.scene.createEntity("Gate");  // T25.1: a joint remembers where it is held
        a.scene.transform(gate).position = { -8, 2, 0 };
        a.scene.registry().emplace<ColliderComponent>(gate).halfExtents = { 0.5f, 1.0f, 0.05f };
        a.scene.registry().emplace<RigidBodyComponent>(gate).angularVelocity = { 0, 2.5f, 0 };
        {
            JointComponent& hinge = a.scene.registry().emplace<JointComponent>(gate);
            hinge.anchor  = { -0.5f, 0, 0 };
            hinge.limited = true;
            hinge.low     = -40.0f;
            hinge.high    = 40.0f;
        }
        const u64 carClass = assets.resolve("Content/Classes/Library/Car.achclass", reflect::AssetKind::Class), playerClass = assets.resolve("Content/Classes/Library/Player.achclass", reflect::AssetKind::Class);
        const bool drives = lib.find(carClass) && lib.find(playerClass);
        if (drives)  // T25.2: a car in a curve, somebody inside
        {
            VehicleComponent& v = a.scene.registry().get<VehicleComponent>(place(a, carClass, "Car", { 0, 0.02, -32 }));
            v.throttle = 0.4f;
            v.steer    = 0.8f;
            a.scene.registry().get<CharacterControllerComponent>(place(a, playerClass, "Driver", { -2, 0.02, -32 })).enablePlayerInput = false;  // the levers stay
        }
        const EntityId buoy = a.scene.createEntity("Buoy");
        a.scene.transform(buoy).position = { 0, 3, -10 };
        a.scene.registry().emplace<OscillatorComponent>(buoy);
        (void)place(a, clock, "Clock", { 0, 0, 0 });
        (void)place(a, door, "Door", { 0, 0, 10 });
        const EntityId maker = place(a, spawner, "Spawner", { -20, 0, 0 });
        if (auto* what = a.scene.registry().get<entity::ClassInstanceComponent>(maker).values.find<reflect::AssetRef>("what")) what->id = debris;
        (void)place(a, duelist, "Fighter", { 20, 0, 0 });
        a.session.project.facts = parse(R"([{"name":"rings","value":0}])");
        a.scene.updateTransforms();
        a.session.begin("selftest://Level");
        const JsonValue madeLevel = JsonValue(a.scene.serializeDocument(&assets.resolver()));
        a.run(3);
        if (drives) a.entities.send(a.named("Driver"), a.named("Car"), a.entities.declareMessage("interact"), { reflect::EntityRef{ a.scene.uuid(a.named("Driver")) } });
        a.entities.send(a.named("Door"), a.named("Door"), a.entities.declareMessage("interact"), { reflect::EntityRef{ a.scene.uuid(a.named("Clock")) } });
        a.entities.send(a.named("Clock"), a.named("Clock"), a.entities.declareMessage("ring"), { std::string("by hand") }, 1.0f);
        const auto attributesOf = [](World& w) -> AttributesComponent& { return w.scene.registry().get<AttributesComponent>(w.named("Fighter")); };
        (void)world::changeAttribute(attributesOf(a), "health", -20.0f);
        a.run(37);  // the door swings, the crate falls, three handlers wait

        const auto angleOf = [&](World& w) { for (const EntityId c : w.scene.childrenOf(w.named("Door"))) return w.scene.transform(c).rotation.y; return 0.0f; };
        const f32 halfOpen = angleOf(a);
        if (std::abs(halfOpen) < 0.05f || std::abs(halfOpen) > 0.69f) return std::format("the door should be half open ({})", halfOpen);
        const usize before = a.scene.entityCount();
        const DVec3 fell = a.scene.transform(crate).position;
        if (!a.save("middle")) return "the level is not saved";
        a.run(1, 0.0f);  // loading happens within a frame; one in which no time passes is enough to look at it
        const std::string logicThen = a.logic();
        a.run(80);

        // ---- another run of the program loads it ----
        World b(assets, jobs, folder);
        const auto levelIs = [&](JsonValue level) { b.session.readLevel = [level](const std::string& path) -> std::optional<JsonValue> { return path == "selftest://Level" ? std::optional<JsonValue>(level) : std::nullopt; }; };
        levelIs(madeLevel);
        b.session.project.facts = a.session.project.facts;
        b.session.begin("selftest://Empty");
        if (!b.load("middle")) return "the save does not load";
        if (b.scene.entityCount() != before) return std::format("{} entities were saved and {} came back", before, b.scene.entityCount());
        if (const DVec3 at = b.scene.transform(b.named("Crate")).position; std::abs(at.y - fell.y) > 1e-6) return "the crate is somewhere else";
        if (std::abs(angleOf(b) - halfOpen) > 1e-6f) return "the door is not half open";
        b.run(1, 0.0f);
        if (const std::string d = different(b.logic(), logicThen); !d.empty()) return "the logic is not what was saved" + d;
        b.run(80);
        // Both have run the same 80 frames: whoever waited has gone on at the same moment with the same values.
        const JsonValue ja = a.entities.saveState(), jb = b.entities.saveState();
        for (const char* name : { "Clock", "Door", "Spawner" })
        {
            const std::string id = reflect::uuidText(a.scene.uuid(a.named(name)));
            // New entities get another number in each run.
            if (!jsonEqual(withoutIds(ja["entities"][id]), withoutIds(jb["entities"][id]))) return std::format("'{}' went on differently: {} instead of {}", name, text(jb["entities"][id]), text(ja["entities"][id]));
        }
        if (a.entities.facts.number("rings") != 2.0 || b.entities.facts.number("rings") != 2.0 || !b.entities.facts.truthy("quest.bell")) return std::format("facts after the save: {} and {}", a.entities.facts.number("rings"), b.entities.facts.number("rings"));
        if (std::abs(angleOf(b) - angleOf(a)) > 1e-6f) return "the door went on differently";
        if (const f64 away = (a.scene.transform(a.named("Crate")).position - b.scene.transform(b.named("Crate")).position).length(); away > 0.02) return std::format("the crate landed {:.3f} m away", away);
        {
            if (drives)
            {
                const EntityId ca = a.named("Car"), cb = b.named("Car");
                const VehicleComponent &va = a.scene.registry().get<VehicleComponent>(ca), &vb = b.scene.registry().get<VehicleComponent>(cb);
                const f64 apart = (a.scene.transform(ca).position - b.scene.transform(cb).position).length();
                f32 turned = 0.0f;
                for (const EntityId w : b.scene.childrenOf(cb)) if (const auto* c = b.scene.registry().tryGet<WheelComponent>(w)) turned += static_cast<f32>(std::abs(b.scene.transform(w).position.y - 0.34)) + (c->grounded ? 0.0f : 1.0f);
                if (va.speed < 2.0f || std::abs(va.speed - vb.speed) > 0.05f || apart > 0.05 || va.gear != vb.gear || turned > 0.4f) return std::format("the car drives {:.2f} and {:.2f} m/s, {:.3f} m apart, gears {} and {}, wheels off by {:.2f}", va.speed, vb.speed, apart, va.gear, vb.gear, turned);
                const auto sits = [](World& w) { const EntityId d = w.named("Driver"); return w.scene.registry().get<CharacterControllerComponent>(d).seated && w.scene.isAncestor(w.named("Car"), d); };
                if (!sits(a) || !sits(b)) return std::format("the driver sits {} and {}", sits(a), sits(b));
            }
            const f32 pa = a.scene.registry().get<JointComponent>(a.named("Gate")).position, pb = b.scene.registry().get<JointComponent>(b.named("Gate")).position;
            const f64 away = (a.scene.transform(a.named("Gate")).position - b.scene.transform(b.named("Gate")).position).length();
            if (std::abs(pa) < 5.0f || std::abs(pa) > 42.0f || std::abs(pa - pb) > 0.5f || away > 0.02) return std::format("the gate stands at {:.2f} and {:.2f} degrees, {:.3f} m apart", pa, pb, away);
        }
        if (const f64 away = std::abs(a.scene.transform(a.named("Buoy")).position.y - b.scene.transform(b.named("Buoy")).position.y); away > 1e-4) return std::format("what swings is {:.3f} m off", away);
        const auto health = [&](World& w) { return world::attributeValue(attributesOf(w), "health"); };
        if (std::abs(health(a) - health(b)) > 1e-3f || health(b) < 1.0f || health(b) > 90.0f) return std::format("the fighter's health: {} and {}", health(a), health(b));

        // ---- levels: left and visited again, begun again, the quick keys ----
        b.session.requestLevel("selftest://Nowhere");
        if (b.session.update(0.0f, nullptr).levelOpened || b.session.level() != "selftest://Level") return "a level that does not exist";
        b.entities.facts.set("kept", true);
        b.run(1, 0.0f);
        const std::string leftAs = b.logic();
        b.session.requestLevel("selftest://Empty");
        if (!b.session.update(0.0f, nullptr).levelOpened || b.scene.entityCount() != 0 || !b.entities.facts.truthy("kept")) return "facts do not come along into another level";
        if (!b.save("away")) return "saving in the second level";
        b.session.requestLevel("selftest://Level");
        if (!b.session.update(0.0f, nullptr).levelOpened) return "the way back";
        b.run(1, 0.0f);
        if (const std::string d = different(b.logic(), leftAs); !d.empty()) return "a level is not as it was left" + d;
        b.session.requestRestart();
        if (!b.session.update(0.0f, nullptr).levelOpened || std::abs(angleOf(b)) > 1e-6f || !b.entities.facts.truthy("kept")) return "a level that begins again";
        b.input.keyPressed[VK_F9] = true;  // there is no quick save: nothing happens
        b.run(1);
        if (b.session.loaded() != 1) return "a quick load without a save";
        b.input.keyPressed[VK_F5] = true;
        b.run(1);
        b.session.finishSaving();
        if (!b.session.hasSave("quick")) return "the quick key";
        if (!b.load("away") || b.session.level() != "selftest://Empty") return "a save of the second level";
        b.session.requestLevel("selftest://Level");
        if (!b.session.update(0.0f, nullptr).levelOpened) return "the first level from a save of the second";
        b.run(1, 0.0f);
        if (const std::string d = different(b.logic(), leftAs); !d.empty()) return "a save forgets how another level was left" + d;

        // ---- an old save opens in a newer version of the game: another script, another level ----
        std::string newer = kClock;
        newer.replace(newer.find("every 0.2 s"), 11, "every 0.4 s");
        newer += "var fresh = 7\non interrupted() { add(log, \"again\"); setFact(\"clock.interrupted\", beats) }\n";
        addScript("selftest://Clock.achscript", newer);
        lib.forgetLogic("selftest://Clock.achscript");
        JsonValue::Object changedLevel = madeLevel.asObject();
        JsonValue::Array list = changedLevel["entities"].asArray();
        std::erase_if(list, [](const JsonValue& e) { return e["name"].asString() == "Spawner"; });
        {
            JsonValue::Object more;
            more["name"] = "Added Later"; more["uuid"] = "00000000000f00d1";
            list.insert(list.begin(), JsonValue(std::move(more)));
        }
        changedLevel["entities"] = JsonValue(std::move(list));
        World c(assets, jobs, folder);
        c.session.readLevel = [&](const std::string&) { return std::optional<JsonValue>(JsonValue(changedLevel)); };
        c.session.begin("selftest://Empty");
        if (!c.load("middle")) return "an old save does not load in a newer version";
        if (c.named("Added Later") == ecs::kNullEntity || c.named("Spawner") != ecs::kNullEntity) return "an old save hides what is new in the level";
        c.run(2);
        if (c.entities.facts.number("clock.interrupted", -1.0) < 1.0) return "a script that lost its waits is not told so, or lost its variables too";
        c.run(80);
        if (std::abs(angleOf(c) - angleOf(a)) > 1e-6f) return "an old save: the door does not go on";

        // ---- the rules of a level: the player comes, reaches a checkpoint, dies, comes back ----
        {
            const u64 mode = classOf("GameMode"), start = classOf("PlayerStart"), checkpoint = classOf("Checkpoint"), hero = classOf("PlayerFighter");
            if (!mode || !start || !checkpoint || !hero) return "a class of the game mode is missing";
            World g(assets, jobs, folder);
            const EntityId ground = g.scene.createEntity("Floor");
            g.scene.transform(ground).position = { 0, -0.5, 0 };
            g.scene.registry().emplace<ColliderComponent>(ground).halfExtents = { 50.0f, 0.5f, 50.0f };
            (void)place(g, start, "Start", { 4, 0.1, 0 });
            (void)place(g, checkpoint, "Checkpoint", { 4, 0, 20 });
            const EntityId rules = place(g, mode, "Rules", {});
            reflect::DynamicObject& settings = g.scene.registry().get<entity::ClassInstanceComponent>(rules).values;
            if (auto* p = settings.find<reflect::AssetRef>("playerClass")) p->id = hero;
            if (auto* p = settings.find<f32>("respawnDelay")) *p = 0.5f;
            g.scene.updateTransforms();
            g.session.begin("selftest://Rules");
            g.run(10);
            const auto player = [&]() { EntityId found = ecs::kNullEntity; g.scene.registry().each<CharacterControllerComponent>([&](EntityId e, const CharacterControllerComponent& c) { if (c.enablePlayerInput) found = e; }); return found; };
            EntityId p = player();
            if (!g.scene.isValid(p)) return "the game mode brings no player in";
            if (const DVec3 at = g.scene.transform(p).position; std::abs(at.x - 4.0) > 0.5 || std::abs(at.z) > 0.5) return "the player does not begin at the start";
            if (g.session.hasSave("auto")) return "saved before a checkpoint";
            g.scene.transform(p).position = { 4, 0.1, 20 };
            g.run(5);
            g.session.finishSaving();
            if (!g.session.hasSave("auto")) return "nothing is saved at a checkpoint";
            g.scene.transform(p).position = { -20, 0.1, -20 };
            g.run(5);
            g.entities.send(p, p, g.entities.declareMessage("hit"), {});  // nobody hears this one; it must not hurt
            (void)world::changeAttribute(g.scene.registry().get<AttributesComponent>(p), "health", -1000.0f);
            g.run(20);
            const auto alive = [&]() { return world::attributeValue(g.scene.registry().get<AttributesComponent>(player()), "health") > 0.0f; };
            if (alive()) return "the player should be dead";
            g.run(40);
            if (!alive()) return "the player does not come back to life";
            if (const DVec3 at = g.scene.transform(player()).position; std::abs(at.x - 4.0) > 1.0 || std::abs(at.z - 20.0) > 1.0) return std::format("the player comes back at {:.1f}, {:.1f} instead of the checkpoint", at.x, at.z);
        }

        // ---- how long it takes ----
        World many(assets, jobs, folder);
        for (u32 i = 0; i < 10000; ++i)
        {
            const EntityId e = i % 10 == 0 ? place(many, door, "Door", {}) : many.scene.createEntity("Stone");
            if (i % 10) many.scene.registry().emplace<MeshRendererComponent>(e);
            many.scene.transform(e).position = { static_cast<f64>(i % 100) * 3.0, 0.0, static_cast<f64>(i / 100) * 3.0 };
        }
        many.session.begin("selftest://Many");
        many.run(2);
        if (!many.save("many")) return "many entities are not saved";
        const SaveTimes t = many.session.times();
        const usize count = many.scene.entityCount();
        if (!many.load("many") || many.scene.entityCount() != count) return "many entities do not come back";
        report = std::format("{} entities: {:.1f} ms of the frame, {:.1f} ms in the background, {:.1f} KiB; loaded in {:.0f} ms", count, t.collectMs, t.writeMs, t.bytes / 1024.0, many.session.times().loadMs) + pieces;
        return {};
    }
}
