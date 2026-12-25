// Self-test of a game on several computers (T25.8): two whole games in one program with a bad connection between them.
#include <Acheron/Net/NetGame.h>
#include <Acheron/Audio/SpatialAudio.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/JobSystem.h>
#include <Acheron/Game/GameSession.h>
#include <Acheron/Physics/SimPhysics.h>
#include <Acheron/Platform/InputMap.h>
#include <Acheron/Script/ScriptLogic.h>
#include <Acheron/Script/ScriptRuntime.h>
#include <format>
#include <random>

namespace acheron::net
{
    using namespace world;
    using ecs::EntityId;

    namespace
    {
        // Everything a game needs besides pictures.
        struct Computer
        {
            Scene scene;
            entity::EntityRuntime entities;
            physics::SimPhysics physics;
            script::ScriptRuntime scripts;
            audio::SpatialAudio audio;
            game::GameSession session;
            NetGame net;
            platform::InputState input;
            std::vector<u8> held;
            Vec2 way{};
            Vec3 ahead{ 0, 0, 1 };

            Computer(content::AssetDatabase& assets, JobSystem& jobs, const std::filesystem::path& folder, const f64& time)
                : session({ scene, assets, entities, physics, scripts, audio, jobs }), net({ scene, assets, entities, physics, scripts, audio, jobs }, session)
            {
                audio.setMuted(true);
                session.folder = folder;
                net.clock = [&time] { return time; };
            }
            void frame(f32 dt, std::string_view press = {})
            {
                const platform::InputMap& map = session.project.input;
                platform::GivenActions given{ &map, std::vector<u8>(map.actions().size()), std::vector<u8>(map.actions().size()), std::vector<Vec2>(map.actions().size()) };
                for (usize i = 0; i < map.actions().size(); ++i)
                {
                    if (map.actions()[i].name == "Move") given.way[i] = way;
                    if (map.actions()[i].name == press) given.held[i] = given.pressed[i] = 1;
                }
                input = {};
                input.map   = &map;
                input.given = &given;
                (void)session.update(net.waiting() ? 0.0f : dt, nullptr);
                const f32 step = net.waiting() ? 0.0f : dt * scene.timeScale();
                const platform::InputState* in = net.begin(step, dt, &input, ahead);
                scene.tick(step);
                physics.step(scene, step, in, ahead);
                static thread_local std::vector<entity::Viewer> viewers;
                viewers.assign(1, { {}, { 0, 0, 1 }, -1.0f });
                net.addViewers(viewers);
                for (const physics::OverlapEvent& e : physics.overlaps()) entities.overlapped(e.trigger, e.other, e.entered);
                entities.cameraForward = ahead;
                entities.tick(step, viewers, in);
                scene.updateTransforms();
                entities.afterAnimation();
                net.end();
                input.given = nullptr;
            }
            [[nodiscard]] u32 count(u64 cls) const
            {
                u32 n = 0;
                scene.registry().each<entity::ClassInstanceComponent>([&](EntityId, const entity::ClassInstanceComponent& c) { n += c.cls.id == cls; });
                return n;
            }
            [[nodiscard]] EntityId character(i32 player) const
            {
                EntityId found{};
                scene.registry().each<CharacterControllerComponent>([&](EntityId e, const CharacterControllerComponent& cc) { if (cc.enablePlayerInput && cc.player == player) found = e; });
                return found;
            }
            [[nodiscard]] f64 value(EntityId e, const char* name)
            {
                auto* i = scene.isValid(e) ? scene.registry().tryGet<entity::ClassInstanceComponent>(e) : nullptr;
                const f32* v = i ? i->values.find<f32>(name) : nullptr;
                return v ? *v : -1.0;
            }
        };

        // Changes some of what comes in, as somebody might who means harm.
        class BadWire final : public Wire
        {
        public:
            BadWire(std::unique_ptr<Wire> real, u32& damaged) : m_real(std::move(real)), m_damaged(damaged) {}
            void send(const Address& to, std::span<const u8> packet) override { m_real->send(to, packet); }
            bool receive(Address& from, std::vector<u8>& packet) override
            {
                if (!m_real->receive(from, packet)) return false;
                if (m_random() % 8 == 0 && packet.size() > 20 && ++m_damaged)
                    for (u32 i = 0; i < 1 + m_random() % 6; ++i) packet[9 + m_random() % (packet.size() - 9)] = static_cast<u8>(m_random());
                if (m_random() % 40 == 0) packet.resize(m_random() % (packet.size() + 1));
                return true;
            }
            [[nodiscard]] Address local() const override { return m_real->local(); }

