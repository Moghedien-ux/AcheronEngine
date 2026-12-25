// T24.2: senses, minds and groups. Docs/Gameplay/Phase24.md.
#include <Acheron/Mind/Mind.h>
#include "../Script/ScriptVm.h"
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Entity/EntityRuntime.h>
#include <Acheron/Physics/SimPhysics.h>
#include <Acheron/Script/Expression.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <unordered_map>

namespace acheron::mind
{
    using namespace world;
    using script::Value;
    using entity::TaskState;

    namespace
    {
        constexpr f32 kStepNoise = 1.7f;       // m a character is heard for each m/s it walks
        constexpr f32 kQuietSpeed = 1.0f;      // m/s: slower is silent
        constexpr f64 kFollow = 0.5;           // s it still knows where somebody is that went out of sight
        constexpr f64 kTellAfter = 0.4;        // s until the group knows
        constexpr f64 kFailRest = 0.5;         // s before a task that failed is tried again
        constexpr f64 kTurnUnused = 1.5;       // s until a turn nobody makes use of goes to another one
        constexpr u32 kStartsPerFrame = 4;     // tasks one mind begins in a frame
        constexpr usize kHistory = 24;

        bool lists(std::string_view all, std::string_view one)
        {
            if (one.empty()) return false;
            for (usize at = 0; at <= all.size();)
            {
                usize end = (std::min)(all.find(';', at), all.size()), a = at, b = end;
                while (a < b && all[a] == ' ') ++a;
                while (b > a && all[b - 1] == ' ') --b;
                if (all.substr(a, b - a) == one) return true;
                at = end + 1;
            }
            return false;
        }

        bool dead(Scene& scene, EntityId e)
        {
            auto* a = scene.registry().tryGet<AttributesComponent>(e);
            return a && attributeMost(*a, "health") > 0.0f && attributeValue(*a, "health", 1.0f) <= 0.0f;
        }

        // Nothing solid from `from` to `to`; what belongs to either of them does not count.
        bool open(const Scene& scene, const DVec3& from, const DVec3& to, EntityId self, EntityId target)
        {
            const Vec3 way = (to - from).toFloat();
            const f32 length = way.length();
            if (length < 0.05f) return true;
            physics::RayHit hit{};
            if (!physics::SimPhysics::raycast(scene, from.toFloat(), way, length - 0.05f, hit, self, true)) return true;
            return scene.isValid(hit.entity) && (hit.entity == target || (scene.isValid(target) && scene.isAncestor(target, hit.entity)));
        }

        std::string_view teamOf(const Scene& scene, EntityId e)
        {
            if (const auto* s = scene.registry().tryGet<SensesComponent>(e); s && !s->team.empty()) return s->team;
            if (const auto* n = scene.registry().tryGet<NoticeableComponent>(e); n && !n->team.empty()) return n->team;
            const auto* cc = scene.registry().tryGet<CharacterControllerComponent>(e);
            return cc && cc->enablePlayerInput ? std::string_view("player") : std::string_view{};
        }
        const TransformComponent& placeOf(const Scene& scene, EntityId e) { return scene.registry().get<TransformComponent>(e); }

        DVec3 eyesOf(const Scene& scene, EntityId e, const SensesComponent& s)
        {
            const TransformComponent& t = placeOf(scene, e);
            return t.worldPosition + DVec3(t.rotation.rotate(s.eyes));
        }
    }

    struct MindSystem::Impl
    {
        struct Target { EntityId e; std::string_view team; DVec3 place; Vec3 velocity; f32 height, visibility, steps; bool dead; };
        struct Noise { DVec3 place; f32 metres; EntityId from; };
        struct LoadedPlan { std::shared_ptr<const Plan> plan; std::string error; usize hash{ 0 }; u32 checked{ 0 }; };
        struct Mind
        {
            EntityId entity;
            u64 asset{ 0 };
            std::shared_ptr<const Plan> plan;
            std::vector<std::pair<std::string, Value>> facts;
            std::vector<Value> state;
            Thought now, look;             // what it does; the last look at the plan
            u32 step{ 0 };
            bool running{ false };
            f64 waitUntil{ -1.0 };         // of "wait" and "nothing"
            bool own{ false };             // the running task is one of these
            std::vector<f64> readyAt;
            f64 nextThink{ 0.0 };
            bool turn{ false };
            f64 turnSince{ 0.0 }, turnEnded{ -1e9 };
            std::string error, trouble, said;  // now; of the task that could not start; the last one in the log
            u32 troubleTask{ 0 };
            u64 planId{ 0 };
            std::vector<Event> history;
            u32 seen{ 0 };                 // the frame it was there last
        };
        struct Turns { EntityId enemy; std::string group; f64 next{ 0.0 }; };

        std::unordered_map<u64, std::unique_ptr<Mind>> minds;
        std::vector<Mind*> order;          // of this frame, by when they are due
        std::unordered_map<u64, LoadedPlan> plans;
        std::vector<Turns> turns;
        std::vector<Target> targets;
        std::vector<Noise> noises;
        struct Due { f64 when; EntityId e; };
        std::vector<Due> due;
        u32 frame{ 0 };

        entity::EntityRuntime* runtime{ nullptr };  // while update() runs
        Scene* scene{ nullptr };
        content::AssetDatabase* assets{ nullptr };
        MindStats* stats{ nullptr };
        MindSystem* system{ nullptr };

        [[nodiscard]] const Mind* find(EntityId e) const { const auto it = minds.find(e.pack()); return it == minds.end() ? nullptr : it->second.get(); }
        void tell(EntityId e, std::string_view what, std::initializer_list<entity::MessageValue> values) { runtime->send(e, e, runtime->declareMessage(what), values); }
        void remember(Mind& m, std::string text)
        {
            if (m.history.size() >= kHistory) m.history.erase(m.history.begin());
            m.history.push_back({ runtime->time(), std::move(text) });
        }

