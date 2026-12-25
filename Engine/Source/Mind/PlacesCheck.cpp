// T26.5: self-test of Mind/Places.h, played without a window: questions, cover, places to use, patrols, formations, populations, and the
// Guard and Villager of the library.
#include <Acheron/Anim/AnimSystem.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Entity/EntityRuntime.h>
#include <Acheron/Mind/Mind.h>
#include <Acheron/Physics/SimPhysics.h>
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
#include <set>

namespace acheron::mind
{
    using namespace world;
    using Check = std::function<void(bool, const char*)>;

    namespace
    {
        struct Stage
        {
            content::AssetDatabase& assets;
            Scene scene;
            physics::SimPhysics physics;
            Navigation nav;
            MindSystem minds;
            entity::EntityRuntime rt;
            std::vector<entity::Viewer> viewers;
            f64 ms{ 0.0 };
            u32 frames{ 0 };

            explicit Stage(content::AssetDatabase& a) : assets(a) { rt.minds = &minds; scene.name(box({ 0, -0.5, 0 }, { 60, 0.5f, 60 })) = "Ground"; }
            EntityId box(const DVec3& at, const Vec3& half)
            {
                const EntityId e = scene.createEntity("Wall");
                scene.transform(e).position = at;
                scene.registry().emplace<ColliderComponent>(e).halfExtents = half;
                return e;
            }
            EntityId walker(const DVec3& at, const char* name = "Walker")
            {
                const EntityId e = scene.createEntity(name);
                scene.transform(e).position = at;
                auto& cc = scene.registry().emplace<CharacterControllerComponent>(e);
                cc.enablePlayerInput = false; cc.radius = 0.3f; cc.height = 1.8f; cc.turnSpeedDegrees = 540.0f;
                scene.registry().emplace<NavAgentComponent>(e);
                return e;
            }
            void begin() { scene.updateTransforms(); for (u32 i = 0; i < 40; ++i) nav.update(scene, 1.0f / 60.0f); nav.clearEvents(); rt.begin(scene, assets); }
            void step(bool poses = false)
            {
                constexpr f32 dt = 1.0f / 60.0f;
                for (const Navigation::Event& e : nav.events()) if (e.kind != Navigation::Event::Kind::Link) rt.send(e.agent, e.agent, rt.declareMessage(e.kind == Navigation::Event::Kind::Arrived ? "arrived" : "pathFailed"));
                nav.clearEvents();
                rt.tick(dt, viewers);
                ms += minds.places.stats().milliseconds;
                ++frames;
                physics.step(scene, dt);
                if (poses) anim::updateSceneAnimations(scene, assets, dt, true, nullptr, true, nullptr, &rt.facts);
                scene.updateTransforms();
                nav.update(scene, dt);
                if (poses) rt.afterAnimation();
            }
            [[nodiscard]] DVec3 at(EntityId e) { return scene.transform(e).position; }
        };
        f64 flat(const DVec3& a, const DVec3& b) { return std::hypot(a.x - b.x, a.z - b.z); }