        private:
            std::unique_ptr<Wire> m_real;
            u32& m_damaged;
            std::minstd_rand m_random{ 7 };
        };

        constexpr const char* kHero = R"(
on update(dt) {
    if (keyPressed("Interact")) { send findEntity("Bell").ring(2) ; send findEntity("Bell").secret(5) }
    if (keyPressed("Attack")) { spawn("selftest://NetBall", worldPos() + vec3(0, 2, 0)) }
}
)";
        constexpr const char* kBell = R"(
property rung : Float = 0
property secrets : Float = 0
property turns : Float = 0
on update(dt) { turns += dt; setPos(vec3(sin(turns) * 3, 1, 8)) }
on ring(n) { rung += n; setFact("bell.rung", rung); setFact("my.own", 1); spawn("selftest://NetSpark", vec3(0, 3, 0)) }
on secret(n) { secrets += n }
)";
        constexpr const char* kBall = "on start() { wait 1.5; destroySelf() }\n";
        constexpr const char* kSpark = "on start() { wait 20; destroySelf() }\n";
    }

    std::string checkNet(content::AssetDatabase& assets, JobSystem& jobs, std::string& report)
    {
        std::error_code ec;
        const std::filesystem::path folder = std::filesystem::temp_directory_path(ec) / "AcheronNetCheck";
        const auto addClass = [&](const std::string& name, const char* script, const char* settings, const char* components) {
            content::ScriptAsset s{};
            s.name = "selftest://" + name + ".achscript";
            s.source = script;
            (void)assets.addScript(s.name, content::ScriptAsset(s));
            content::ClassAsset c{};
            c.name = name;
            c.json = std::format(R"({{ "format": "AcheronClass", "version": 1, "name": "{0}", "settings": {{ "logic": "selftest://{0}.achscript"{1} }}, "components": {{ {2} }} }})", name, settings, components);
            return assets.addClass("selftest://" + name, std::move(c)); };
        const u64 hero  = addClass("NetHero", kHero, "", R"("CharacterController": { "enablePlayerInput": true, "moveSpeed": 5, "turnSpeedDegrees": 720 })");
        const u64 bell  = addClass("NetBell", kBell, R"(, "networkMessages": "hit, ring", "networkRange": 60)", "");
        const u64 ball  = addClass("NetBall", kBall, "", R"("RigidBody": {}, "Collider": { "shape": 1, "radius": 0.3 })");
        const u64 spark = addClass("NetSpark", kSpark, R"(, "network": 2)", "");
        const u64 mover = addClass("NetMover", "var home = vec3(0)\non start() { home = worldPos() }\non update(dt) { setPos(home + vec3(sin(time() + home.z) * 4, 0, cos(time() + home.x) * 4)) }\n", "", "");
        if (!mover || !hero || !bell || !ball || !spark) return "a class was not made";

        const auto make = [&](f64 wallAt) {
            Scene s;
            const auto box = [&](const char* name, const DVec3& at, const Vec3& half, bool falls) {
                const EntityId e = s.createEntity(name);
                s.transform(e).position = at;
                s.registry().emplace<ColliderComponent>(e).halfExtents = half;
                if (falls) s.registry().emplace<RigidBodyComponent>(e);
                return e; };
            (void)box("Floor", { 0, -0.5, 0 }, { 60, 0.5f, 60 }, false);
            (void)box("Wall", { wallAt, 1, 0 }, { 0.5f, 1, 20 }, false);
            (void)box("Crate", { 3, 3, 5 }, { 0.5f, 0.5f, 0.5f }, true);
            (void)assets.classLibrary().spawn(s, hero, { 0, 0, 0 });
            const EntityId b = assets.classLibrary().spawn(s, bell, { 0, 1, 8 });
            s.registry().get<NameComponent>(b).name = "Bell";
            return std::make_shared<const JsonValue>(s.serializeDocument(&assets.resolver())); };
        const std::map<std::string, std::shared_ptr<const JsonValue>> levels{ { "selftest://First", make(8.0) }, { "selftest://Second", make(-30.0) } };

        f64 time = 100.0;
        Computer a(assets, jobs, folder, time), b(assets, jobs, folder, time);
        for (Computer* c : { &a, &b })
        {
            c->session.readLevel = [&](const std::string& path) -> std::optional<JsonValue> { const auto l = levels.find(path); return l == levels.end() ? std::nullopt : std::optional(*l->second); };
            if (!c->scene.deserializeDocument(*levels.at("selftest://First"), &assets.resolver())) return "the level cannot be read";
            c->session.begin("selftest://First");
        }
        const auto run = [&](f64 seconds, std::string_view pressA = {}, std::string_view pressB = {}) {
            for (f64 left = seconds; left > 1e-6; left -= 1.0 / 60.0)
            {
                time += 1.0 / 60.0;
                a.frame(1.0f / 60.0f, pressA);
                b.frame(1.0f / 60.0f, pressB);
                pressA = pressB = {};
            } };
        run(0.5);

        NetOptions options;
        options.weather = { 40.0f, 20.0f, 5.0f, 2.0f };  // each way: 80 to 120 ms there and back
        auto [wireA, wireB] = joinedWires();
        const Address where = wireA->local();
        a.net.hostOn(std::move(wireA), options);
        NetOptions join = options;
        join.name = "Berta";
        b.net.joinOn(std::move(wireB), where, join);
        run(3.0);
        if (b.net.stage() != Stage::Playing) return std::format("nobody joined ({})", b.net.lastError());
        if (a.net.players().size() != 2 || b.net.players().size() != 2 || b.net.players()[1].name != "Berta" || b.net.myPlayer() != 1) return "the players do not know each other";
        const auto place = [](Computer& c, i32 player) { const EntityId e = c.character(player); return c.scene.isValid(e) ? c.scene.transform(e).position : DVec3{ 0, -999, 0 }; };
        const auto apart = [&](i32 player) { return (place(a, player) - place(b, player)).toFloat().length(); };
        if (a.count(hero) != 2 || b.count(hero) != 2 || apart(0) > 0.02f || apart(1) > 0.02f) return std::format("the characters are not the same: {} and {}, {:.3f} and {:.3f} m apart", a.count(hero), b.count(hero), apart(0), apart(1));

        // ---- walking: at once here, soon there, and at the end at the same place ----
        const DVec3 began = place(b, 1);
        b.way = { 1.0f, 0.0f };
        run(4.0 / 60.0);
        const f64 atOnce = place(b, 1).x - began.x, there = place(a, 1).x - began.x;
        if (atOnce < 0.03 || there > 0.02) return std::format("the own character does not go at once: {:.3f} m here, {:.3f} m at the server", atOnce, there);
        run(0.9);
        b.way = { 0.0f, 1.0f };
        a.way = { -1.0f, 0.0f };
        run(0.7);
        const f32 behind = apart(0);
        b.way = a.way = {};
        run(1.2);
        const NetStats walked = b.net.stats();
        if (apart(1) > 0.02f || apart(0) > 0.02f) return std::format("they do not end at the same place: {:.3f} and {:.3f} m apart", apart(0), apart(1));
        if (place(b, 1).x - began.x < 2.0 || behind < 0.1f) return "they have not walked";
        if (walked.worstCorrection > 0.5f || walked.corrected > 12) return std::format("walking alone was put right {} times, by up to {:.2f} m", walked.corrected, walked.worstCorrection);

        // ---- against a wall and into each other: the server has the last word ----
        b.way = { 1.0f, 0.0f };
        run(2.0);
        b.way = {};
        run(1.0);
        if (apart(1) > 0.02f || place(b, 1).x > 7.6) return std::format("not the same at the wall: {:.3f} m apart, x {:.2f}", apart(1), place(b, 1).x);
        a.scene.transform(a.character(1)).position = { -4, 0, -3 };  // the server puts it somewhere else
        run(1.0);
        if (apart(1) > 0.02f || place(b, 1).x > -3.0) return std::format("moved by the server: {:.3f} m apart", apart(1));

        // ---- logic runs at the server only, its values and its movement are seen ----
        const EntityId bellA = a.scene.findByName("Bell"), bellB = b.scene.findByName("Bell");
        if (b.entities.logicOf(bellB)) return "the logic of a shared class runs at the client";
        const f64 lag = a.value(bellA, "turns") - b.value(bellB, "turns");
        if (lag < 0.01 || lag > 0.4) return std::format("the bell is {:.3f} s behind", lag);
        const f64 shouldBe = std::sin(b.value(bellB, "turns")) * 3.0;
        if (std::abs(b.scene.transform(bellB).position.x - shouldBe) > 0.15) return std::format("the bell is at {:.2f}, its value says {:.2f}", b.scene.transform(bellB).position.x, shouldBe);
        f64 last = b.scene.transform(bellB).position.x, unevenMost = 0.0;
        for (u32 i = 0; i < 120; ++i) { run(1.0 / 60.0); const f64 x = b.scene.transform(bellB).position.x; unevenMost = (std::max)(unevenMost, std::abs(x - last)); last = x; }
        if (unevenMost > 0.12) return std::format("the bell jumps by {:.3f} m", unevenMost);  // at most 0.05 a frame
        const DVec3 crateA = a.scene.transform(a.scene.findByName("Crate")).position, crateB = b.scene.transform(b.scene.findByName("Crate")).position;
        if ((crateA - crateB).toFloat().length() > 0.02f || crateA.y > 1.0) return "the crate does not lie at the same place";

        // ---- messages, facts, what is made and goes ----
        run(1.0, {}, "Interact");  // the hero of B is shared: its keys are read at the server
        if (a.value(bellA, "rung") != 2.0 || a.value(bellA, "secrets") != 5.0 || b.value(bellB, "rung") != 2.0) return std::format("ringing: {} at the server, {} at the client", a.value(bellA, "rung"), b.value(bellB, "rung"));
        if (a.count(spark) != 1 || b.count(spark) != 1) return std::format("an effect of each computer's own: {} and {}", a.count(spark), b.count(spark));
        EntityId sparkA{};
        a.scene.registry().each<entity::ClassInstanceComponent>([&](EntityId e, const entity::ClassInstanceComponent& c) { if (c.cls.id == spark) sparkA = e; });
        if (b.scene.isValid(b.scene.findByUuid(a.scene.uuid(sparkA)))) return "the effect of the one computer is that of the other";
        const auto fact = [](Computer& c, const char* name) { const game::FactValue* v = c.entities.facts.find(name); const f64* n = v ? std::get_if<f64>(v) : nullptr; return n ? *n : -1.0; };
        if (fact(b, "bell.rung") != 2.0 || fact(b, "my.own") != -1.0) return "the facts are not the server's";
        b.entities.send(b.character(1), bellB, b.entities.declareMessage("ring"), { 3.0f });    // from this computer: the class allows it
        b.entities.send(b.character(1), bellB, b.entities.declareMessage("secret"), { 3.0f });  // and not this
        run(1.0);
        if (a.value(bellA, "rung") != 5.0 || a.value(bellA, "secrets") != 5.0) return std::format("messages of a client: {} and {}", a.value(bellA, "rung"), a.value(bellA, "secrets"));
        run(0.6, {}, "Attack");
        if (a.count(ball) != 1 || b.count(ball) != 1) return std::format("a ball was made: {} and {}", a.count(ball), b.count(ball));
        run(2.0);
        if (a.count(ball) != 0 || b.count(ball) != 0) return std::format("the ball is gone: {} and {}", a.count(ball), b.count(ball));
        if (b.scene.isValid(b.entities.spawn(ball, {}))) return "a client made something that everybody sees";

        // ---- far away nothing is sent, and near again it is up to date ----
        a.scene.transform(a.character(1)).position = { 50, 0, -55 };
        a.scene.transform(a.character(0)).position = { 40, 0, 50 };
        run(1.5);
        const f64 frozen = b.value(bellB, "turns");
        run(1.0);
        if (b.value(bellB, "turns") != frozen) return "what is far away is still sent";
        a.scene.transform(a.character(1)).position = { 0, 0, 0 };
        run(1.0);
        if (a.value(bellA, "turns") - b.value(bellB, "turns") > 0.4) return "what is near again is old";

        // ---- another level, and nonsense from the network ----
        b.session.requestLevel("selftest://Second");
        run(0.5);
        if (b.session.level() != "selftest://First") return "a client changed the level";
        a.session.requestLevel("selftest://Second");
        run(3.0);
        if (b.session.level() != "selftest://Second" || b.net.stage() != Stage::Playing || a.count(hero) != 2 || b.count(hero) != 2 || apart(1) > 0.02f) return "the other level is not the same";
        b.way = { 0.0f, 1.0f };
        run(1.0);
        b.way = {};
        run(1.0);
        if (apart(1) > 0.02f || place(b, 1).z < 3.0) return "nobody walks in the other level";

        const f32 atEnd = apart(1);
        const NetStats end = b.net.stats(), server = a.net.stats();
        b.net.leave();
        run(1.0);
        if (b.net.active() || a.net.players().size() != 1 || a.count(hero) != 1 || b.count(hero) != 1) return std::format("after leaving: {} players, {} and {} characters", a.net.players().size(), a.count(hero), b.count(hero));
        b.way = { 1.0f, 0.0f };
        const DVec3 alone = place(b, 0);
        run(0.5);
        if (place(b, 0).x - alone.x < 1.0) return "alone again nobody walks";
        b.way = {};
        a.net.leave();

        // ---- damaged packets: anything may come of it but a crash ----
        u32 damaged = 0;
        for (u32 round = 0; round < 14; ++round)
        {
            auto [one, other] = joinedWires();
            const Address at = one->local();
            a.net.hostOn(std::make_unique<BadWire>(std::move(one), damaged), {});
            b.net.joinOn(std::make_unique<BadWire>(std::move(other), damaged), at, {});
            b.way = { 0.0f, 1.0f };
            for (u32 i = 0; i < 6; ++i) run(0.5, i % 2 ? "Attack" : "Interact", i % 2 ? "Interact" : "Attack");
            b.way = {};
            b.net.leave();
            a.net.leave();
            a.session.requestFresh("selftest://First");
            b.session.requestFresh("selftest://First");
            run(0.2);
        }

        if (damaged < 100) return std::format("only {} packets were damaged", damaged);

        // ---- joining again and again through bad weather: nobody is ever left without something ----
        for (u32 round = 0; round < 12; ++round)
        {
            NetOptions bad;
            bad.weather = { 20.0f + static_cast<f32>(round) * 7.0f, 30.0f, 25.0f, 5.0f };
            auto [one, other] = joinedWires();
            const Address at = one->local();
            a.net.hostOn(std::move(one), bad);
            b.net.joinOn(std::move(other), at, bad);
            run(6.0 + round * 0.13);
            if (b.net.stage() != Stage::Playing || b.net.stats().shared != a.net.stats().shared || a.net.stats().shared < 4 || a.count(hero) != 2 || b.count(hero) != 2 || apart(0) > 0.02f || apart(1) > 0.02f)
                return std::format("joining {} with 25 % loss: {} of {} entities, {} and {} characters, {:.2f} and {:.2f} m apart", round + 1, b.net.stats().shared, a.net.stats().shared, a.count(hero), b.count(hero), apart(0), apart(1));
            b.net.leave();
            run(0.3);
            a.net.leave();
            run(0.2);
        }
        // ---- four hundred things that move all the time ----
        f64 manyMs = 0.0, manyWorst = 0.0;
        f32 manyKBs = 0.0f, manyLate = 0.0f;
        {
            for (u32 i = 0; i < 400; ++i) (void)a.entities.spawn(mover, { static_cast<f64>(i % 20) * 5.0 - 50.0, 5.0, static_cast<f64>(i / 20) * 5.0 - 50.0 });
            auto [one, other] = joinedWires();
            const Address at = one->local();
            a.net.hostOn(std::move(one), options);
            b.net.joinOn(std::move(other), at, options);
            run(4.0);
            for (u32 i = 0; i < 60; ++i) { run(1.0 / 60.0); manyMs += a.net.stats().milliseconds / 60.0; }
            manyKBs = a.net.stats().link.sentKBs;
            manyLate = b.net.stats().lateMs;
            if (b.count(mover) != 400) return std::format("only {} of 400 movers are there", b.count(mover));
            b.scene.registry().each<entity::ClassInstanceComponent>([&](EntityId e, const entity::ClassInstanceComponent& c) {
                if (c.cls.id != mover) return;
                const EntityId there = a.scene.findByUuid(b.scene.uuid(e));
                manyWorst = (std::max)(manyWorst, static_cast<f64>((a.scene.transform(there).position - b.scene.transform(e).position).toFloat().length())); });
            b.net.leave();
            a.net.leave();
        }

        report = std::format("two games with 80 to 120 ms and {:.0f} % loss: {:.3f} m apart after walking, walking put right {} times by at most {:.3f} m, others {:.0f} ms late, {:.1f} KiB/s to the client, server {:.3f} ms",
            end.link.lossPercent, atEnd, walked.corrected, walked.worstCorrection, end.lateMs, server.link.sentKBs, server.milliseconds);
        report += std::format("; {} damaged packets did no harm, 12 times joined with 25 % loss; 400 movers: server {:.3f} ms a frame, {:.0f} KiB/s, {:.0f} ms late, at most {:.2f} m behind", damaged, manyMs, manyKBs, manyLate, manyWorst);
        return {};
    }
}