        // ---- senses -------------------------------------------------------------------------------------------------------
        void findTargets()
        {
            targets.clear();
            const auto add = [&](EntityId e, const CharacterControllerComponent* cc, const NoticeableComponent* n) {
                Target t{ e, {}, scene->transform(e).worldPosition, cc ? cc->velocity : Vec3{}, n ? n->height : (cc ? cc->height * 0.85f : 0.5f), n ? n->visibility : 1.0f, n ? n->steps : 1.0f, dead(*scene, e) };
                t.team = teamOf(*scene, e);
                if (!t.team.empty()) targets.push_back(t);
            };
            scene->registry().each<CharacterControllerComponent>([&](EntityId e, const CharacterControllerComponent& cc) { add(e, &cc, scene->registry().tryGet<NoticeableComponent>(e)); });
            scene->registry().each<NoticeableComponent>([&](EntityId e, const NoticeableComponent& n) { if (!scene->registry().has<CharacterControllerComponent>(e)) add(e, nullptr, &n); });
        }
        [[nodiscard]] const Target* target(EntityId e) const
        {
            const auto it = std::find_if(targets.begin(), targets.end(), [&](const Target& t) { return t.e == e; });
            return it == targets.end() ? nullptr : &*it;
        }

        void noticed(EntityId e, SensesComponent& s, Perceived& p)
        {
            p.awareness = 1.0f;
            if (p.noticed) return;
            p.noticed   = true;
            p.noticedAt = runtime->time();
            s.noiseTime = -1.0;  // it knows what it was
            tell(e, "noticed", { reflect::EntityRef{ scene->uuid(p.who) } });
            if (const auto it = minds.find(e.pack()); it != minds.end())
            {
                remember(*it->second, std::format("noticed {}", scene->name(p.who)));
                it->second->nextThink = 0.0;
            }
        }
        void heard(EntityId e, SensesComponent& s, const DVec3& place, EntityId from, f32 metres)
        {
            const f64 now = runtime->time();
            if (scene->isValid(from))
                for (Perceived& p : s.known) if (p.who == from && p.noticed) { p.place = place; p.since = now; p.lost = false; return; }
            const bool again = s.noiseTime >= 0.0 && now - s.noiseTime < 1.0;
            s.noise     = place;
            s.noiseTime = now;
            if (again) return;
            tell(e, "heardNoise", { place, reflect::EntityRef{ scene->isValid(from) ? scene->uuid(from) : 0 }, metres });
            if (const auto it = minds.find(e.pack()); it != minds.end()) remember(*it->second, "heard something");
        }

        void look(EntityId e, SensesComponent& s)
        {
            const f64 now = runtime->time();
            const f32 dt = s.lastLook < 0.0 ? 0.0f : static_cast<f32>((std::min)(now - s.lastLook, 1.0));
            s.lastLook = now;
            const TransformComponent& tr = scene->transform(e);
            const DVec3 eyes = eyesOf(*scene, e, s);
            const Vec3 ahead = tr.rotation.rotate({ 0, 0, 1 });
            ++s.turn;
            bool nearby = false;
            for (const Target& t : targets)
            {
                if (t.e == e || !lists(s.enemies, t.team)) continue;
                const f32 d = (t.place - tr.worldPosition).toFloat().length();
                auto it = std::find_if(s.known.begin(), s.known.end(), [&](const Perceived& p) { return p.who == t.e; });
                if (t.dead) { if (it != s.known.end()) drop(e, s, static_cast<usize>(it - s.known.begin()), true); continue; }
                const bool was = it != s.known.end() && it->noticed;
                nearby = nearby || d < s.sight * 1.5f;

                // Eyes: a wider look for somebody it already knows about.
                const f32 reach = s.sight * (was ? 1.3f : std::clamp(t.visibility, 0.0f, 2.0f));
                const DVec3 at = t.place + DVec3{ 0.0, static_cast<f64>(t.height * (s.turn & 1u ? 1.0f : 0.55f)), 0.0 };
                const Vec3 to = (at - eyes).toFloat();
                const f32 angle = (std::min)(was ? (std::max)(s.sightAngle, 200.0f) : s.sightAngle, 360.0f);
                const f32 flat = std::sqrt(to.x * to.x + to.z * to.z), forward = std::sqrt(ahead.x * ahead.x + ahead.z * ahead.z);
                const f32 facing = flat > 1e-3f && forward > 1e-3f ? (to.x * ahead.x + to.z * ahead.z) / (flat * forward) : 1.0f;
                const bool close = d < s.closeSight;
                bool visible = false;
                if (t.visibility > 0.0f && (close || (d < reach && (angle >= 360.0f || facing >= std::cos(angle * 0.5f * kDegToRad)))))
                {
                    ++stats->rays;
                    visible = open(*scene, eyes, at, e, t.e);
                    // One of head and chest may be hidden: somebody seen a moment ago is still there.
                    if (!visible && it != s.known.end() && it->visible)
                    {
                        ++stats->rays;
                        visible = open(*scene, eyes, t.place + DVec3{ 0.0, static_cast<f64>(t.height * (s.turn & 1u ? 0.55f : 1.0f)), 0.0 }, e, t.e);
                    }
                }
                if (it == s.known.end() && visible)
                {
                    Perceived p;
                    p.who = t.e;
                    s.known.push_back(p);
                    it = s.known.end() - 1;
                }
                if (it != s.known.end())
                {
                    Perceived& p = *it;
                    const bool before = p.visible;
                    p.visible = visible;
                    if (visible)
                    {
                        p.since    = now;
                        p.lost     = false;
                        p.velocity = t.velocity;
                        const f32 part = std::clamp(d / (std::max)(s.sight, 0.1f), 0.0f, 1.0f);
                        p.awareness += close ? 1.0f : dt / (std::max)(s.noticeSeconds, 0.01f) * (part < 0.5f ? 4.0f - 6.0f * part : 1.6f - 1.2f * part);
                        if (p.awareness >= 1.0f) noticed(e, s, p);
                    }
                    else if (!p.noticed) p.awareness -= dt / 3.0f;
                    if (visible || now - p.since < kFollow) p.place = t.place;
                    else if (p.noticed && !p.lost)
                    {
                        p.lost = true;
                        tell(e, "lostSight", { reflect::EntityRef{ scene->uuid(p.who) } });
                    }
                    (void)before;
                }

                // Ears: steps.
                const f32 speed = std::sqrt(t.velocity.x * t.velocity.x + t.velocity.z * t.velocity.z);
                const f32 loud = speed > kQuietSpeed ? speed * kStepNoise * t.steps * s.hearing : 0.0f;
                if (!visible && d < loud)
                {
                    bool hears = d < loud * 0.5f;
                    if (!hears) { ++stats->rays; hears = open(*scene, eyes, t.place + DVec3{ 0.0, 0.3, 0.0 }, e, t.e); }
                    if (hears) heard(e, s, t.place, t.e, loud);
                }
            }

            for (usize i = s.known.size(); i-- > 0;)
            {
                Perceived& p = s.known[i];
                if (!scene->isValid(p.who) || (!p.noticed && p.awareness <= 0.0f)) drop(e, s, i, false);
                else if (p.noticed && !p.visible && now - p.since > static_cast<f64>(s.memory)) drop(e, s, i, true);
                else if (!target(p.who) && p.noticed && now - p.since > static_cast<f64>(s.memory)) drop(e, s, i, true);
            }
            if (s.noiseTime >= 0.0 && now - s.noiseTime > static_cast<f64>(s.memory)) s.noiseTime = -1.0;

            // The one it minds most: seen, then near; it does not change its mind for a small difference.
            EntityId best = ecs::kNullEntity;
            f32 score = 1e30f;
            for (const Perceived& p : s.known)
            {
                if (!p.noticed) continue;
                const f32 v = (p.place - tr.worldPosition).toFloat().length() * (p.visible ? 1.0f : 2.0f) * (p.who == s.enemy ? 0.7f : 1.0f);
                if (v < score) { score = v; best = p.who; }
            }
            s.enemy    = best;
            s.nextLook = now + (nearby || !s.known.empty() ? 0.1 : 0.3);
        }

