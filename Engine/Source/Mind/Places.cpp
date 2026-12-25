// T26.5 (see Places.h).
#include <Acheron/Entity/EntityRuntime.h>
#include <Acheron/Mind/Mind.h>
#include <Acheron/Mind/Places.h>
#include <Acheron/Physics/SimPhysics.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/LookZones.h>
#include <Acheron/World/Navigation.h>
#include <Acheron/World/Scene.h>
#include <Acheron/World/Terrain.h>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <deque>
#include <format>
#include <map>
#include <unordered_map>

namespace acheron::mind
{
    using namespace world;

    namespace
    {
        constexpr u32 kMostRays = 72, kMostPaths = 12;  // of one question; then the best ones did not hold and it has no answer

        const TransformComponent& at(const Scene& scene, EntityId e) { return scene.registry().get<TransformComponent>(e); }
        f64 flat(const DVec3& a, const DVec3& b) { return std::hypot(a.x - b.x, a.z - b.z); }
        Vec3 aheadOf(const Scene& scene, EntityId e)
        {
            const Vec3 a = at(scene, e).world.transformVector({ 0, 0, 1 });
            const Vec3 f{ a.x, 0.0f, a.z };
            return f.lengthSq() > 1e-8f ? f.normalized() : Vec3{ 0, 0, 1 };
        }
        bool dead(Scene& scene, EntityId e)
        {
            auto* a = scene.registry().tryGet<AttributesComponent>(e);
            return a && attributeMost(*a, "health") > 0.0f && attributeValue(*a, "health", 1.0f) <= 0.0f;
        }
        bool walksAbout(const Scene& scene, EntityId e)
        {
            for (; scene.isValid(e); e = scene.parentOf(e)) if (scene.registry().tryGet<CharacterControllerComponent>(e)) return true;
            return false;
        }
        // What is solid between two places and stays there: metres to it, or -1. Nobody hides behind somebody who walks away.
        f32 between(const Scene& scene, const DVec3& from, const DVec3& to, EntityId self, EntityId target)
        {
            const Vec3 way = (to - from).toFloat();
            const f32 length = way.length();
            if (length < 0.05f) return -1.0f;
            const Vec3 ahead = way * (1.0f / length);
            f32 begin = 0.0f;
            for (u32 people = 0; people < 4 && begin < length - 0.05f; ++people)
            {
                physics::RayHit hit{};
                if (!physics::SimPhysics::raycast(scene, from.toFloat() + ahead * begin, ahead, length - 0.05f - begin, hit, self, true)) return -1.0f;
                if (scene.isValid(hit.entity) && (hit.entity == target || (scene.isValid(target) && scene.isAncestor(target, hit.entity)))) return -1.0f;
                if (!walksAbout(scene, hit.entity)) return begin + hit.distance;
                begin += hit.distance + 0.7f;  // through them
            }
            return -1.0f;
        }
        bool onGround(const Scene& scene, const DVec3& where, f32 aside, DVec3& out)
        {
            if (const Navigation* nav = activeNavigation(scene); nav && nav->enabled && nav->stats().tiles > 0) return nav->onGround(where, aside, 3.0f, 3.0f, out);
            f32 h = 0.0f;
            Vec3 n{};
            out = where;
            if (groundFor(scene, where, h, n) && h > kNoGround) out.y = h;
            return true;
        }
        f32 chance(u32 seed) { u32 x = seed * 747796405u + 2891336453u; x = ((x >> ((x >> 28) + 4u)) ^ x) * 277803737u; return static_cast<f32>(((x >> 22) ^ x) >> 8) / 16777216.0f; }