        void checkQuestions(content::AssetDatabase& assets, const Check& check)
        {
            std::string error;
            bool reads = true;
            for (const char* good : { "around self 10", "ring enemy 4; beside enemy; near self 8 * 0.5", "walls self 14; cover enemy; low; apart 2; reachable 3", "places sit self 20; near self 5", " around a 5 ; hidden b ; " })
                if (!readPlaceQuery(good, error)) { reads = false; ACH_LOG_WARN("Mind", "'{}': {}", good, error); }
            for (const char* bad : { "", "near", "near self 5 6", "somewhere self 4", "near self; around self 5", "around self", "around self 900", "places sit", "hidden nobody", "near self 4 * x" })
                if (error.clear(); readPlaceQuery(bad, error) || error.empty()) { reads = false; ACH_LOG_WARN("Mind", "'{}' is taken for a question", bad); }
            check(reads, "T26.5: questions for a place are read, mistakes are told");

            Stage s(assets);
            (void)s.box({ 0, 1.0, 0 }, { 3.0f, 1.0f, 0.25f });     // a wall one can hide behind
            (void)s.box({ 8, 0.55, 0 }, { 1.5f, 0.55f, 0.25f });   // a low one
            const EntityId asker = s.walker({ -6, 0, -6 }), foe = s.walker({ 0, 0, 9 }, "Foe"), other = s.walker({ -7, 0, -6 });
            s.scene.transform(foe).rotation = Quat::fromAxisAngle({ 0, 1, 0 }, kPi);  // looks at the wall
            auto& senses = s.scene.registry().emplace<SensesComponent>(asker);
            s.begin();
            senses.enemy = foe;
            senses.known.push_back({});
            senses.known.back().who = foe; senses.known.back().noticed = true; senses.known.back().place = s.at(foe);
            PlaceSystem& p = s.minds.places;
            const auto ask = [&](EntityId who, const char* q, DVec3& out, std::span<const DVec3> given = {}) { return p.best(s.scene, who, q, given, 1.0, out, error); };
            const auto sees = [&](const DVec3& from, f64 height) { physics::RayHit hit{}; const Vec3 a = (from + DVec3{ 0, height, 0 }).toFloat(), d = (s.at(foe) + DVec3{ 0, 1.55, 0 }).toFloat() - a; return !physics::SimPhysics::raycast(s.scene, a, d, d.length() - 0.5f, hit, asker, true); };
            DVec3 q{};
            const bool hidden = ask(asker, "around self 14; hidden enemy; near enemy 8", q) && !sees(q, 1.55) && !sees(q, 0.7);
            const DVec3 h = q;
            const bool seen = ask(asker, "around self 14; seen enemy; near self 5", q) && sees(q, 1.55);
            const bool cover = ask(asker, "walls self 20; cover enemy; near self 5", q) && !sees(q, 0.7) && std::abs(q.z + 0.65) < 0.35;
            const DVec3 c = q;
            const bool low = ask(asker, "walls self 20; cover enemy; low; near self 5", q) && !sees(q, 0.7) && sees(q, 1.55) && q.x > 5.5;
            const DVec3 l = q;
            const bool behind = ask(asker, "ring enemy 4; behind enemy", q) && q.z > s.at(foe).z + 3.0 && std::abs(flat(q, s.at(foe)) - 4.0) < 0.9;
            const DVec3 given[] = { { 5, 0, -5 } };
            const bool beyond = ask(asker, "around a 6; beyond a 3; near self 5", q, given) && flat(q, given[0]) >= 3.0 && flat(q, given[0]) <= 6.5;
            const bool apart = ask(asker, "around self 6; near a 3", q, given) && [&] { DVec3 o{}; return ask(other, "around self 6; near a 3; apart 3", o, given) && flat(o, q) >= 3.0; }();
            const bool none = !ask(asker, "around self 6; beyond self 20", q) && error.empty() && !ask(asker, "around self 6; near player 4", q) && !ask(asker, "around self 6; near b 4", q, given);
            const bool wrong = !ask(asker, "around self 6; prettiest", q) && error.find("prettiest") != std::string::npos;
            const auto t0 = std::chrono::steady_clock::now();
            for (u32 i = 0; i < 50; ++i) (void)ask(asker, "walls self 20; cover enemy; near self 5; apart 2; reachable 3", q);
            const f64 us = std::chrono::duration<f64, std::micro>(std::chrono::steady_clock::now() - t0).count() / 50.0;
            const bool fine = hidden && seen && cover && low && behind && beyond && apart && none && wrong;
            if (!fine) ACH_LOG_WARN("Mind", "places: hidden {} ({:.1f} {:.1f}) seen {} cover {} ({:.1f} {:.1f}) low {} ({:.1f} {:.1f}) behind {} beyond {} apart {} none {} wrong {}", hidden, h.x, h.z, seen, cover, c.x, c.z, low, l.x, l.z, behind, beyond, apart, none, wrong);
            ACH_LOG_INFO("Mind", "T26.5: a question for cover with a path takes {:.0f} us", us);
            check(fine, "T26.5: hidden, seen, cover, low cover, behind, apart, and no place at all");
            s.rt.end();
        }