        void drop(EntityId e, SensesComponent& s, usize i, bool say)
        {
            const Perceived p = s.known[i];
            s.known.erase(s.known.begin() + static_cast<std::ptrdiff_t>(i));
            if (s.enemy == p.who) s.enemy = ecs::kNullEntity;
            if (!say || !p.noticed) return;
            tell(e, "forgot", { reflect::EntityRef{ scene->isValid(p.who) ? scene->uuid(p.who) : 0 } });
            if (const auto it = minds.find(e.pack()); it != minds.end()) { remember(*it->second, std::format("gave up on {}", scene->isValid(p.who) ? scene->name(p.who) : "?")); it->second->nextThink = 0.0; }
        }

        void sense()
        {
            due.clear();
            scene->registry().each<SensesComponent>([&](EntityId e, SensesComponent& s) {
                ++stats->senses;
                if (!s.enabled || runtime->asleep(e)) return;
                if (s.nextLook < 0.0) s.nextLook = runtime->time() + 0.1 * static_cast<f64>(stats->senses % 6) / 6.0;  // not all in one frame
                due.push_back({ s.nextLook, e });
            });
            if (due.empty()) { noises.clear(); return; }
            findTargets();
            for (const Noise& n : noises)
            {
                ++stats->noises;
                const Target* maker = target(n.from);
                for (const Due& d : due)
                {
                    auto& s = scene->registry().get<SensesComponent>(d.e);
                    if (d.e == n.from || (maker && !maker->team.empty() && maker->team == s.team)) continue;
                    const f32 away = (n.place - scene->transform(d.e).worldPosition).toFloat().length(), reach = n.metres * s.hearing;
                    if (away >= reach || dead(*scene, d.e)) continue;
                    if (away > reach * 0.5f) { ++stats->rays; if (!open(*scene, eyesOf(*scene, d.e, s), n.place + DVec3{ 0.0, 0.3, 0.0 }, d.e, n.from)) continue; }
                    heard(d.e, s, n.place, n.from, n.metres);
                }
            }
            noises.clear();
            std::sort(due.begin(), due.end(), [](const Due& a, const Due& b) { return a.when != b.when ? a.when < b.when : a.e.index < b.e.index; });
            for (const Due& d : due)
            {
                if (d.when > runtime->time()) break;
                if (stats->rays >= system->settings.raysPerFrame) { ++stats->late; continue; }
                auto& s = scene->registry().get<SensesComponent>(d.e);
                if (dead(*scene, d.e)) { s.known.clear(); s.enemy = ecs::kNullEntity; s.noiseTime = -1.0; s.nextLook = runtime->time() + 0.3; continue; }
                look(d.e, s);
            }
        }

        // ---- groups -------------------------------------------------------------------------------------------------------
        template <typename F>
        void eachOfGroup(const Mind& m, const MindComponent& c, F&& fn)
        {
            if (c.group.empty()) return;
            for (Mind* o : order)
            {
                if (o == &m) continue;
                const auto* oc = scene->registry().tryGet<MindComponent>(o->entity);
                if (oc && oc->group == c.group) fn(*o, *oc);
            }
        }