        std::vector<std::string_view> wordsOf(std::string_view text)
        {
            std::vector<std::string_view> out;
            for (usize i = 0; i < text.size();)
            {
                while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '\n' || text[i] == '\r' || text[i] == ',')) ++i;
                const usize a = i;
                while (i < text.size() && !(text[i] == ' ' || text[i] == '\t' || text[i] == '\n' || text[i] == '\r' || text[i] == ',')) ++i;
                if (i > a) out.push_back(text.substr(a, i - a));
            }
            return out;
        }
        bool numberOf(std::string_view s, f32& out)
        {
            const auto [end, bad] = std::from_chars(s.data(), s.data() + s.size(), out);
            return bad == std::errc{} && end == s.data() + s.size() && std::isfinite(out);
        }
    }

    f32 hourNow(const Scene& scene)
    {
        f32 hour = 12.0f;
        scene.registry().each<EnvironmentComponent>([&](EntityId, const EnvironmentComponent& e) { hour = e.timeOfDay; });
        return hour;
    }

    // ---- questions --------------------------------------------------------------------------------------------------------
    std::shared_ptr<const PlaceQuery> readPlaceQuery(std::string_view text, std::string& error)
    {
        using W = PlaceQuery::Wish;
        struct Word { std::string_view name; W wish; bool who, metres; f32 usual; };
        constexpr Word kWords[] = { { "near", W::Near, true, true, 10 }, { "far", W::Far, true, true, 10 }, { "within", W::Within, true, true, 10 }, { "beyond", W::Beyond, true, true, 5 },
            { "hidden", W::Hidden, true, false, 0 }, { "seen", W::Seen, true, false, 0 }, { "cover", W::Cover, true, false, 0 }, { "low", W::Low, false, false, 0 }, { "behind", W::Behind, true, false, 0 },
            { "beside", W::Beside, true, false, 0 }, { "apart", W::Apart, false, true, 2 }, { "reachable", W::Reachable, false, true, 3 } };
        constexpr std::string_view kWho[] = { "self", "enemy", "player", "group", "a", "b", "c" };
        const auto isWho = [&](std::string_view s) { return std::ranges::find(kWho, s) != std::end(kWho); };
        auto q = std::make_shared<PlaceQuery>();
        bool first = true;
        for (usize i = 0; i <= text.size();)
        {
            const usize end = (std::min)(text.find(';', i), text.size());
            const std::vector<std::string_view> w = wordsOf(text.substr(i, end - i));
            i = end + 1;
            if (w.empty()) continue;
            usize k = 1;
            const auto who = [&](std::string& out) { if (k < w.size() && isWho(w[k])) { out = w[k++]; return true; } return false; };
            const auto number = [&](f32& out) { return k < w.size() && numberOf(w[k], out) && ++k > 0; };
            if (w[0] == "around" || w[0] == "ring" || w[0] == "walls" || w[0] == "places")
            {
                if (!first) { error = std::format("'{}' says where to look: it comes first and only once", w[0]); return nullptr; }
                q->source = w[0] == "around" ? PlaceQuery::Source::Around : w[0] == "ring" ? PlaceQuery::Source::Ring : w[0] == "walls" ? PlaceQuery::Source::Walls : PlaceQuery::Source::Places;
                if (q->source == PlaceQuery::Source::Places) { if (k >= w.size()) { error = "'places' needs a kind, like: places sit self 20"; return nullptr; } q->kind = w[k++]; }
                (void)who(q->who);
                if (!number(q->radius) || q->radius <= 0.0f || q->radius > 200.0f) { error = std::format("'{}' needs how many metres around, up to 200", w[0]); return nullptr; }
            }
            else
            {
                const auto word = std::ranges::find(kWords, w[0], &Word::name);
                if (word == std::end(kWords)) { error = std::format("there is no wish '{}'", w[0]); return nullptr; }
                PlaceQuery::Rule r{ word->wish, {}, word->usual, 1.0f };
                if (word->who && !who(r.who)) { error = std::format("'{}' of whom? self, enemy, player, group, a, b or c", w[0]); return nullptr; }
                if (word->metres) (void)number(r.metres);
                if (k + 1 < w.size() && w[k] == "*") { ++k; if (!number(r.weight)) { error = std::format("'{}': a number comes after *", w[0]); return nullptr; } }
                q->rules.push_back(std::move(r));
            }
            if (k < w.size()) { error = std::format("'{}' is too much after '{}'", w[k], w[0]); return nullptr; }
            first = false;
        }
        if (first) { error = "an empty question"; return nullptr; }
        return q;
    }

    struct PlaceSystem::Impl
    {
        struct Loaded { std::shared_ptr<const PlaceQuery> query; std::string error; };
        std::unordered_map<std::string, Loaded> read;
        struct Spot { DVec3 at; f64 until; };
        std::unordered_map<u64, Spot> spots;                 // where somebody is on the way to
        std::unordered_map<u64, EntityId> uses;              // who has which place
        struct Trail { std::deque<DVec3> way; Vec3 ahead{ 0, 0, 1 }; DVec3 last{}; f32 speed{ 0 }; u32 frame{ 0 }; };
        std::unordered_map<u64, Trail> trails;               // of leaders
        std::vector<Tried> tried;
        EntityId triedBy{ ecs::kNullEntity };
        u32 frame{ 0 };
        f64 now{ 0.0 };
    };
    PlaceSystem::PlaceSystem() : m_impl(std::make_unique<Impl>()) {}
    PlaceSystem::~PlaceSystem() = default;
    void PlaceSystem::reset() { m_impl = std::make_unique<Impl>(); m_stats = {}; }
    std::span<const PlaceSystem::Tried> PlaceSystem::lastTried(EntityId who) const { return who == m_impl->triedBy ? std::span<const Tried>(m_impl->tried) : std::span<const Tried>{}; }

    bool PlaceSystem::best(Scene& scene, EntityId asker, std::string_view question, std::span<const DVec3> given, f64 now, DVec3& out, std::string& error)
    {
        error.clear();
        if (!scene.isValid(asker)) return false;
        auto [it, fresh] = m_impl->read.try_emplace(std::string(question));
        if (fresh) it->second.query = readPlaceQuery(question, it->second.error);
        if (!it->second.query) { error = it->second.error; return false; }
        const PlaceQuery& q = *it->second.query;
        const auto begin = std::chrono::steady_clock::now();
        ++m_stats.questions;

        // ---- who is meant ----
        struct Who { bool known{ false }; DVec3 at{}; EntityId e{ ecs::kNullEntity }; Vec3 ahead{ 0, 0, 1 }; };
        const DVec3 self = at(scene, asker).worldPosition;
        const auto find = [&](const std::string& name) -> Who {
            if (name == "self") return { true, self, asker, aheadOf(scene, asker) };
            if (name == "enemy")
            {
                const auto* s = scene.registry().tryGet<SensesComponent>(asker);  // where it believes it to be, not where it is
                if (s) for (const Perceived& p : s->known) if (p.who == s->enemy && p.noticed && scene.isValid(p.who)) return { true, p.place, p.who, aheadOf(scene, p.who) };
                return {};
            }
            if (name == "player")
            {
                Who w;
                scene.registry().each<CharacterControllerComponent>([&](EntityId e, const CharacterControllerComponent& c) {
                    if (c.enablePlayerInput && (!w.known || flat(at(scene, e).worldPosition, self) < flat(w.at, self))) w = { true, at(scene, e).worldPosition, e, aheadOf(scene, e) }; });
                return w;
            }
            if (name == "group")
            {
                Who w;
                const auto* m = scene.registry().tryGet<MindComponent>(asker);
                f64 n = 0.0;
                if (m && !m->group.empty()) scene.registry().each<MindComponent>([&](EntityId e, const MindComponent& o) { if (e != asker && o.group == m->group && !dead(scene, e)) { w.at = w.at + at(scene, e).worldPosition; n += 1.0; } });
                if (n > 0.0) { w.known = true; w.at = w.at * (1.0 / n); }
                return w;
            }
            const usize i = static_cast<usize>(name[0] - 'a');
            return i < given.size() ? Who{ true, given[i] } : Who{};
        };
        const Who middle = find(q.who);
        if (!middle.known) return false;
        std::vector<Who> whom;
        for (const PlaceQuery::Rule& r : q.rules) { whom.push_back(r.who.empty() ? Who{} : find(r.who)); if (!r.who.empty() && !whom.back().known) return false; }

        // ---- points ----
        struct Point { DVec3 at; f32 value{ 0.0f }; Vec3 wall{}; EntityId place{ ecs::kNullEntity }; };
        std::vector<Point> points;
        const auto add = [&](const DVec3& where, f32 aside) { DVec3 on{}; if (onGround(scene, where, aside, on)) points.push_back({ on }); };
        switch (q.source)
        {
        case PlaceQuery::Source::Around:
        {
            const u32 n = 72;  // a sunflower: evenly spread, no rows
            for (u32 i = 0; i < n; ++i) { const f64 r = q.radius * std::sqrt((i + 0.5) / n), a = i * 2.39996323; add(middle.at + DVec3{ std::sin(a) * r, 0, std::cos(a) * r }, 0.4f); }
            break;
        }
        case PlaceQuery::Source::Ring:
            for (u32 i = 0; i < 32; ++i) { const f64 a = i * kTwoPi / 32.0; add(middle.at + DVec3{ std::sin(a) * q.radius, 0, std::cos(a) * q.radius }, 0.8f); }
            break;
        case PlaceQuery::Source::Walls:
        {
            std::vector<NavEdge> edges;
            if (const Navigation* nav = activeNavigation(scene); nav && nav->enabled) nav->edges(middle.at, q.radius, 0.9f, edges);
            for (const NavEdge& e : edges) points.push_back({ e.at, 0.0f, e.out });
            break;
        }
        case PlaceQuery::Source::Places:
        {
            const f32 hour = hourNow(scene);
            scene.registry().each<UsePlaceComponent>([&](EntityId e, const UsePlaceComponent& u) {
                if (!u.enabled || u.kind != q.kind || (scene.isValid(u.user) && u.user != asker) || hourWeight(u.fromHour, u.toHour, 0.0f, hour) <= 0.0f) return;
                const TransformComponent& t = at(scene, e);
                const DVec3 p = t.worldPosition + DVec3(t.world.transformVector(u.at));
                if (flat(p, middle.at) <= q.radius) points.push_back({ p, 0.0f, {}, e });
            });
            break;
        }
        }
        m_stats.points += static_cast<u32>(points.size());

        // ---- what costs nothing ----
        using W = PlaceQuery::Wish;
        for (usize i = 0; i < points.size();)
        {
            Point& p = points[i];
            bool fits = true;
            for (usize k = 0; k < q.rules.size() && fits; ++k)
            {
                const PlaceQuery::Rule& r = q.rules[k];
                const Who& w = whom[k];
                const f32 far1 = static_cast<f32>(flat(p.at, w.at)), scale = (std::max)(r.metres, 0.1f);
                switch (r.wish)
                {
                case W::Near:   p.value += r.weight / (1.0f + far1 / scale); break;
                case W::Far:    p.value += r.weight * (1.0f - 1.0f / (1.0f + far1 / scale)); break;
                case W::Within: fits = far1 <= r.metres; break;
                case W::Beyond: fits = far1 >= r.metres; break;
                case W::Behind:
                case W::Beside:
                {
                    const Vec3 d = (p.at - w.at).toFloat(), f = Vec3{ d.x, 0.0f, d.z }.normalized();
                    const f32 c = Vec3::dot(f, w.ahead);
                    p.value += r.weight * (r.wish == W::Behind ? 0.5f - 0.5f * c : 1.0f - std::abs(c));
                    break;
                }
                case W::Apart:
                    for (const auto& [who, s] : m_impl->spots) if (fits && who != asker.pack() && s.until > now && flat(s.at, p.at) < r.metres) fits = false;
                    break;
                default: break;
                }
            }
            if (fits) { p.value += 0.02f / (1.0f + static_cast<f32>(flat(p.at, self)) * 0.1f); ++i; }  // alike: the nearer one
            else { points[i] = points.back(); points.pop_back(); }
        }
        std::ranges::sort(points, [](const Point& a, const Point& b) { return a.value != b.value ? a.value > b.value : a.at.x != b.at.x ? a.at.x < b.at.x : a.at.z < b.at.z; });

        // ---- rays and ways, for the best of them until one holds ----
        const bool watched = watch == asker;
        if (watched) { m_impl->triedBy = asker; m_impl->tried.clear(); for (const Point& p : points) m_impl->tried.push_back({ p.at, p.value, Tried::How::NotTried }); }
        constexpr f64 kCrouched = 0.7, kStanding = 1.55;
        const auto headOf = [&](const Who& w) { const auto* n = scene.isValid(w.e) ? scene.registry().tryGet<NoticeableComponent>(w.e) : nullptr; return w.at + DVec3{ 0, n ? n->height : kStanding, 0 }; };
        bool found = false;
        const u32 rays0 = m_stats.rays, paths0 = m_stats.paths;
        for (usize i = 0; i < points.size() && !found && m_stats.rays - rays0 < kMostRays && m_stats.paths - paths0 < kMostPaths; ++i)
        {
            const Point& p = points[i];
            bool holds = true;
            for (usize k = 0; k < q.rules.size() && holds; ++k)
            {
                const PlaceQuery::Rule& r = q.rules[k];
                const Who& w = whom[k];
                const auto ray = [&](f64 height) { ++m_stats.rays; return between(scene, p.at + DVec3{ 0, height, 0 }, headOf(w), asker, w.e); };
                switch (r.wish)
                {
                case W::Hidden: holds = ray(kStanding) >= 0.0f && ray(kCrouched) >= 0.0f; break;
                case W::Seen:   holds = ray(kStanding) < 0.0f; break;
                case W::Cover:  { const f32 d = ray(kCrouched); holds = d >= 0.0f && d < 1.6f; break; }
                case W::Low:  // one can look over it, towards whom one has cover from
                    for (usize o = 0; o < q.rules.size() && holds; ++o)
                        if (q.rules[o].wish == W::Cover) { ++m_stats.rays; holds = between(scene, p.at + DVec3{ 0, kStanding, 0 }, headOf(whom[o]), asker, whom[o].e) < 0.0f; }
                    break;
                case W::Reachable:
                {
                    Navigation* nav = activeNavigation(scene);
                    std::vector<DVec3> way;
                    bool partial = false;
                    ++m_stats.paths;
                    if (!nav || !nav->enabled) break;
                    holds = nav->findPathNow(self, p.at, way, partial) && !partial;
                    f64 length = 0.0;
                    for (usize j = 1; j < way.size(); ++j) length += (way[j] - way[j - 1]).length();
                    holds &= length <= flat(self, p.at) * r.metres + 4.0;
                    break;
                }
                default: break;
                }
            }
            if (watched) m_impl->tried[i].how = holds ? Tried::How::Taken : Tried::How::No;
            if (holds) { out = p.at; found = true; }
        }
        if (found) m_impl->spots[asker.pack()] = { out, now + 12.0 };
        m_stats.milliseconds += std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - begin).count();
        return found;
    }

    // ---- places to use ------------------------------------------------------------------------------------------------------
    EntityId PlaceSystem::claimed(const Scene& scene, EntityId who) const
    {
        const auto it = m_impl->uses.find(who.pack());
        if (it == m_impl->uses.end() || !scene.isValid(it->second)) return ecs::kNullEntity;
        const auto* u = scene.registry().tryGet<UsePlaceComponent>(it->second);
        return u && u->user == who ? it->second : ecs::kNullEntity;
    }
    void PlaceSystem::leave(Scene& scene, EntityId who)
    {
        if (const EntityId had = claimed(scene, who); had != ecs::kNullEntity) scene.registry().get<UsePlaceComponent>(had).user = ecs::kNullEntity;
        m_impl->uses.erase(who.pack());
    }
    EntityId PlaceSystem::claim(Scene& scene, EntityId who, std::string_view kind, f32 metres)
    {
        if (!scene.isValid(who)) return ecs::kNullEntity;
        const EntityId had = claimed(scene, who);
        leave(scene, who);
        const DVec3 self = at(scene, who).worldPosition;
        const f32 hour = hourNow(scene);
        EntityId found = ecs::kNullEntity;
        f64 nearest = metres;
        const auto look = [&](bool also) {
            scene.registry().each<UsePlaceComponent>([&](EntityId e, const UsePlaceComponent& u) {
                if (!u.enabled || u.kind != kind || scene.isValid(u.user) || (e == had && !also) || hourWeight(u.fromHour, u.toHour, 0.0f, hour) <= 0.0f) return;
                if (const f64 d = flat(at(scene, e).worldPosition, self); d <= nearest) { nearest = d; found = e; }
            });
        };
        look(false);  // another one than before, if there is one
        if (found == ecs::kNullEntity) look(true);
        if (found != ecs::kNullEntity) { scene.registry().get<UsePlaceComponent>(found).user = who; m_impl->uses[who.pack()] = found; }
        return found;
    }

    // ---- patrols ------------------------------------------------------------------------------------------------------------
    bool PlaceSystem::patrolPlace(Scene& scene, EntityId who, bool on, DVec3& out)
    {
        auto* p = scene.isValid(who) ? scene.registry().tryGet<PatrolComponent>(who) : nullptr;
        const EntityId path = p ? scene.find(p->path) : ecs::kNullEntity;
        if (!scene.isValid(path)) return false;
        const std::vector<EntityId>& points = scene.childrenOf(path);
        const i32 n = static_cast<i32>(points.size());
        if (n == 0) return false;
        if (p->next < 0 || p->next >= n)  // it begins at the nearest one
        {
            const DVec3 self = at(scene, who).worldPosition;
            f64 nearest = 1e18;
            for (i32 i = 0; i < n; ++i) if (const f64 d = flat(at(scene, points[static_cast<usize>(i)]).worldPosition, self); d < nearest) { nearest = d; p->next = i; }
            p->step = 1;
        }
        else if (on)
        {
            i32 next = p->next + p->step;
            if (next < 0 || next >= n)
            {
                if (p->order == PatrolOrder::Once) return false;
                if (p->order == PatrolOrder::Around) next = 0;
                else { p->step = -p->step; next = std::clamp(p->next + p->step, 0, n - 1); }
            }
            p->next = next;
        }
        out = at(scene, points[static_cast<usize>(p->next)]).worldPosition;
        return true;
    }

    // ---- formations -----------------------------------------------------------------------------------------------------------
    bool PlaceSystem::formationPlace(Scene& scene, EntityId who, DVec3& out, f32& pace)
    {
        const auto* f = scene.isValid(who) ? scene.registry().tryGet<FormationComponent>(who) : nullptr;
        const EntityId leader = f ? scene.find(f->leader) : ecs::kNullEntity;
        if (!scene.isValid(leader) || leader == who) return false;
        Impl::Trail& t = m_impl->trails[leader.pack()];
        const DVec3 there = at(scene, leader).worldPosition;
        if (t.way.empty()) { t.ahead = aheadOf(scene, leader); t.way.push_front(there); t.last = there; }

        // Its number: the same for as long as the same ones are there.
        const u64 mine = scene.uuid(who);
        u32 number = 0, all = 1;
        scene.registry().each<FormationComponent>([&](EntityId e, const FormationComponent& o) {
            if (e == who || o.leader.uuid != f->leader.uuid || dead(scene, e)) return;
            ++all;
            number += scene.uuid(e) < mine;
        });
        const f64 s = f->spacing;
        const DVec3 ahead(t.ahead), right(Vec3{ t.ahead.z, 0.0f, -t.ahead.x });
        const f64 side = number % 2 == 0 ? 1.0 : -1.0, row = number / 2 + 1;
        switch (f->shape)
        {
        case FormationShape::Line:  out = there + right * (side * row * s); break;
        case FormationShape::Wedge: out = there + right * (side * row * s) - ahead * (row * s); break;
        case FormationShape::Circle: { const f64 a = kTwoPi * number / all, r = (std::max)(s, s * all / static_cast<f64>(kTwoPi)); out = there + right * (std::sin(a) * r) + ahead * (std::cos(a) * r); break; }
        case FormationShape::Column:
        {
            f64 left = s * (number + 1);  // where the leader was, not straight behind it: around corners
            DVec3 before = there;
            out = there;
            for (const DVec3& p : t.way)
            {
                const f64 d = (p - before).length();
                if (d >= left && d > 1e-6) { out = before + (p - before) * (left / d); left = 0.0; break; }
                left -= d;
                before = out = p;
            }
            if (left > 0.0) out = out - ahead * left;
            break;
        }
        }
        DVec3 on{};
        if (scene.registry().has<FlyerComponent>(who)) { }  // T26.6: at the height of its leader
        else if (onGround(scene, out, 1.0f, on)) out = on;
        else if (!t.way.empty()) out = t.way[(std::min)(t.way.size() - 1, static_cast<usize>(number * 3 + 3))];  // a wall is there: behind the leader
        // Behind: faster; ahead of its place: slower.
        const f64 off = flat(at(scene, who).worldPosition, out);
        pace = (std::max)(t.speed, 0.8f) * std::clamp(1.0f + static_cast<f32>(off - 0.4) * 0.45f, 0.7f, (std::max)(f->hurry, 1.0f));
        return true;
    }

    // ---- once a frame -----------------------------------------------------------------------------------------------------------
    void PlaceSystem::update(entity::EntityRuntime& runtime, Scene& scene, content::AssetDatabase& assets, std::span<const entity::Viewer> viewers, f32 dt)
    {
        m_stats = {};
        const auto begin = std::chrono::steady_clock::now();
        Impl& m = *m_impl;
        ++m.frame;
        m.now = runtime.time();
        auto& reg = scene.registry();
        Navigation* nav = activeNavigation(scene);

        // Who died or is gone no longer sits there.
        for (auto it = m.uses.begin(); it != m.uses.end();)
        {
            const EntityId who = EntityId::unpack(it->first);
            const bool stays = scene.isValid(who) && claimed(scene, who) == it->second && !dead(scene, who);
            if (!stays && scene.isValid(it->second)) if (auto* u = reg.tryGet<UsePlaceComponent>(it->second); u && u->user == who) u->user = ecs::kNullEntity;
            if (stays) { ++m_stats.users; ++it; } else it = m.uses.erase(it);
        }
        if (m.frame % 256 == 0) std::erase_if(m.spots, [&](const auto& s) { return s.second.until <= m.now; });

        // The way leaders came.
        static thread_local std::vector<EntityId> all;
        all.clear();
        reg.each<FormationComponent>([&](EntityId e, FormationComponent& f) {
            all.push_back(e);
            const EntityId leader = scene.find(f.leader);
            if (!scene.isValid(leader)) return;
            Impl::Trail& t = m.trails[leader.pack()];
            if (t.frame == m.frame) return;
            t.frame = m.frame;
            const DVec3 now = at(scene, leader).worldPosition;
            if (t.way.empty() || (now - t.last).lengthSq() > 16.0) { t.way.assign(1, now); t.last = now; t.ahead = aheadOf(scene, leader); t.speed = 0.0f; }
            const f32 speed = static_cast<f32>(flat(now, t.last)) / (std::max)(dt, 1e-4f);
            t.speed += (speed - t.speed) * (1.0f - std::exp(-4.0f * dt));
            t.last = now;
            if (flat(now, t.way.front()) > 0.3)
            {
                const Vec3 d = (now - t.way.front()).toFloat(), way = Vec3{ d.x, 0.0f, d.z }.normalized();
                const Vec3 mixed = t.ahead + (way - t.ahead) * 0.22f;  // it turns within a metre or two
                t.ahead = mixed.lengthSq() > 1e-4f ? mixed.normalized() : way;
                t.way.push_front(now);
                if (t.way.size() > 400) t.way.pop_back();
            }
        });
        if (m.frame % 256 == 0) std::erase_if(m.trails, [&](const auto& t) { return t.second.frame + 256 < m.frame; });

        for (const EntityId e : all)
        {
            FormationComponent& f = reg.get<FormationComponent>(e);
            auto* agent = reg.tryGet<NavAgentComponent>(e);
            if (!f.walks || !agent || !nav || dead(scene, e)) continue;
            ++m_stats.walking;
            DVec3 to{};
            f32 pace = 0.0f;
            if (!formationPlace(scene, e, to, pace)) continue;
            agent->speed = pace;
            f.again -= dt;
            const f64 off = flat(at(scene, e).worldPosition, to);
            if (const auto t = m.trails.find(scene.find(f.leader).pack()); t != m.trails.end() && t->second.speed > 0.3f)
            {
                DVec3 soon{};  // where the place will be in a moment, or it always walks behind it
                const DVec3 next = to + DVec3(t->second.ahead * (t->second.speed * 0.6f));
                if (reg.has<FlyerComponent>(e)) to = next;
                else if (onGround(scene, next, 0.6f, soon)) to = soon;
            }
            if (f.again <= 0.0f && (f.going ? flat(to, f.goal) > 0.25 || agent->state != NavAgentState::Moving : off > 0.6))
            {
                f.again = 0.15f;
                f.going = off > 0.35;
                f.goal  = to;
                agent->stopDistance = 0.25f;
                if (f.going) (void)nav->moveTo(scene, e, to);
            }
        }

        reg.each<PatrolComponent>([&](EntityId e, PatrolComponent& p) {
            auto* agent = reg.tryGet<NavAgentComponent>(e);
            if (!p.walks || !agent || !nav || dead(scene, e)) return;
            ++m_stats.walking;
            if (p.next >= 0 && !p.there)
            {
                if (agent->state == NavAgentState::Moving) return;
                p.there = true;  // or it cannot get there: on to the next one
                p.left  = agent->state == NavAgentState::Failed ? 1.0f : p.wait;
            }
            if ((p.left -= dt) > 0.0f) return;
            DVec3 to{};
            if (!patrolPlace(scene, e, p.next >= 0, to)) { p.left = 1.0f; return; }
            agent->speed = p.speed;
            agent->stopDistance = 0.3f;
            p.there = false;
            (void)nav->moveTo(scene, e, to);
        });

        // ---- populations ----
        all.clear();
        reg.each<PopulationComponent>([&](EntityId e, PopulationComponent&) { all.push_back(e); });
        for (const EntityId e : all)
        {
            PopulationComponent& p = reg.get<PopulationComponent>(e);
            const DVec3 middle = at(scene, e).worldPosition;
            const f32 hour = hourNow(scene);
            const bool time = p.enabled && hourWeight(p.fromHour, p.toHour, 0.0f, hour) > 0.0f;
            const auto away = [&](const DVec3& q) { f64 d = 1e18; for (const entity::Viewer& v : viewers) d = (std::min)(d, (v.position - q).length()); return d; };
            const auto inView = [&](const DVec3& q) {
                for (const entity::Viewer& v : viewers)
                {
                    const Vec3 d = (q + DVec3{ 0, 1.0, 0 } - v.position).toFloat();
                    if (Vec3::dot(d.normalized(), v.forward) > v.cosHalfAngle - 0.05f && between(scene, v.position, q + DVec3{ 0, 1.4, 0 }, ecs::kNullEntity, ecs::kNullEntity) < 0.0f) return true;
                }
                return false;
            };
            // Who is there, and who has to go
            u32 lost = 0;
            for (usize i = 0; i < p.members.size();)
            {
                u64 uuid = 0;
                (void)std::from_chars(p.members[i].data(), p.members[i].data() + p.members[i].size(), uuid, 16);
                const EntityId who = scene.findByUuid(uuid);
                const bool here = scene.isValid(who) && !dead(scene, who);
                bool goes = false;
                if (here && (i + m.frame) % 16 == 0)  // one after the other: these are rays
                {
                    const DVec3 q = at(scene, who).worldPosition;
                    goes = away(q) > p.goes || (!time && away(q) > p.nearest && !inView(q));
                }
                if (goes) { leave(scene, who); runtime.destroy(who); }
                if (here && !goes) { ++i; continue; }
                lost += !here;
                p.members.erase(p.members.begin() + static_cast<std::ptrdiff_t>(i));
            }
            m_stats.population += static_cast<u32>(p.members.size());
            if (lost > 0) p.wait = (std::max)(p.wait, p.again);
            p.wait -= dt;
            if (!time || p.wait > 0.0f || static_cast<i32>(p.members.size()) >= p.count || !p.what.isValid()) continue;
            if (viewers.empty() || away(middle) > static_cast<f64>(p.comes) + p.radius) continue;
            p.wait = p.pause;
            EntityId seat = ecs::kNullEntity;
            DVec3 where{};
            f32 yaw = 0.0f;
            bool found = false;
            const u32 seed = static_cast<u32>(scene.uuid(e)) * 31u + p.tries++ * 97u;
            if (!p.kind.empty())
                reg.each<UsePlaceComponent>([&](EntityId u, const UsePlaceComponent& c) {
                    if (found || !c.enabled || c.kind != p.kind || scene.isValid(c.user) || hourWeight(c.fromHour, c.toHour, 0.0f, hour) <= 0.0f) return;
                    const TransformComponent& t = at(scene, u);
                    const DVec3 q = t.worldPosition + DVec3(t.world.transformVector(c.at));
                    if (flat(q, middle) > p.radius || away(q) < p.nearest || inView(q)) return;
                    const Vec3 a = aheadOf(scene, u);
                    seat = u; where = q; yaw = std::atan2(a.x, a.z) + c.turn * (kPi / 180.0f); found = true;
                });
            for (u32 i = 0; i < 6 && !found; ++i)
            {
                const f64 a = chance(seed + i * 3u) * kTwoPi, r = p.radius * std::sqrt(chance(seed + i * 3u + 1u));
                DVec3 q{};
                if (!onGround(scene, middle + DVec3{ std::sin(a) * r, 0, std::cos(a) * r }, 1.0f, q) || away(q) < p.nearest || inView(q)) continue;
                where = q; yaw = chance(seed + i * 3u + 2u) * kTwoPi; found = true;
            }
            if (!found) continue;
            const EntityId who = runtime.spawn(p.what.id, where, Quat::fromAxisAngle({ 0, 1, 0 }, yaw));
            if (!scene.isValid(who)) { p.wait = 10.0f; continue; }
            PopulationComponent& again = reg.get<PopulationComponent>(e);  // spawning may have moved it
            again.members.push_back(std::format("{:016x}", scene.uuid(who)));
            if (seat != ecs::kNullEntity) { reg.get<UsePlaceComponent>(seat).user = who; m.uses[who.pack()] = seat; }
        }
        (void)assets;
        m_stats.milliseconds += std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - begin).count();
    }
}