        void checkWalking(content::AssetDatabase& assets, const Check& check)
        {
            Stage s(assets);
            const EntityId path = s.scene.createEntity("Path");
            const DVec3 corners[] = { { -10, 0, -10 }, { 10, 0, -10 }, { 10, 0, 10 }, { -10, 0, 10 } };
            for (const DVec3& c : corners) s.scene.transform(s.scene.createEntity("Point", path)).position = c;
            const EntityId leader = s.walker({ -10, 0, -8 }, "Leader");
            auto& patrol = s.scene.registry().emplace<PatrolComponent>(leader);
            patrol.path.uuid = s.scene.uuid(path);
            patrol.speed = 2.0f;
            std::vector<EntityId> men;
            for (u32 i = 0; i < 4; ++i)
            {
                men.push_back(s.walker({ -12.0 - i, 0, -14 }));
                auto& f = s.scene.registry().emplace<FormationComponent>(men.back());
                f.leader.uuid = s.scene.uuid(leader);
            }
            s.begin();
            std::set<u32> reached;
            std::map<FormationShape, f64> worst;
            for (const FormationShape shape : { FormationShape::Wedge, FormationShape::Line, FormationShape::Column, FormationShape::Circle })
            {
                for (const EntityId m : men) s.scene.registry().get<FormationComponent>(m).shape = shape;
                f64 sum = 0.0;
                u32 n = 0;
                for (u32 i = 0; i < 60 * 24; ++i)
                {
                    s.step();
                    for (u32 k = 0; k < 4; ++k) if (flat(s.at(leader), corners[k]) < 0.8) reached.insert(k);
                    if (i < 60 * 8) continue;
                    for (const EntityId m : men) { DVec3 to{}; f32 pace = 0; if (s.minds.places.formationPlace(s.scene, m, to, pace)) { sum += flat(to, s.at(m)); ++n; } }
                }
                worst[shape] = n ? sum / n : 1e9;
            }
            const bool fine = reached.size() == 4 && std::ranges::all_of(worst, [](const auto& w) { return w.second < 1.2; });
            ACH_LOG_INFO("Mind", "T26.5: formation around a patrol: from its place on average line {:.2f} m, column {:.2f} m, wedge {:.2f} m, circle {:.2f} m; {:.4f} ms a frame", worst[FormationShape::Line], worst[FormationShape::Column], worst[FormationShape::Wedge], worst[FormationShape::Circle], s.ms / s.frames);
            check(fine, "T26.5: a patrol around four corners, four behind it in line, column, wedge and circle");

            // Back and forth, and once
            patrol.order = PatrolOrder::BackAndForth;
            patrol.next = -1; patrol.walks = false;
            s.scene.transform(leader).position = corners[0];
            s.scene.updateTransforms();
            std::string order;
            DVec3 to{};
            for (u32 i = 0; i < 8; ++i) if (s.minds.places.patrolPlace(s.scene, leader, i > 0, to)) order += static_cast<char>('0' + patrol.next);
            patrol.order = PatrolOrder::Once;
            patrol.next = 2;
            const bool once = s.minds.places.patrolPlace(s.scene, leader, true, to) && !s.minds.places.patrolPlace(s.scene, leader, true, to);
            if (order != "01232101" || !once) ACH_LOG_WARN("Mind", "patrol: '{}', once {}", order, once);
            check(order == "01232101" && once, "T26.5: patrols go back and forth, or once");
            s.rt.end();
        }