        // Takes over what the others know.
        void listen(Mind& m, const MindComponent& c)
        {
            auto* s = scene->registry().tryGet<SensesComponent>(m.entity);
            if (!s || !s->enabled) return;
            const f64 now = runtime->time();
            const DVec3 here = scene->transform(m.entity).worldPosition;
            eachOfGroup(m, c, [&](Mind& o, const MindComponent&) {
                const auto* os = scene->registry().tryGet<SensesComponent>(o.entity);
                if (!os || (scene->transform(o.entity).worldPosition - here).toFloat().length() > c.tellDistance || dead(*scene, o.entity)) return;
                for (const Perceived& p : os->known)
                {
                    if (!p.noticed || now - p.noticedAt < kTellAfter || !scene->isValid(p.who) || now - p.since > static_cast<f64>(s->memory) || dead(*scene, p.who)) continue;
                    auto it = std::find_if(s->known.begin(), s->known.end(), [&](const Perceived& x) { return x.who == p.who; });
                    if (it == s->known.end())
                    {
                        Perceived mine;
                        mine.who = p.who;
                        s->known.push_back(mine);
                        it = s->known.end() - 1;
                    }
                    if (p.since > it->since || !it->noticed) { it->place = p.place; it->velocity = p.velocity; it->since = p.since; }
                    if (!it->noticed) noticed(m.entity, *s, *it);
                    if (!scene->isValid(s->enemy)) s->enemy = p.who;
                }
            });
        }

        [[nodiscard]] bool wantsTurn(const Mind& m, const SensesComponent& s) const
        {
            if (!m.plan || !m.plan->usesTurns || !scene->isValid(s.enemy) || dead(*scene, m.entity)) return false;
            const f64 now = runtime->time();
            for (const Perceived& p : s.known) if (p.who == s.enemy && now - p.since > 1.0) return false;  // it has to know where
            for (usize i = 0; i < m.plan->tasks.size(); ++i) if (m.plan->tasks[i].usesTurn && now >= m.readyAt[i]) return true;
            return false;
        }
        [[nodiscard]] static bool planned(const Mind& m)  // a task that needs the turn is running or comes later
        {
            for (usize i = m.step; i < m.now.steps.size(); ++i) if (m.plan->tasks[m.now.steps[i]].usesTurn) return true;
            return false;
        }

        void giveTurns()
        {
            const f64 now = runtime->time();
            for (Mind* m : order)
            {
                if (!m->turn) continue;
                const auto* s = scene->registry().tryGet<SensesComponent>(m->entity);
                const bool used = planned(*m);
                if (s && scene->isValid(s->enemy) && !dead(*scene, m->entity) && (used ? now - m->turnSince < 12.0 || m->running && m->plan->tasks[m->now.steps[m->step]].usesTurn : now - m->turnSince < kTurnUnused)) continue;
                endTurn(*m);
            }
            for (Mind* m : order)
            {
                const auto* c = scene->registry().tryGet<MindComponent>(m->entity);
                const auto* s = scene->registry().tryGet<SensesComponent>(m->entity);
                if (!c || !s || c->group.empty() || m->turn || !wantsTurn(*m, *s)) continue;
                Turns& t = turnsOf(s->enemy, c->group);
                if (now < t.next) continue;
                i32 taken = 0;
                Mind* best = nullptr;
                f64 score = -1e30;
                for (Mind* o : order)
                {
                    const auto* oc = scene->registry().tryGet<MindComponent>(o->entity);
                    const auto* os = scene->registry().tryGet<SensesComponent>(o->entity);
                    if (!oc || !os || oc->group != c->group || os->enemy != s->enemy) continue;
                    if (o->turn) { ++taken; continue; }
                    if (!wantsTurn(*o, *os)) continue;
                    // Who has waited longest, and is near.
                    const f64 v = (std::min)(now - o->turnEnded, 20.0) * 0.6 - static_cast<f64>((scene->transform(o->entity).worldPosition - scene->transform(s->enemy).worldPosition).toFloat().length());
                    if (v > score) { score = v; best = o; }
                }
                if (taken >= (std::max)(c->attackers, 1) || !best) continue;
                best->turn      = true;
                best->turnSince = now;
                best->nextThink = 0.0;
                t.next          = now + static_cast<f64>(c->attackPause);
            }
        }
        Turns& turnsOf(EntityId enemy, const std::string& group)
        {
            for (Turns& t : turns) if (t.enemy == enemy && t.group == group) return t;
            return turns.emplace_back(Turns{ enemy, group });
        }
        void endTurn(Mind& m)
        {
            if (!m.turn) return;
            m.turn      = false;
            m.turnEnded = runtime->time();
            const auto* c = scene->registry().tryGet<MindComponent>(m.entity);
            const auto* s = scene->registry().tryGet<SensesComponent>(m.entity);
            if (c && s && !c->group.empty() && scene->isValid(s->enemy)) { Turns& t = turnsOf(s->enemy, c->group); t.next = (std::max)(t.next, m.turnEnded + static_cast<f64>(c->attackPause)); }
        }

        // ---- deciding -----------------------------------------------------------------------------------------------------
        const LoadedPlan& planOf(u64 asset)
        {
            LoadedPlan& l = plans[asset];
            if (l.checked != 0 && frame - l.checked < 30) return l;
            const bool first = l.checked == 0;
            l.checked = frame;
            const content::ScriptAsset* a = assets->script(asset);
            const usize hash = a ? std::hash<std::string>{}(a->source) : 0;
            if (!first && hash == l.hash) return l;
            l.hash = hash;
            std::string error;
            auto plan = a ? readPlan(a->source, error) : nullptr;
            if (!a) error = "there is no such plan";
            l.error = error;
            if (plan) { auto named = std::make_shared<Plan>(*plan); named->path = a->path; l.plan = std::move(named); }
            else ACH_LOG_WARN("Mind", "{}: {}{}", a ? a->path : std::string("?"), error, l.plan ? " (the last version stays in use)" : "");
            return l;
        }

        bool ask(const Mind& m, const PlanExpr& e, std::span<const Value> state, Value& out, std::string& error)
        {
            for (usize i = 0; i < e.inputs.size(); ++i) e.code->set(static_cast<u32>(i), state[e.inputs[i]]);
            script::Expression::Around around{ scene, assets, runtime, nullptr, runtime->time() };
            around.self = m.entity;
            if (e.code->evaluate(around, out)) return true;
            error = std::format("'{}': {}", e.text, e.code->error());
            return false;
        }

        void look(Mind& m)  // the values its conditions ask for
        {
            const f64 now = runtime->time();
            const auto* s = scene->registry().tryGet<SensesComponent>(m.entity);
            const auto* c = scene->registry().tryGet<MindComponent>(m.entity);
            const Perceived* p = nullptr;
            if (s) for (const Perceived& k : s->known) if (k.who == s->enemy && k.noticed) p = &k;
            m.state.resize(m.plan->names.size());
            m.state[0] = p ? Value(p->who) : Value{};
            m.state[1] = Value(p && p->visible);
            m.state[2] = Value(p ? static_cast<f64>((p->place - scene->transform(m.entity).worldPosition).toFloat().length()) : 1e6);
            m.state[3] = Value(p ? now - p->since : 1e6);
            m.state[4] = Value(s && s->noiseTime >= 0.0);
            m.state[5] = Value(m.turn || (c && c->group.empty()));
            u32 members = 1;
            if (c) eachOfGroup(m, *c, [&](Mind& o, const MindComponent&) { if (!dead(*scene, o.entity)) ++members; });
            m.state[6] = Value(members);
            const entity::EntityContext ctx = runtime->contextOf(m.entity);
            const script::ScriptHost host{ scene, assets };
            for (usize i = std::size(kBuiltin); i < m.plan->names.size(); ++i)
            {
                const std::string& name = m.plan->names[i];
                m.state[i] = Value{};
                const auto f = std::find_if(m.facts.begin(), m.facts.end(), [&](const auto& x) { return x.first == name; });
                if (f != m.facts.end()) { m.state[i] = f->second; continue; }
                entity::MessageValue v;
                for (const entity::EntityLogic* l = runtime->logicOf(m.entity); l; l = l->below.get()) if (l->read(ctx, name, v)) { m.state[i] = script::fromMessage(host, v); break; }
            }
        }

        void stop(Mind& m, const char* how)
        {
            if (!m.running) return;
            const u32 task = m.now.steps[m.step];
            const PlanTask& t = m.plan->tasks[task];
            m.running = false;
            entity::EntityContext ctx = runtime->contextOf(m.entity);
            for (entity::EntityLogic* l = m.own ? nullptr : runtime->logicOf(m.entity); l; l = l->below.get()) if (l->endTask(ctx, t.name, how)) break;
            const f64 now = runtime->time();
            f64 rest = 0.0;
            if (Value v; t.rests.code && ask(m, t.rests, m.state, v, m.error)) rest = (std::max)(0.0, v.toNumber());
            const bool failed = how == std::string_view("failed");
            if (failed) rest = (std::max)(rest, kFailRest);
            m.readyAt[task] = now + rest;
            if (t.usesTurn) endTurn(m);
            if (failed) remember(m, std::format("{} failed", t.name));
        }
        void drop(Mind& m, const char* how)
        {
            stop(m, how);
            m.now.steps.clear();
            m.now.way.clear();
            m.step = 0;
        }

        // Once per message, not at every try.
        void complain(Mind& m, const std::string& what)
        {
            m.error = what;
            if (m.said == what) return;
            m.said = what;
            remember(m, what);
            ACH_LOG_WARN("Mind", "{} ({}): {}", scene->name(m.entity), m.plan->path, what);
        }

        void start(Mind& m)
        {
            const PlanTask& t = m.plan->tasks[m.now.steps[m.step]];
            m.running   = true;
            m.own       = false;
            m.waitUntil = -1.0;
            std::vector<Value> args(t.args.size());
            for (usize i = 0; i < args.size(); ++i) (void)ask(m, t.args[i], m.state, args[i], m.error);
            if (t.function == "wait" || t.function == "nothing")
            {
                m.own       = true;
                m.waitUntil = t.function == "wait" && !args.empty() ? runtime->time() + args[0].toNumber() : 1e300;
                return;
            }
            const script::ScriptHost host{ scene, assets };
            entity::MessageValue values[4];
            for (usize i = 0; i < args.size(); ++i) values[i] = script::toMessage(host, args[i]);
            entity::EntityContext ctx = runtime->contextOf(m.entity);
            for (entity::EntityLogic* l = runtime->logicOf(m.entity); l; l = l->below.get())
                if (l->beginTask(ctx, t.function, { values, args.size() }))
                {
                    if (m.troubleTask == m.now.steps[m.step]) m.trouble.clear();
                    return;
                }
            m.troubleTask = m.now.steps[m.step];
            m.trouble     = std::format("'{}' calls {}(), but there is no such function in its script", t.name, t.function);
            complain(m, m.trouble);
            m.own   = true;  // nobody to ask
            m.waitUntil = -2.0;
        }

        [[nodiscard]] TaskState state(const Mind& m) const
        {
            if (m.own) return m.waitUntil < -1.5 ? TaskState::Failed : (runtime->time() >= m.waitUntil ? TaskState::Done : TaskState::Running);
            for (const entity::EntityLogic* l = runtime->logicOf(m.entity); l; l = l->below.get()) if (const TaskState s = l->taskState(); s != TaskState::None) return s;
            return TaskState::Failed;  // its code was exchanged meanwhile
        }