        void checkPopulation(content::AssetDatabase& assets, const Check& check)
        {
            content::ClassAsset c{};
            c.name = "Passer";
            c.json = R"({ "format": "AcheronClass", "version": 1, "name": "Passer", "components": { "Attributes": { "list": "health 10" } } })";
            const u64 cls = assets.addClass("selftest://Passer", std::move(c));
            Stage s(assets);
            (void)s.walker({ 0, 0, 0 });               // tiles are made around agents
            (void)s.box({ 0, 1.5, -14 }, { 6.0f, 1.5f, 0.3f });  // whoever comes while somebody looks comes behind this
            const EntityId zone = s.scene.createEntity("Crowd");
            auto& p = s.scene.registry().emplace<PopulationComponent>(zone);
            p.what.id = cls; p.count = 8; p.radius = 25.0f; p.comes = 40.0f; p.goes = 70.0f; p.nearest = 10.0f; p.pause = 0.05f; p.again = 2.0f;
            s.viewers = { { { 200, 1.7, 0 }, { -1, 0, 0 }, 0.6f } };
            s.begin();
            const auto run = [&](f32 seconds) { for (i32 i = 0; i < static_cast<i32>(seconds * 60.0f); ++i) s.step(); };
            const auto members = [&] { return s.scene.registry().get<PopulationComponent>(zone).members; };
            const auto entity = [&](const std::string& m) { return s.scene.findByUuid(std::stoull(m, nullptr, 16)); };
            run(1.0f);
            const bool far1 = members().empty();
            s.viewers[0].position = { 0, 1.7, -30 };
            s.viewers[0].forward  = { 0, 0, 1 };
            bool unseen = true;
            std::set<std::string> known;
            for (u32 i = 0; i < 60 * 6; ++i)
            {
                s.step();
                for (const std::string& m : members())
                    if (known.insert(m).second)
                    {
                        const Vec3 d = (s.at(entity(m)) + DVec3{ 0, 1, 0 } - s.viewers[0].position).toFloat();
                        physics::RayHit hit{};
                        const Vec3 look = (s.at(entity(m)) + DVec3{ 0, 1.4, 0 } - s.viewers[0].position).toFloat();
                        const bool behind = physics::SimPhysics::raycast(s.scene, s.viewers[0].position.toFloat(), look, look.length(), hit, ecs::kNullEntity, true);
                        unseen &= (behind || Vec3::dot(d.normalized(), s.viewers[0].forward) < 0.6f) && d.length() > 9.9f;
                    }
            }
            const bool here = members().size() == 8;
            s.viewers[0].forward = { 0, 0, -1 };
            run(3.0f);
            const bool all = members().size() == 8;
            if (members().empty()) { ACH_LOG_WARN("Mind", "population: nobody came"); check(false, "T26.5: a population comes unseen, fills up again, keeps its hours and goes"); s.rt.end(); return; }
            { auto& a = s.scene.registry().get<AttributesComponent>(entity(members()[0])); (void)readAttributes(a); (void)changeAttribute(a, "health", -1000.0f); }
            run(1.0f);
            const bool fewer = members().size() == 7;
            run(3.0f);
            const bool again = members().size() == 8;
            s.scene.registry().get<PopulationComponent>(zone).toHour = 3.0f;  // now it is noon: they go, where nobody sees it
            run(1.0f);
            const bool night = members().empty();
            s.scene.registry().get<PopulationComponent>(zone).toHour = 24.0f;
            run(3.0f);
            const std::vector<std::string> had = members();
            s.viewers[0].position = { 0, 1.7, -300 };
            run(1.0f);
            const bool gone = had.size() == 8 && members().empty() && std::ranges::none_of(had, [&](const std::string& m) { return s.scene.isValid(entity(m)); });
            const bool fine = far1 && unseen && here && all && fewer && again && night && gone;
            if (!fine) ACH_LOG_WARN("Mind", "population: far {} unseen {} here {} all {} fewer {} again {} night {} gone {} (now {})", far1, unseen, here, all, fewer, again, night, gone, members().size());
            check(fine, "T26.5: a population comes unseen, fills up again, keeps its hours and goes");
            s.rt.end();
        }