        void consider(Mind& m)
        {
            ++stats->thoughts;
            const f64 now = runtime->time();
            look(m);
            m.error = m.trouble;  // stays until that task works
            const std::function<bool(u32)> ready = [&](u32 t) { return now >= m.readyAt[t] || (m.running && m.now.steps[m.step] == t); };
            const std::function<bool(const PlanExpr&, std::span<const Value>, Value&)> asked = [&](const PlanExpr& e, std::span<const Value> st, Value& out) { return ask(m, e, st, out, m.error); };
            const bool idle = m.now.steps.empty();
            if (!idle && m.running)
                if (const PlanTask& t = m.plan->tasks[m.now.steps[m.step]]; t.holds.code)
                    if (Value v; ask(m, t.holds, m.state, v, m.error) && !v.truthy()) { remember(m, std::format("{} ends: not '{}'", t.name, t.holds.text)); drop(m, "stopped"); }
            think(*m.plan, m.state, ready, asked, m.look, system->m_explained == m.entity);
            if (m.look.tooLong) m.error = "this plan does not come to an end";
            if (!m.error.empty()) complain(m, std::string(m.error));

            if (!m.now.steps.empty())
            {
                if (m.look.way == m.now.way) return;                                    // still the same
                if (m.running && m.plan->tasks[m.now.steps[m.step]].finishes) return;
                const bool better = !m.look.steps.empty() && std::lexicographical_compare(m.look.way.begin(), m.look.way.end(), m.now.way.begin(), m.now.way.end());
                // The first task goes as soon as its reason is gone. Later ones are the end of something it has begun.
                if (!better && m.step > 0) return;
                drop(m, "stopped");
            }
            if (m.look.steps.empty()) return;
            m.now  = m.look;
            m.step = 0;
            std::string names;
            for (const u32 s : m.now.steps) names += (names.empty() ? "" : ", ") + m.plan->tasks[s].name;
            remember(m, std::format("{} ({})", names, m.now.why));
        }

        void run(Mind& m, bool mayThink)
        {
            if (mayThink) consider(m);
            for (u32 i = 0; i < kStartsPerFrame; ++i)
            {
                if (m.now.steps.empty()) return;
                if (!m.running) start(m);
                const TaskState s = state(m);
                if (s == TaskState::Running) return;
                stop(m, s == TaskState::Done ? "done" : "failed");
                if (s != TaskState::Done) { drop(m, "failed"); m.nextThink = 0.0; return; }  // thinks again in the next frame
                if (++m.step < m.now.steps.size()) { look(m); continue; }
                m.now.steps.clear();
                m.now.way.clear();
                m.step = 0;
                if (!scene->isValid(m.entity)) return;
                consider(m);
            }
        }

        void decide()
        {
            const f64 now = runtime->time();
            order.clear();
            scene->registry().each<MindComponent>([&](EntityId e, const MindComponent& c) {
                ++stats->minds;
                std::unique_ptr<Mind>& slot = minds[e.pack()];
                if (!slot) { slot = std::make_unique<Mind>(); slot->entity = e; slot->nextThink = now + static_cast<f64>(c.thinkInterval) * static_cast<f64>(stats->minds % 8) / 8.0; }
                Mind& m = *slot;
                m.seen = frame;
                if (!c.enabled || !c.plan.isValid() || runtime->asleep(e) || !runtime->logicOf(e) || dead(*scene, e))
                {
                    if (m.plan) { drop(m, "stopped"); endTurn(m); }
                    return;
                }
                const LoadedPlan& p = planOf(c.plan.id);
                m.planId = c.plan.id;
                if (p.plan != m.plan)
                {
                    if (m.plan) drop(m, "stopped");
                    m.plan = p.plan;
                    m.trouble.clear();
                    m.said.clear();
                    m.readyAt.assign(m.plan ? m.plan->tasks.size() : 0, -1.0);
                }
                m.error = m.plan ? m.error : p.error;
                if (m.plan) order.push_back(&m);
            });
            std::erase_if(minds, [&](const auto& x) { return x.second->seen != frame; });
            std::sort(order.begin(), order.end(), [](const Mind* a, const Mind* b) { return a->nextThink != b->nextThink ? a->nextThink < b->nextThink : a->entity.index < b->entity.index; });
            std::erase_if(turns, [&](const Turns& t) { return !scene->isValid(t.enemy); });
            giveTurns();
            for (Mind* m : order)
            {
                if (!scene->isValid(m->entity)) continue;
                const auto* c = scene->registry().tryGet<MindComponent>(m->entity);
                if (!c) continue;
                bool now_ = m->nextThink <= now;
                if (now_ && stats->thoughts >= system->settings.thoughtsPerFrame) { now_ = false; ++stats->late; }
                if (now_) { m->nextThink = now + static_cast<f64>((std::max)(c->thinkInterval, 0.02f)); listen(*m, *c); }
                run(*m, now_);
            }
        }
    };

    MindSystem::MindSystem() : m_impl(std::make_unique<Impl>()) { m_impl->system = this; m_impl->stats = &m_stats; }
    MindSystem::~MindSystem() = default;

    void MindSystem::reset()
    {
        places.reset();
        m_impl->minds.clear();
        m_impl->order.clear();
        m_impl->turns.clear();
        m_impl->noises.clear();
        m_impl->plans.clear();
        m_explained = ecs::kNullEntity;
        m_stats = {};
    }