        void checkLibrary(content::AssetDatabase& assets, const Check& check)
        {
            const auto classOf = [&](const char* name) { return assets.resolve(std::string("Content/Classes/Library/") + name + ".achclass", reflect::AssetKind::Class); };
            std::error_code ec;
            if (!std::filesystem::exists(assets.contentRoot() + "Content/Classes/Library/Guard.achclass", ec)) { ACH_LOG_WARN("Mind", "T26.5: no library classes here"); return; }
            auto& lib = assets.classLibrary();
            // ---- guards: a round in formation, then an enemy ----
            {
                Stage s(assets);
                for (const f64 x : { -9.0, -3.0, 3.0, 9.0 }) for (const f64 z : { -3.0, 4.0 }) (void)s.box({ x, 1.1, z }, { 1.4f, 1.1f, 0.3f });
                const EntityId path = s.scene.createEntity("Path");
                for (const DVec3& c : { DVec3{ -14, 0, -10 }, DVec3{ 14, 0, -10 } }) s.scene.transform(s.scene.createEntity("Point", path)).position = c;
                std::vector<EntityId> men;
                for (u32 i = 0; i < 3; ++i) men.push_back(lib.spawn(s.scene, classOf("Guard"), { -14.0 - i * 1.5, 0, -11.0 - i }));
                for (const EntityId m : men) if (!s.scene.isValid(m)) { check(false, "T26.5: guards"); return; }
                s.scene.registry().get<PatrolComponent>(men[0]).path.uuid = s.scene.uuid(path);
                for (u32 i = 1; i < 3; ++i) s.scene.registry().get<FormationComponent>(men[i]).leader.uuid = s.scene.uuid(men[0]);
                const EntityId player = s.walker({ 0, 0, 40 }, "Player");
                s.scene.registry().get<CharacterControllerComponent>(player).enablePlayerInput = true;
                s.begin();
                std::set<std::string> did;
                f64 off = 0.0;
                u32 n = 0;
                for (u32 i = 0; i < 60 * 14; ++i)
                {
                    s.step(true);
                    for (const EntityId m : men) did.insert(s.minds.task(m));
                    if (i > 60 * 6) for (u32 k = 1; k < 3; ++k) { DVec3 to{}; f32 pace = 0; if (s.minds.places.formationPlace(s.scene, men[k], to, pace)) { off += flat(to, s.at(men[k])); ++n; } }
                }
                const bool march = did.contains("march") && did.contains("walk the round") && did.size() <= 3 && n > 0 && off / n < 1.5;
                const std::set<std::string> calm = did;
                did.clear();
                s.scene.transform(player).position = { 0, 0, 9 };
                for (const EntityId m : men) s.minds.alert(s.scene, m, player, s.rt.time());
                u32 covered = 0, looks = 0, around = 0;
                for (u32 i = 0; i < 60 * 25; ++i)
                {
                    if (i % 30 == 0) for (const EntityId m : men) s.minds.alert(s.scene, m, player, s.rt.time());
                    s.step(true);
                    for (const EntityId m : men)
                    {
                        const std::string t = s.minds.task(m);
                        did.insert(t);
                        const auto& a = s.scene.registry().get<NavAgentComponent>(m);
                        if (t == "take cover" && a.state != NavAgentState::Moving && i > 300)
                        {
                            physics::RayHit hit{};
                            const Vec3 from = (s.at(m) + DVec3{ 0, 0.7, 0 }).toFloat(), way = (s.at(player) + DVec3{ 0, 1.5, 0 }).toFloat() - from;
                            ++looks;
                            covered += physics::SimPhysics::raycast(s.scene, from, way, way.length() - 0.5f, hit, m, true) && !s.scene.isAncestor(player, hit.entity) && hit.entity != player;
                        }
                        around += t == "go around";
                    }
                }
                const bool fights = did.contains("take cover") && did.contains("go around") && did.contains("strike") && looks > 60 && covered * 100 > looks * 85;
                std::string list;
                for (const std::string& t : did) list += t + ", ";
                ACH_LOG_INFO("Mind", "T26.5: guards: {:.2f} m from their place in formation; in cover behind something {} of {} looks; did {}", n ? off / n : -1.0, covered, looks, list);
                if (!march) for (const std::string& t : calm) ACH_LOG_WARN("Mind", "calm: '{}'", t);
                if (!march || !fights) for (const EntityId m : men) { MindSystem::Why w; if (s.minds.why(m, w)) { ACH_LOG_WARN("Mind", "guard: {} {} error '{}'", w.task, w.reason, w.error); for (const auto& [a, b] : w.values) ACH_LOG_WARN("Mind", "   {} = {}", a, b); } }
                check(march, "T26.5: guards walk their round in formation");
                check(fights, "T26.5: guards take cover, go around and strike");
                s.rt.end();
            }
            // ---- villagers: a day of 120 seconds ----
            {
                Stage s(assets);
                std::map<std::string, std::vector<EntityId>> places;
                const auto put = [&](const char* kind, const DVec3& at) { const EntityId e = s.scene.createEntity(kind); s.scene.transform(e).position = at; auto& u = s.scene.registry().emplace<UsePlaceComponent>(e); u.kind = kind; u.least = 3; u.most = 5; places[kind].push_back(e); };
                for (u32 i = 0; i < 4; ++i) { put("work", { -8.0 + 3 * i, 0, -8 }); put("sit", { -8.0 + 3 * i, 0, 8 }); put("sleep", { 10, 0, -6.0 + 3 * i }); }
                std::vector<EntityId> folk;
                for (u32 i = 0; i < 3; ++i) folk.push_back(lib.spawn(s.scene, classOf("Villager"), { -2.0 + 2 * i, 0, 0 }));
                for (const EntityId m : folk) if (!s.scene.isValid(m)) { check(false, "T26.5: villagers"); return; }
                auto& env = s.scene.registry().emplace<EnvironmentComponent>(s.scene.createEntity("Environment"));
                env.timeOfDay = 6.0f;
                s.begin();
                std::map<std::string, u32> used;
                bool shared = false, wrong = false;
                std::map<u64, u32> hadPlace;
                for (u32 i = 0; i < 60 * 120; ++i)
                {
                    s.scene.registry().each<EnvironmentComponent>([&](EntityId, EnvironmentComponent& e) { e.timeOfDay = std::fmod(e.timeOfDay + 24.0f / (60.0f * 120.0f), 24.0f); });
                    s.step(false);
                    if (i % 10) continue;
                    std::set<u64> taken;
                    for (const EntityId m : folk)
                    {
                        const EntityId p = s.minds.places.claimed(s.scene, m);
                        if (!s.scene.isValid(p)) continue;
                        shared |= !taken.insert(p.pack()).second;
                        const auto& u = s.scene.registry().get<UsePlaceComponent>(p);
                        if (flat(s.at(p), s.at(m)) < 0.1) { ++used[u.kind]; const f32 h = hourNow(s.scene); wrong |= (u.kind == "work" && (h < 6.5f || h > 17.6f)) || (u.kind == "sleep" && h > 6.8f && h < 21.8f); }
                    }
                }
                const bool fine = used["work"] > 30 && used["sit"] > 15 && used["sleep"] > 30 && !shared && !wrong;
                ACH_LOG_INFO("Mind", "T26.5: a day of three villagers: seen at work {}, on benches {}, asleep {}; {:.4f} ms a frame", used["work"], used["sit"], used["sleep"], s.ms / s.frames);
                if (!fine) for (const EntityId m : folk) { MindSystem::Why w; if (s.minds.why(m, w)) { ACH_LOG_WARN("Mind", "villager: {} {} error '{}' shared {} wrong {}", w.task, w.reason, w.error, shared, wrong); for (const auto& [a, b] : w.values) ACH_LOG_WARN("Mind", "   {} = {}", a, b); } }
                check(fine, "T26.5: villagers live a day at work, on benches and in bed, each at a place of its own");
                s.rt.end();
            }
        }
    }

    void checkPlaces(content::AssetDatabase& assets, const Check& report)
    {
        checkQuestions(assets, report);
        checkWalking(assets, report);
        checkPopulation(assets, report);
        checkLibrary(assets, report);
    }
}