    void MindSystem::update(entity::EntityRuntime& runtime, Scene& scene, content::AssetDatabase& assets, f32 dt, std::span<const entity::Viewer> viewers)
    {
        m_stats = {};
        if (!settings.enabled || dt <= 0.0f) return;
        const auto begin = std::chrono::steady_clock::now();
        const auto since = [&] { return std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - begin).count(); };
        m_impl->runtime = &runtime;
        m_impl->scene   = &scene;
        m_impl->assets  = &assets;
        ++m_impl->frame;
        m_impl->sense();
        m_stats.senseMs = since();
        m_impl->decide();
        m_stats.milliseconds = since();
        places.watch = m_explained;
        places.update(runtime, scene, assets, viewers, dt);  // T26.5
        m_impl->runtime = nullptr;
    }

    // ---- for scripts ------------------------------------------------------------------------------------------------------
    void MindSystem::noise(const DVec3& place, f32 metres, EntityId from) { if (settings.enabled && metres > 0.0f && m_impl->noises.size() < 256) m_impl->noises.push_back({ place, metres, from }); }

    void MindSystem::know(EntityId e, std::string_view name, const Value& value)
    {
        const auto it = m_impl->minds.find(e.pack());
        if (it == m_impl->minds.end())
        {
            auto fresh = std::make_unique<Impl::Mind>();  // on start() comes before its first thought
            fresh->entity = e;
            fresh->seen   = m_impl->frame;
            fresh->facts.emplace_back(name, value);
            m_impl->minds.emplace(e.pack(), std::move(fresh));
            return;
        }
        auto& facts = it->second->facts;
        const auto f = std::find_if(facts.begin(), facts.end(), [&](const auto& x) { return x.first == name; });
        if (f == facts.end()) facts.emplace_back(name, value);
        else if (value.isNil()) facts.erase(f);
        else f->second = value;
    }
    Value MindSystem::known(EntityId e, std::string_view name) const
    {
        const Impl::Mind* x = m_impl->find(e);
        if (x) for (const auto& f : x->facts) if (f.first == name) return f.second;
        return {};
    }

    void MindSystem::alert(Scene& scene, EntityId e, EntityId enemy, f64 now)
    {
        auto* s = scene.registry().tryGet<SensesComponent>(e);
        if (!s || !scene.isValid(enemy) || enemy == e || dead(scene, enemy) || sameTeam(scene, e, enemy)) return;
        auto it = std::find_if(s->known.begin(), s->known.end(), [&](const Perceived& p) { return p.who == enemy; });
        if (it == s->known.end()) { Perceived p; p.who = enemy; s->known.push_back(p); it = s->known.end() - 1; }
        it->place     = placeOf(scene, enemy).worldPosition;
        it->since     = now;
        it->lost      = false;
        it->awareness = 1.0f;
        if (!it->noticed) { it->noticed = true; it->noticedAt = now; }
        s->enemy = enemy;
        if (const auto mind = m_impl->minds.find(e.pack()); mind != m_impl->minds.end()) mind->second->nextThink = 0.0;
    }
    void MindSystem::forget(Scene& scene, EntityId e, EntityId whom)
    {
        auto* s = scene.registry().tryGet<SensesComponent>(e);
        if (!s) return;
        std::erase_if(s->known, [&](const Perceived& p) { return !whom || p.who == whom; });
        if (!whom) s->noiseTime = -1.0;
        if (!whom || s->enemy == whom) s->enemy = ecs::kNullEntity;
    }

    bool MindSystem::sameTeam(const Scene& scene, EntityId a, EntityId b)
    {
        const std::string_view team = teamOf(scene, a);
        return !team.empty() && team == teamOf(scene, b);
    }

    bool MindSystem::canSee(const Scene& scene, EntityId e, EntityId target) const
    {
        if (!scene.isValid(e) || !scene.isValid(target)) return false;
        const auto* s = scene.registry().tryGet<SensesComponent>(e);
        const auto* n = scene.registry().tryGet<NoticeableComponent>(target);
        const auto* cc = scene.registry().tryGet<CharacterControllerComponent>(target);
        const f32 height = n ? n->height : (cc ? cc->height * 0.85f : 0.5f);
        const DVec3 eyes = s ? eyesOf(scene, e, *s) : placeOf(scene, e).worldPosition + DVec3{ 0.0, 1.5, 0.0 };
        return open(scene, eyes, placeOf(scene, target).worldPosition + DVec3{ 0.0, static_cast<f64>(height), 0.0 }, e, target);
    }

    std::vector<EntityId> MindSystem::group(const Scene& scene, EntityId e) const
    {
        std::vector<EntityId> out{ e };
        const auto* c = scene.isValid(e) ? scene.registry().tryGet<MindComponent>(e) : nullptr;
        if (!c || c->group.empty()) return out;
        scene.registry().each<MindComponent>([&](EntityId o, const MindComponent& oc) { if (o != e && oc.group == c->group && !dead(const_cast<Scene&>(scene), o)) out.push_back(o); });
        return out;
    }

    DVec3 MindSystem::circleSpot(const Scene& scene, EntityId e, f32 metres) const
    {
        const DVec3 here = placeOf(scene, e).worldPosition;
        const auto* s = scene.registry().tryGet<SensesComponent>(e);
        const Perceived* p = nullptr;
        if (s) for (const Perceived& k : s->known) if (k.who == s->enemy) p = &k;
        if (!p) return here;
        // Everybody goes to the place next to it: sorted by angle, then turned so that all together walk least.
        struct At { f64 angle; EntityId e; };
        std::vector<At> all;
        for (const EntityId o : group(scene, e))
        {
            const auto* os = scene.registry().tryGet<SensesComponent>(o);
            if (!os || os->enemy != s->enemy) continue;
            const DVec3 d = placeOf(scene, o).worldPosition - p->place;
            all.push_back({ std::atan2(d.x, d.z), o });
        }
        std::sort(all.begin(), all.end(), [](const At& a, const At& b) { return a.angle != b.angle ? a.angle < b.angle : a.e.index < b.e.index; });
        const f64 part = 2.0 * 3.14159265358979 / static_cast<f64>(all.size());
        f64 x = 0.0, y = 0.0;
        for (usize i = 0; i < all.size(); ++i) { const f64 off = all[i].angle - part * static_cast<f64>(i); x += std::cos(off); y += std::sin(off); }
        const f64 turned = std::atan2(y, x);
        for (usize i = 0; i < all.size(); ++i)
            if (all[i].e == e) { const f64 a = turned + part * static_cast<f64>(i); return p->place + DVec3{ std::sin(a) * static_cast<f64>(metres), 0.0, std::cos(a) * static_cast<f64>(metres) }; }
        return here;
    }

    std::string MindSystem::task(EntityId e) const
    {
        const Impl::Mind* x = m_impl->find(e);
        return x && x->plan && x->running ? x->plan->tasks[x->now.steps[x->step]].name : std::string{};
    }

    // ---- why --------------------------------------------------------------------------------------------------------------
    bool MindSystem::why(EntityId e, Why& out) const
    {
        const Impl::Mind* x = m_impl->find(e);
        if (!x) return false;
        out = {};
        out.error   = x->error;
        if (const auto p = m_impl->plans.find(x->planId); p != m_impl->plans.end() && !p->second.error.empty()) out.error = p->second.error;  // an older version runs on
        out.history = x->history;
        out.turn    = x->turn;
        if (!x->plan) return true;
        out.plan   = x->plan->path;
        out.task   = task(e);
        out.reason = x->now.why;
        for (usize i = x->step + 1; i < x->now.steps.size(); ++i) out.next.push_back(x->plan->tasks[x->now.steps[i]].name);
        if (m_explained == e) out.lines = x->look.lines;
        for (usize i = 0; i < x->state.size(); ++i) out.values.emplace_back(x->plan->names[i], i == 0 && x->state[0].isNil() ? "nobody" : ((i == 2 || i == 3) && x->state[i].toNumber() >= 1e6 ? "-" : x->state[i].toString()));
        return true;
    }

    void MindSystem::debug(const Scene& scene, EntityId selected, std::vector<DebugLine>& lines, std::vector<DebugText>& texts) const
    {
        constexpr u32 kCone = 0xA0FFFFFFu, kSees = 0xFF4040FFu, kKnows = 0xFF20A0FFu, kNoise = 0xFFFFC040u, kSpot = 0xC060FF60u;
        const auto cross = [&](const DVec3& p, u32 color) {
            lines.push_back({ p + DVec3{ -0.3, 0.05, 0 }, p + DVec3{ 0.3, 0.05, 0 }, color });
            lines.push_back({ p + DVec3{ 0, 0.05, -0.3 }, p + DVec3{ 0, 0.05, 0.3 }, color });
            lines.push_back({ p + DVec3{ 0, 0.05, 0 }, p + DVec3{ 0, 1.6, 0 }, color });
        };
        scene.registry().each<SensesComponent>([&](EntityId e, const SensesComponent& s) {
            if (!s.enabled || dead(const_cast<Scene&>(scene), e)) return;
            const TransformComponent& tr = placeOf(scene, e);
            const DVec3 eyes = eyesOf(scene, e, s);
            const Vec3 ahead = tr.rotation.rotate({ 0, 0, 1 });
            const f32 yaw = std::atan2(ahead.x, ahead.z), half = (std::min)(s.sightAngle, 360.0f) * 0.5f * kDegToRad;
            const u32 parts = e == selected ? 24 : 8;
            const auto rim = [&](f32 part) { const f32 a = yaw - half + 2.0f * half * part; return DVec3{ eyes.x + static_cast<f64>(std::sin(a) * s.sight), eyes.y, eyes.z + static_cast<f64>(std::cos(a) * s.sight) }; };
            if (e == selected || s.known.empty())
            {
                for (u32 i = 0; i < parts; ++i) lines.push_back({ rim(static_cast<f32>(i) / parts), rim(static_cast<f32>(i + 1) / parts), kCone });
                if (s.sightAngle < 360.0f) { lines.push_back({ eyes, rim(0.0f), kCone }); lines.push_back({ eyes, rim(1.0f), kCone }); }
            }
            for (const Perceived& p : s.known)
            {
                if (p.visible) lines.push_back({ eyes, p.place + DVec3{ 0, 1.0, 0 }, p.noticed ? kSees : kCone });
                else if (p.noticed) { cross(p.place, kKnows); lines.push_back({ eyes, p.place + DVec3{ 0, 1.0, 0 }, kKnows }); }
            }
            if (s.noiseTime >= 0.0) cross(s.noise, kNoise);
            if (e == selected)  // T26.5: its last question for a place: red did not hold, green was taken, white was not tried
                for (const PlaceSystem::Tried& p : places.lastTried(e))
                {
                    const u32 color = p.how == PlaceSystem::Tried::How::Taken ? 0xFF40FF40u : p.how == PlaceSystem::Tried::How::No ? 0xE04040FFu : 0x80FFFFFFu;
                    lines.push_back({ p.at + DVec3{ 0, 0.05, 0 }, p.at + DVec3{ 0, 0.25 + 0.6 * static_cast<f64>((std::max)(p.value, 0.0f)), 0 }, color });
                    if (p.how == PlaceSystem::Tried::How::Taken) cross(p.at, color);
                }
            if (const Impl::Mind* x = m_impl->find(e); x && x->plan)
            {
                if (e == selected && scene.isValid(s.enemy)) cross(circleSpot(scene, e, 5.0f), kSpot);
                const std::string now = task(e);
                if (!now.empty()) texts.push_back({ tr.worldPosition + DVec3{ 0, 2.05, 0 }, x->turn ? now + " (its turn)" : now, x->turn ? kSees : 0xFFFFFFFFu });
            }
        });
    }
}
