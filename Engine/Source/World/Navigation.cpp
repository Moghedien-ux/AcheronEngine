// =====================================================================================
// T24.1 Navigation: which tiles exist, what they are made from, paths and agents.
// Tiles and questions about places: NavMesh.cpp. Avoidance: NavAvoid.cpp. Tests: NavigationCheck.cpp.
//
// A* over polygons with the place each one was entered at; the path is pulled tight with
// the "simple stupid funnel" (Mononen 2010), written from its description.
// =====================================================================================

#include "NavigationImpl.h"
#include <Acheron/Core/Logger.h>
#include <Acheron/World/LargeTerrain.h>
#include <DirectXMath.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <numbers>
#include <thread>

namespace acheron::world
{
    using namespace nav;

    namespace
    {
        constexpr u32 kNone = 0xffffffffu;
        constexpr f32 kLinkSpeed = 4.0f;     // m/s: what a second of NavLinkComponent::cost is worth
        constexpr f32 kGrid = 4.0f;          // m, cells of the agents' hash grid
        constexpr f32 kLookAhead = 1.5f;     // s, avoidance
        constexpr u32 kRounds = 30;          // frames in which every collider that stands still is looked at once
        constexpr u32 kRestFrames = 18;      // a body that did not move for so long is ground

        std::mutex g_activeMutex;
        std::unordered_map<const Scene*, Navigation*> g_active;

        [[nodiscard]] f64 nowMs() { return std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
        [[nodiscard]] f32 flat(const Vec3& v) { return std::sqrt(v.x * v.x + v.z * v.z); }
        [[nodiscard]] f32 flatDistance(const DVec3& a, const DVec3& b) { return static_cast<f32>(std::hypot(a.x - b.x, a.z - b.z)); }

        void mix(u64& h, u64 v) noexcept { h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2); }
        template <class T> void mixAll(u64& h, const T* data, usize count)
        {
            static_assert(sizeof(T) % 4 == 0);
            const u32* p = reinterpret_cast<const u32*>(data);
            for (usize i = 0; i < count * sizeof(T) / 4; ++i) mix(h, p[i]);
        }

        [[nodiscard]] Vec3 closestOnWay(const Vec3& a, const Vec3& toGoal, const Vec3& p0, const Vec3& p1)
        {
            // Where the straight line to the goal crosses the edge (seen from above), or the end of the edge nearest to it.
            const f32 ex = p1.x - p0.x, ez = p1.z - p0.z, den = toGoal.x * ez - toGoal.z * ex;
            f32 t;
            if (std::abs(den) > 1e-6f)
            {
                const f32 s = ((p0.x - a.x) * ez - (p0.z - a.z) * ex) / den;
                t = ((p0.x - a.x) * toGoal.z - (p0.z - a.z) * toGoal.x) / den;
                if (s < 0.0f) t = 1e30f;  // the goal is behind
            }
            else t = 1e30f;
            if (t < 0.0f || t > 1.0f)
            {
                const f32 l2 = ex * ex + ez * ez;
                const f32 near_ = l2 > 1e-8f ? std::clamp(((a.x - p0.x) * ex + (a.z - p0.z) * ez) / l2, 0.0f, 1.0f) : 0.0f;
                t = t > 1e29f ? near_ : std::clamp(t, 0.0f, 1.0f);
            }
            return p0 + (p1 - p0) * t;
        }
    } // namespace

    // =====================================================================================
    // PathSearch
    // =====================================================================================
    namespace nav
    {
        void PathSearch::begin(const NavMesh&, PolyRef from, const DVec3& start, PolyRef to, const DVec3& goal, u32 maxNodes)
        {
            m_nodes.clear();
            m_heap.clear();
            if (m_table.empty()) m_table.assign(1024, 0);
            else std::fill(m_table.begin(), m_table.end(), 0u);
            m_second = m_shorter = false;
            m_origin = start;
            m_goal = (goal - start).toFloat();
            m_goalRef = to;
            m_maxNodes = maxNodes;
            m_looked = 0;
            m_points.clear();
            m_links.clear();
            m_best = nodeOf(from);
            m_bestLeft = m_goal.length();
            m_nodes[m_best].f = m_bestLeft;
            m_heap.push_back(m_best);
        }

        u32 PathSearch::nodeOf(PolyRef ref)
        {
            const auto slot = [&](PolyRef r) { return static_cast<usize>((r * 0x9e3779b97f4a7c15ull) >> 32) & (m_table.size() - 1); };
            usize i = slot(ref);
            for (; m_table[i]; i = (i + 1) & (m_table.size() - 1))
                if (m_nodes[m_table[i] - 1].ref == ref) return m_table[i] - 1;
            if ((m_nodes.size() + 1) * 2 > m_table.size())
            {
                m_table.assign(m_table.size() * 2, 0);
                for (u32 n = 0; n < m_nodes.size(); ++n)
                {
                    i = slot(m_nodes[n].ref);
                    while (m_table[i]) i = (i + 1) & (m_table.size() - 1);
                    m_table[i] = n + 1;
                }
                i = slot(ref);
                while (m_table[i]) i = (i + 1) & (m_table.size() - 1);
            }
            Node n;
            n.ref = ref;
            n.g = m_nodes.empty() ? 0.0f : 1e30f;
            m_nodes.push_back(n);
            m_table[i] = static_cast<u32>(m_nodes.size());
            return m_table[i] - 1;
        }

        void PathSearch::reachNode(u32 from, PolyRef to, f32 g, const Vec3& entry, const Vec3& left, const Vec3& right, EntityId link)
        {
            const u32 i = nodeOf(to);
            Node& n = m_nodes[i];
            if (n.closed || g >= n.g) return;
            n.g = g;
            n.f = g + (m_goal - entry).length();
            n.parent = from;
            n.entry = entry;
            n.left = left;
            n.right = right;
            n.link = link;
            m_heap.push_back(i);
            std::push_heap(m_heap.begin(), m_heap.end(), [&](u32 a, u32 b) { return m_nodes[a].f > m_nodes[b].f; });
        }

        bool PathSearch::step(const NavMesh& mesh, const OffLinks& offLinks, u32& budget)
        {
            if (m_second) return stepSights(mesh, budget);
            const auto finish = [&] {
                pullTight(mesh);
                // Nothing to win when there is no way, when it is straight, or when it uses links.
                if (!reached() || !m_links.empty() || m_points.size() < 2) return true;
                beginSights(mesh);
                return stepSights(mesh, budget);
            };
            while (budget > 0)
            {
                if (m_heap.empty() || m_looked >= m_maxNodes) return finish();
                std::pop_heap(m_heap.begin(), m_heap.end(), [&](u32 a, u32 b) { return m_nodes[a].f > m_nodes[b].f; });
                const u32 cur = m_heap.back();
                m_heap.pop_back();
                if (m_nodes[cur].closed) continue;
                m_nodes[cur].closed = true;
                --budget;
                ++m_looked;
                const PolyRef ref = m_nodes[cur].ref;
                if (ref == m_goalRef) { m_best = cur; return finish(); }
                const Tile* t = nullptr;
                const Poly* p = mesh.poly(ref, &t);
                if (!p) continue;  // its tile is gone
                // How near this polygon comes to the goal: where the path ends if there is no way.
                const f32 left = ((mesh.closestOn(ref, m_origin + DVec3(m_goal)) - m_origin).toFloat() - m_goal).length();
                if (left < m_bestLeft - 1e-3f) { m_bestLeft = left; m_best = cur; }

                const Vec3 entry = m_nodes[cur].entry, corner = (t->origin - m_origin).toFloat();
                const f32 g = m_nodes[cur].g, cost = (std::max)(p->cost, 1.0f);
                mesh.waysOut(ref, [&](PolyRef to, const Link& l, const Tile&) {
                    const Vec3 a = corner + l.left, b = corner + l.right, at = closestOnWay(entry, m_goal - entry, a, b);
                    reachNode(cur, to, g + (at - entry).length() * cost, at, a, b, {});
                });
                if (offLinks.empty()) continue;
                if (const auto it = offLinks.find(ref); it != offLinks.end())
                    for (const OffLink& l : it->second)
                    {
                        const Vec3 a = (l.a - m_origin).toFloat(), b = (l.b - m_origin).toFloat();
                        reachNode(cur, l.to, g + (a - entry).length() * cost + (b - a).length() + l.cost * kLinkSpeed, b, a, b, l.entity);
                    }
            }
            return false;
        }

        // ---- the second part ------------------------------------------------------------
        namespace
        {
            constexpr f32 kBarely = 1e-4f;
            [[nodiscard]] f32 cross(const Vec3& a, const Vec3& b, const Vec3& c) { return (b.x - a.x) * (c.z - a.z) - (b.z - a.z) * (c.x - a.x); }  // > 0: c is left of a -> b
            [[nodiscard]] f32 between(const Vec3& a, const Vec3& b) { return (a - b).length(); }
        }

        bool PathSearch::rootIsBest(const Vec3& root, f32 g)
        {
            const auto cm = [](f32 v) { return static_cast<u64>(static_cast<i64>(std::lround(v * 50.0f)) & 0x1fffff); };
            const auto [it, fresh] = m_roots.try_emplace(cm(root.x) | (cm(root.y) << 21) | (cm(root.z) << 42), g);
            if (!fresh && g > it->second + 1e-3f) return false;
            it->second = (std::min)(it->second, g);
            return true;
        }

        void PathSearch::look(u32 parent, PolyRef to, u8 side, const Vec3& root, f32 g, const Vec3& left, const Vec3& right, u8 corners)
        {
            // At least so long: straight to the goal if the view leads there, else around the nearer end. A goal on this side of the portal is seen in its mirror.
            Vec3 goal = m_goal;
            const bool alongZ = std::abs(left.x - right.x) < std::abs(left.z - right.z);  // the portal lies on x = const
            if (alongZ) { if ((root.x - left.x) * (goal.x - left.x) > 0.0f) goal.x = 2.0f * left.x - goal.x; }
            else if ((root.z - left.z) * (goal.z - left.z) > 0.0f) goal.z = 2.0f * left.z - goal.z;
            const f32 h = cross(root, left, goal) > 0.0f ? between(root, left) + between(left, goal) : cross(root, right, goal) < 0.0f ? between(root, right) + between(right, goal) : between(root, goal);
            const f32 f = to == m_goalRef ? g + (cross(root, left, m_goal) > 0.0f ? between(root, left) + between(left, m_goal) : cross(root, right, m_goal) < 0.0f ? between(root, right) + between(right, m_goal) : between(root, m_goal)) : g + h;
            if (f > m_firstLength - 0.01f || !rootIsBest(root, g)) return;
            Sight s;
            s.ref = to;
            s.parent = parent;
            s.root = root;
            s.left = left;
            s.right = right;
            s.g = g;
            s.f = f;
            s.corners = corners;
            s.from = side ^ 1u;
            m_sights.push_back(s);
            m_heap.push_back(static_cast<u32>(m_sights.size() - 1));
            std::push_heap(m_heap.begin(), m_heap.end(), [&](u32 a, u32 b) { return m_sights[a].f > m_sights[b].f; });
        }

        void PathSearch::beginSights(const NavMesh& mesh)
        {
            m_second = true;
            m_sights.clear();
            m_roots.clear();
            m_heap.clear();
            m_looked = 0;
            const PolyRef from = m_nodes[0].ref;
            Sight s;
            s.ref = from;
            m_sights.push_back(s);
            const Tile* t = nullptr;
            if (!mesh.poly(from, &t)) return;
            const Vec3 corner = (t->origin - m_origin).toFloat();
            mesh.waysOut(from, [&](PolyRef to, const Link& l, const Tile&) {
                if (const Poly* p = mesh.poly(to); p && p->cost <= 1.0f) look(0, to, l.side, {}, 0.0f, corner + l.left, corner + l.right, l.corners);
            });
        }

        bool PathSearch::stepSights(const NavMesh& mesh, u32& budget)
        {
            while (budget > 0)
            {
                if (m_heap.empty() || m_looked >= m_maxNodes) return true;  // the first path is as good as it gets, or good enough
                std::pop_heap(m_heap.begin(), m_heap.end(), [&](u32 a, u32 b) { return m_sights[a].f > m_sights[b].f; });
                const u32 cur = m_heap.back();
                m_heap.pop_back();
                const Sight s = m_sights[cur];
                --budget;
                ++m_looked;
                if (s.ref == m_goalRef) { m_shorter = true; m_found = cur; return true; }
                const Tile* t = nullptr;
                if (!mesh.poly(s.ref, &t) || !rootIsBest(s.root, s.g)) continue;
                const Vec3 origin = (t->origin - m_origin).toFloat();
                mesh.waysOut(s.ref, [&](PolyRef to, const Link& l, const Tile&) {
                    const Poly* p = mesh.poly(to);
                    if (!p || p->cost > 1.0f) return;
                    // Along the portal from its right end (0) to its left end (1): what the root sees, and what lies around a corner.
                    const Vec3 a = origin + l.right, b = origin + l.left;
                    if (l.side == s.from)
                    {
                        // Out again on the side it came in by: along a wall whose face is the edge of this polygon.
                        const Vec3 way = s.right - s.left;
                        const f32 on = Vec3::dot((a + b) * 0.5f - s.left, way);
                        if (on > 0.0f && (s.corners & l.corners & 2u)) look(cur, to, l.side, s.right, s.g + between(s.root, s.right), b, a, l.corners);
                        if (on < 0.0f && (s.corners & l.corners & 1u)) look(cur, to, l.side, s.left, s.g + between(s.root, s.left), b, a, l.corners);
                        return;
                    }
                    const auto where = [&](const Vec3& edge, bool rightEdge) {  // where the ray over `edge` crosses it
                        if (between(s.root, edge) < 1e-3f) return rightEdge ? 0.0f : 1.0f;  // it stands on this polygon: it sees all of it
                        const f32 c0 = cross(s.root, edge, a), c1 = cross(s.root, edge, b);
                        if (rightEdge) return c1 <= kBarely ? 1.0f : c0 >= -kBarely ? 0.0f : c0 / (c0 - c1);
                        return c0 >= -kBarely ? 0.0f : c1 <= kBarely ? 1.0f : c0 / (c0 - c1);
                    };
                    const f32 t0 = where(s.right, true), t1 = where(s.left, false);
                    const auto at = [&](f32 k) { return k <= 0.0f ? a : k >= 1.0f ? b : a + (b - a) * k; };
                    const auto ends = [&](f32 k0, f32 k1) { return static_cast<u8>((k1 >= 1.0f ? l.corners & 1u : 0u) | (k0 <= 0.0f ? l.corners & 2u : 0u)); };
                    const f32 least = 1e-3f / (std::max)(between(a, b), 1e-3f);
                    if (t1 - t0 > least) look(cur, to, l.side, s.root, s.g, at(t1), at(t0), ends(t0, t1));
                    if (t0 > least && (s.corners & 2u) && between(s.root, s.right) > 1e-3f) look(cur, to, l.side, s.right, s.g + between(s.root, s.right), at((std::min)(t0, 1.0f)), a, ends(0.0f, t0));
                    if (t1 < 1.0f - least && (s.corners & 1u) && between(s.root, s.left) > 1e-3f) look(cur, to, l.side, s.left, s.g + between(s.root, s.left), b, at((std::max)(t1, 0.0f)), ends(t1, 1.0f));
                });
            }
            return false;
        }

        void PathSearch::result(const NavMesh& mesh, std::vector<DVec3>& points, std::vector<EntityId>& links, std::vector<u32>& tiles)
        {
            tiles.clear();
            if (m_shorter)
            {
                points.clear();
                links.clear();
                const Sight& last = m_sights[m_found];
                points.push_back(m_origin + DVec3(m_goal));
                if (cross(last.root, last.left, m_goal) > 0.0f) points.push_back(m_origin + DVec3(last.left));
                else if (cross(last.root, last.right, m_goal) < 0.0f) points.push_back(m_origin + DVec3(last.right));
                for (u32 i = m_found; i != kNone; i = m_sights[i].parent)
                {
                    tiles.push_back(refTile(m_sights[i].ref));
                    const DVec3 root = m_origin + DVec3(m_sights[i].root);
                    if (m_sights[i].g > 0.0f && (points.back() - root).lengthSq() > 1e-6) points.push_back(root);
                }
                std::reverse(points.begin(), points.end());
            }
            else
            {
                if (m_points.empty()) pullTight(mesh);  // it was stopped early
                points = m_points;
                links = m_links;
                for (const u32 n : m_chain) tiles.push_back(refTile(m_nodes[n].ref));
            }
            std::sort(tiles.begin(), tiles.end());
            tiles.erase(std::unique(tiles.begin(), tiles.end()), tiles.end());
        }

        void PathSearch::pullTight(const NavMesh& mesh)
        {
            std::vector<DVec3>& points = m_points;
            std::vector<EntityId>& links = m_links;
            points.clear();
            links.clear();
            m_chain.clear();
            for (u32 n = m_best; n != kNone; n = m_nodes[n].parent) m_chain.push_back(n);
            std::reverse(m_chain.begin(), m_chain.end());

            Vec3 start{};
            const auto pull = [&](const Vec3& end) {
                m_portals.push_back({ end, end });
                Vec3 apex = start, left = start, right = start;
                usize leftAt = 0, rightAt = 0;
                for (usize i = 0; i < m_portals.size(); ++i)
                {
                    const auto [l, r] = m_portals[i];
                    if (cross(apex, right, r) >= 0.0f)
                    {
                        if (apex == right || cross(apex, left, r) < 0.0f) { right = r; rightAt = i; }
                        else  // the right side crossed the left one: the left one is a corner
                        {
                            points.push_back(m_origin + DVec3(left));
                            apex = right = left;
                            i = rightAt = leftAt;
                            continue;
                        }
                    }
                    if (cross(apex, left, l) <= 0.0f)
                    {
                        if (apex == left || cross(apex, right, l) > 0.0f) { left = l; leftAt = i; }
                        else
                        {
                            points.push_back(m_origin + DVec3(right));
                            apex = left = right;
                            i = leftAt = rightAt;
                            continue;
                        }
                    }
                }
                points.push_back(m_origin + DVec3(end));
                m_portals.clear();
            };

            m_portals.clear();
            for (usize k = 0; k < m_chain.size(); ++k)
            {
                const Node& n = m_nodes[m_chain[k]];
                if (k == 0) continue;
                if (!n.link) { m_portals.push_back({ n.left, n.right }); continue; }
                pull(n.left);
                links.resize(points.size(), ecs::kNullEntity);
                points.push_back(m_origin + DVec3(n.right));
                links.push_back(n.link);
                start = n.right;
            }
            pull(reached() ? m_goal : (mesh.closestOn(m_nodes[m_best].ref, m_origin + DVec3(m_goal)) - m_origin).toFloat());

            // The same place twice (a corner that is also the end) is one point.
            usize out = 0;
            const bool withLinks = !links.empty();
            if (withLinks) links.resize(points.size(), ecs::kNullEntity);
            for (usize i = 0; i < points.size(); ++i)
            {
                const bool linked = withLinks && (links[i] || (i + 1 < points.size() && links[i + 1]));
                if (out > 0 && !linked && (points[i] - points[out - 1]).lengthSq() < 1e-6) continue;
                if (withLinks) links[out] = links[i];
                points[out++] = points[i];
            }
            points.resize(out);
            if (withLinks) links.resize(out);
            m_firstLength = 0.0f;
            for (usize i = 0; i < out; ++i) m_firstLength += static_cast<f32>((points[i] - (i ? points[i - 1] : m_origin)).length());
        }
    } // namespace nav

    // =====================================================================================
    // Which tiles exist
    // =====================================================================================
    void Navigation::Impl::want(u32 key, bool near_)
    {
        Slot& s = slots[key];
        s.lastNeeded = frame;
        if (s.ready || s.building || s.waiting) return;
        s.waiting = true;
        (near_ ? waitingNear : waitingFar).push_back(key);
    }

    void Navigation::Impl::again(u32 key)
    {
        airAgain(key);
        const auto it = slots.find(key);
        if (it == slots.end() || it->second.waiting) return;
        it->second.waiting = true;
        waitingNear.push_back(key);
    }

    void Navigation::Impl::againRange(const DVec3& lo, const DVec3& hi)
    {
        const f64 size = owner.m_settings.tileSize;
        for (i32 tz = static_cast<i32>(std::floor(lo.z / size)); tz <= static_cast<i32>(std::floor(hi.z / size)); ++tz)
            for (i32 tx = static_cast<i32>(std::floor(lo.x / size)); tx <= static_cast<i32>(std::floor(hi.x / size)); ++tx) again(tileKey(tx, tz));
    }

    void Navigation::Impl::needTiles(Scene& scene)
    {
        const NavSettings& set = owner.m_settings;
        const auto around = [&](const DVec3& p, f32 radius, bool nearToo) {
            const f64 size = set.tileSize;
            for (i32 tz = static_cast<i32>(std::floor((p.z - radius) / size)); tz <= static_cast<i32>(std::floor((p.z + radius) / size)); ++tz)
                for (i32 tx = static_cast<i32>(std::floor((p.x - radius) / size)); tx <= static_cast<i32>(std::floor((p.x + radius) / size)); ++tx)
                {
                    const f64 dx = (std::max)({ tx * size - p.x, p.x - (tx + 1) * size, 0.0 }), dz = (std::max)({ tz * size - p.z, p.z - (tz + 1) * size, 0.0 });
                    const f64 d2 = dx * dx + dz * dz;
                    if (d2 <= static_cast<f64>(radius) * radius) want(tileKey(tx, tz), nearToo && d2 < size * size * 0.25);
                }
        };
        // A few agents per frame, and at once those that just asked for a way.
        const auto entities = scene.registry().candidates<NavAgentComponent, TransformComponent>();
        const usize per = (entities.size() + kRounds - 1) / kRounds;
        const auto need = [&](EntityId e) {
            const auto* a = scene.registry().tryGet<NavAgentComponent>(e);
            const auto* t = scene.registry().tryGet<TransformComponent>(e);
            if (!a || !t || scene.registry().has<FlyerComponent>(e)) return;
            around(t->worldPosition, set.streamRadius, true);
            if (a->state != NavAgentState::Moving) return;
            const DVec3 way = a->goal - t->worldPosition;
            const f64 step = (std::max)(static_cast<f64>(set.streamRadius), static_cast<f64>(set.tileSize)) * 0.8;
            const u32 count = static_cast<u32>((std::min)(std::ceil(way.length() / step), 64.0));
            for (u32 i = 1; i <= count; ++i) around(t->worldPosition + way * (static_cast<f64>(i) / count), set.streamRadius, false);
        };
        for (usize i = 0; i < per; ++i) need(entities[(agentCursor + i) % entities.size()]);
        agentCursor = (agentCursor + per) % (std::max)(entities.size(), usize{ 1 });
        for (const EntityId e : asking) if (scene.isValid(e)) if (const auto* a = scene.registry().tryGet<NavAgentComponent>(e); a && !a->pathReady) need(e);
    }

    std::shared_ptr<TileInput> Navigation::Impl::gather(u32 key, Slot& slot, u32 airLayer) const
    {
        const NavSettings& set = owner.m_settings;
        auto in = std::make_shared<TileInput>();
        in->tx = tileX(key);
        in->tz = tileZ(key);
        in->origin = { static_cast<f64>(in->tx) * set.tileSize, 0.0, static_cast<f64>(in->tz) * set.tileSize };
        in->cells = static_cast<u32>((std::max)(std::round(set.tileSize / set.cellSize), 4.0f));
        in->cellSize = set.tileSize / static_cast<f32>(in->cells);
        in->agentRadius = set.agentRadius;
        const bool forAir = airLayer != 0xffffffffu;
        if (forAir)  // T26.6
        {
            const AirLayer l = nav::airLayer(airLayer);
            in->air = true;
            in->cells = l.cells;
            in->cellSize = set.tileSize / static_cast<f32>(l.cells);
            in->agentRadius = l.radius;
        }
        in->agentHeight = set.agentHeight;
        in->maxClimb = set.agentMaxClimb;
        in->minNormalY = std::cos(set.agentMaxSlope * kDegToRad);
        u64 h = 1469598103934665603ull;
        const f32 strip = static_cast<f32>(in->border() + 1) * in->cellSize;

        if (terrain)
        {
            const f32 step = terrain->worldSize / static_cast<f32>(terrain->resolution - 1);
            const f64 left = terrainPlace.x - terrain->worldSize * 0.5, low = terrainPlace.z - terrain->worldSize * 0.5;
            const i32 last = static_cast<i32>(terrain->resolution) - 1;
            const auto index = [&](f64 v, bool up) { return static_cast<i32>(up ? std::ceil(v / step) : std::floor(v / step)); };
            const i32 x0 = (std::max)(index(in->origin.x - strip - left, false), 0), x1 = (std::min)(index(in->origin.x + set.tileSize + strip - left, true), last);
            const i32 z0 = (std::max)(index(in->origin.z - strip - low, false), 0), z1 = (std::min)(index(in->origin.z + set.tileSize + strip - low, true), last);
            if (x1 > x0 && z1 > z0)
            {
                in->groundWidth = static_cast<u32>(x1 - x0 + 1);
                in->groundDepth = static_cast<u32>(z1 - z0 + 1);
                in->groundStep = step;
                in->groundX = static_cast<f32>(left + static_cast<f64>(x0) * step - in->origin.x);
                in->groundZ = static_cast<f32>(low + static_cast<f64>(z0) * step - in->origin.z);
                in->ground.reserve(static_cast<usize>(in->groundWidth) * in->groundDepth);
                for (i32 z = z0; z <= z1; ++z)
                    for (i32 x = x0; x <= x1; ++x) in->ground.push_back(terrain->heights[static_cast<usize>(z) * terrain->resolution + static_cast<usize>(x)] + static_cast<f32>(terrainPlace.y));
                mixAll(h, in->ground.data(), in->ground.size());
                mixAll(h, &in->groundX, 2);
            }
        }
        else if (largeTerrain)
        {
            if (!largeStore) return nullptr;  // still being made: the tile waits
            in->store = largeStore;
            in->storeCorner = largeCorner;
            if (const auto it = largeEdits.find(key); it != largeEdits.end()) slot.edits = it->second;
            mix(h, largeStore->key());
            mix(h, slot.edits);
            mixAll(h, &largeCorner, 1);
        }
        std::vector<EntityId> stands;
        if (const auto it = solidsOf.find(key); it != solidsOf.end()) stands = it->second;
        if (forAir)  // a large flyer keeps away from walls well inside the next tiles
        {
            for (i32 dz = -1; dz <= 1; ++dz)
                for (i32 dx = -1; dx <= 1; ++dx)
                    if (const auto it = solidsOf.find(tileKey(in->tx + dx, in->tz + dz)); (dx || dz) && it != solidsOf.end()) stands.insert(stands.end(), it->second.begin(), it->second.end());
            std::sort(stands.begin(), stands.end(), [](EntityId a, EntityId b) { return a.pack() < b.pack(); });
            stands.erase(std::unique(stands.begin(), stands.end()), stands.end());
        }
        if (!stands.empty())
            for (const EntityId e : stands)
            {
                const Shape& s = solids.at(e).shape;
                NavShape n;
                n.shape = s.kind;
                n.center = (s.center - in->origin).toFloat();
                n.rotation = s.rotation;
                n.half = s.half;
                n.radius = s.radius;
                n.height = s.height;
                if (s.hull || s.mesh) { n.hull = s.hull; n.mesh = s.mesh; n.center = (s.origin - in->origin).toFloat(); n.half = s.scale; mix(h, s.made); }
                in->shapes.push_back(n);
                mix(h, s.kind);
                mixAll(h, &n.center, 1);
                mixAll(h, &n.rotation, 1);
                mixAll(h, &n.half, 1);
                mixAll(h, &n.radius, 2);
            }
        for (const Area& a : areas)
        {
            const Vec3 c = (a.center - in->origin).toFloat();
            const f32 r = a.box.half.length();
            if (c.x + r < 0.0f || c.z + r < 0.0f || c.x - r > set.tileSize || c.z - r > set.tileSize) continue;
            NavArea n = a.box;
            n.center = c;
            in->areas.push_back(n);
            mixAll(h, &n.center, 1);
            mixAll(h, &n.rotation, 1);
            mixAll(h, &n.half, 1);
            mixAll(h, &n.cost, 1);
            mix(h, n.blocked);
        }
        in->hash = h;
        return in;
    }

    void Navigation::Impl::startBuilds(JobSystem* jobs)
    {
        const NavSettings& set = owner.m_settings;
        u32 started = 0;
        const usize look = (std::min)(waitingNear.size() + waitingFar.size(), usize{ 64 });
        const usize fromNear = waitingNear.size();
        for (usize i = 0; i < look && started < set.startsPerFrame && building < set.maxBuildsInFlight; ++i)
        {
            std::deque<u32>& queue = i < fromNear ? waitingNear : waitingFar;
            const u32 key = queue.front();
            queue.pop_front();
            const auto it = slots.find(key);
            if (it == slots.end()) continue;
            Slot& s = it->second;
            std::shared_ptr<TileInput> in;
            // Not twice at the same time, and not more than three times a second, whatever moves there.
            if (s.building || (s.ready && jobs && frame - s.lastStart < 20) || !(in = gather(key, s))) { queue.push_back(key); continue; }
            s.waiting = false;
            if (s.ready && s.hash == in->hash) continue;
            in->serial = s.serial = ++serial;
            s.lastStart = frame;
            s.building = true;
            ++building;
            ++started;
            const auto build = [in, to = finished] {
                const f64 t0 = nowMs();
                Tile t;
                try { t = buildNavTile(*in); }
                catch (const std::exception& ex)
                {
                    ACH_LOG_ERROR("Navigation", "Tile {} {} could not be built: {}", in->tx, in->tz, ex.what());
                    t = {};
                    t.tx = in->tx;
                    t.tz = in->tz;
                    t.origin = in->origin;
                    t.hash = in->hash;
                    t.serial = in->serial;
                }
                t.buildMs = nowMs() - t0;
                {
                    std::scoped_lock lock(to->mutex);
                    to->tiles.push_back(std::move(t));
                }
                to->inFlight.fetch_sub(1, std::memory_order_release);
            };
            finished->inFlight.fetch_add(1, std::memory_order_relaxed);
            if (jobs) (void)jobs->enqueue(build);
            else build();
        }
    }

    void Navigation::Impl::takeTiles()
    {
        {
            std::scoped_lock lock(finished->mutex);
            for (Tile& t : finished->tiles) arrived.push_back(std::move(t));
            finished->tiles.clear();
        }
        const usize count = (std::min)(arrived.size(), static_cast<usize>((std::max)(owner.m_settings.installsPerFrame, 1u)));
        for (usize i = 0; i < count; ++i)
        {
            Tile& t = arrived[i];
            const u32 key = tileKey(t.tx, t.tz);
            const auto it = slots.find(key);
            if (it == slots.end() || it->second.serial != t.serial) continue;  // dropped meanwhile
            Slot& s = it->second;
            s.building = false;
            --building;
            s.ready = true;
            s.hash = t.hash;
            NavStats& st = owner.m_stats;
            ++st.tilesBuiltTotal;
            st.tileBuildMsAvg += (t.buildMs - st.tileBuildMsAvg) / st.tilesBuiltTotal;
            st.tileBuildMsMax = (std::max)(st.tileBuildMsMax, t.buildMs);
            mesh.install(std::move(t));
            changed.push_back(key);
        }
        arrived.erase(arrived.begin(), arrived.begin() + static_cast<std::ptrdiff_t>(count));
    }

    void Navigation::Impl::dropTiles()
    {
        if (slots.size() <= owner.m_settings.maxTiles) return;
        // The one not needed for longest; one per frame is as fast as tiles come.
        const usize over = (std::min)(slots.size() - owner.m_settings.maxTiles, usize{ 4 });
        for (usize n = 0; n < over; ++n)
        {
            auto oldest = slots.end();
            for (auto it = slots.begin(); it != slots.end(); ++it)
                if (oldest == slots.end() || it->second.lastNeeded < oldest->second.lastNeeded) oldest = it;
            if (oldest == slots.end() || frame - oldest->second.lastNeeded < 2 * kRounds) return;  // all are needed
            if (oldest->second.building) --building;
            mesh.remove(oldest->first);
            slots.erase(oldest);
            linksStale = true;
        }
    }

    // =====================================================================================
    // What stands in the world
    // =====================================================================================
    Navigation::Impl::Shape Navigation::Impl::shapeOf(const Scene& scene, EntityId e, const ColliderComponent& c, const TransformComponent& t)
    {
        Shape s;
        s.kind = static_cast<u32>(c.shape);
        DirectX::XMVECTOR sc, rot, at;
        DirectX::XMMatrixDecompose(&sc, &rot, &at, t.world.toXM());
        const Vec3 scale(sc);
        s.rotation = Quat(rot);
        s.center = t.worldPosition + DVec3(s.rotation.rotate(c.offset * scale));
        s.half = c.halfExtents * scale;
        s.radius = c.radius * (std::max)(std::abs(scale.x), std::abs(scale.z));
        s.height = c.height * std::abs(scale.y);
        if (c.shape == ColliderShape::Hull || c.shape == ColliderShape::Mesh)  // T25.1
        {
            s.kind = 0;
            u64 id = c.mesh.id;
            if (!id) if (const auto* r = scene.registry().tryGet<MeshRendererComponent>(e)) id = r->mesh.id;
            const content::MeshAsset* mesh = scene.mesh(id);
            if (!mesh || mesh->cpuVertices.empty() || mesh->cpuIndices.size() < 3) return s;
            const auto solid = [](f32 v) { return std::abs(v) < 0.01f ? 0.01f : v; };
            s.scale  = { solid(scale.x), solid(scale.y), solid(scale.z) };
            s.origin = s.center;
            s.made   = mesh->id * 31 + mesh->revision;
            const auto* rb = scene.registry().tryGet<RigidBodyComponent>(e);
            AABB box{};
            if (c.shape == ColliderShape::Mesh && !(rb && rb->bodyType == RigidBodyType::Dynamic)) { s.mesh = physics::collisionMeshOf(*mesh); box = { s.mesh->bounds.min * s.scale, s.mesh->bounds.max * s.scale }; }
            else { s.hull = physics::hullOf(*mesh, s.scale); box = s.hull->bounds; }
            const Vec3 a = Vec3::min(box.min, box.max), b = Vec3::max(box.min, box.max);
            s.half    = (b - a) * 0.5f;
            s.center += DVec3(s.rotation.rotate((a + b) * 0.5f));
        }
        return s;
    }

    namespace
    {
        // Half the size of a shape along the world's axes.
        Vec3 extentOf(const Navigation::Impl::Shape& s)
        {
            if (s.kind == 1) return { s.radius, s.radius, s.radius };
            const Vec3 x = s.rotation.rotate({ 1, 0, 0 }), y = s.rotation.rotate({ 0, 1, 0 }), z = s.rotation.rotate({ 0, 0, 1 });
            if (s.kind == 2)
            {
                const f32 shaft = (std::max)(s.height * 0.5f - s.radius, 0.0f);
                return { std::abs(y.x) * shaft + s.radius, std::abs(y.y) * shaft + s.radius, std::abs(y.z) * shaft + s.radius };
            }
            return { std::abs(x.x) * s.half.x + std::abs(y.x) * s.half.y + std::abs(z.x) * s.half.z, std::abs(x.y) * s.half.x + std::abs(y.y) * s.half.y + std::abs(z.y) * s.half.z,
                     std::abs(x.z) * s.half.x + std::abs(y.z) * s.half.y + std::abs(z.z) * s.half.z };
        }

        u64 hashOf(const ColliderComponent& c)
        {
            u64 h = 1469598103934665603ull;
            mix(h, static_cast<u64>(c.shape));
            mixAll(h, &c.halfExtents, 1);
            mixAll(h, &c.radius, 1);
            mixAll(h, &c.height, 1);
            mixAll(h, &c.offset, 1);
            mix(h, c.mesh.id);
            return h;
        }

        // Colliders that a character carries (a weapon, its own body) are not ground.
        bool carried(const Scene& scene, EntityId e)
        {
            for (u32 depth = 0; depth < 16 && scene.isValid(e); ++depth, e = scene.parentOf(e))
                if (scene.registry().has<CharacterControllerComponent>(e) || scene.registry().has<NavAgentComponent>(e)) return true;
            return false;
        }
    }

    void Navigation::Impl::dropSolid(EntityId e)
    {
        const auto it = solids.find(e);
        if (it == solids.end()) return;
        const Solid& s = it->second;
        for (i32 tz = s.tz0; tz <= s.tz1; ++tz)
            for (i32 tx = s.tx0; tx <= s.tx1; ++tx)
            {
                const u32 key = tileKey(tx, tz);
                if (const auto l = solidsOf.find(key); l != solidsOf.end())
                {
                    std::erase(l->second, e);
                    if (l->second.empty()) solidsOf.erase(l);
                }
                again(key);
            }
        solids.erase(it);
    }

    void Navigation::Impl::putSolid(EntityId e, const Shape& shape, const Mat4& world, u64 colliderHash)
    {
        dropSolid(e);
        const f32 size = owner.m_settings.tileSize, strip = owner.m_settings.agentRadius + 3.0f * owner.m_settings.cellSize;
        const Vec3 half = extentOf(shape);
        Solid s{ e, shape };
        s.world = world;
        s.colliderHash = colliderHash;
        const auto index = [&](f64 v) { return static_cast<i32>(std::floor(v / size)); };
        s.tx0 = index(shape.center.x - half.x - strip);
        s.tx1 = index(shape.center.x + half.x + strip);
        s.tz0 = index(shape.center.z - half.z - strip);
        s.tz1 = index(shape.center.z + half.z + strip);
        for (i32 tz = s.tz0; tz <= s.tz1; ++tz)
            for (i32 tx = s.tx0; tx <= s.tx1; ++tx)
            {
                solidsOf[tileKey(tx, tz)].push_back(e);
                again(tileKey(tx, tz));
            }
        solids.emplace(e, s);
    }

    void Navigation::Impl::lookAtCollider(Scene& scene, EntityId e)
    {
        ecs::Registry& reg = scene.registry();
        const auto* c = reg.tryGet<ColliderComponent>(e);
        const auto* t = reg.tryGet<TransformComponent>(e);
        const auto known = solids.find(e);
        if (!c || !t) return;
        const auto* rb = reg.tryGet<RigidBodyComponent>(e);
        const bool moves = rb && rb->bodyType != RigidBodyType::Static;
        if (moves && bodies.contains(e)) return;  // looked at every frame
        const u64 h = hashOf(*c);
        if (!moves && !c->isTrigger && !reg.has<BreakableComponent>(e) && known != solids.end() && known->second.colliderHash == h && std::memcmp(&known->second.world, &t->world, sizeof(Mat4)) == 0) return;
        const auto* breaks = reg.tryGet<BreakableComponent>(e);  // T25.9
        if (c->isTrigger || (breaks && breaks->opened) || carried(scene, e)) { dropSolid(e); return; }
        const Shape s = shapeOf(scene, e, *c, *t);
        if (!moves) { bodies.erase(e); putSolid(e, s, t->world, h); return; }
        // A body met for the first time counts as at rest: a door stands where the designer put it.
        Body b{ e, s, s.center, s.rotation, t->world };
        b.small_ = extentOf(s).y < 0.12f;  // litter
        b.still = kRestFrames;
        b.inMesh = !b.small_;
        if (b.inMesh) putSolid(e, s, t->world, h);
        bodies.emplace(e, b);
    }

    void Navigation::Impl::lookAtColliders(Scene& scene)
    {
        const auto entities = scene.registry().candidates<ColliderComponent, TransformComponent>();
        const usize count = entities.size();
        if (count == 0 && solids.empty()) return;
        const bool newWorld = count > 0 && !(entities[0] == firstCollider);  // another scene: all of it now
        if (newWorld) { firstCollider = entities[0]; colliderCursor = 0; }
        const usize per = newWorld ? count : (count + kRounds - 1) / kRounds;
        for (usize i = colliderCount; !newWorld && i < count; ++i) lookAtCollider(scene, entities[i]);  // new ones are at the end
        for (usize i = 0; i < per; ++i) lookAtCollider(scene, entities[(colliderCursor + i) % count]);
        colliderCount = count;
        colliderCursor += per;
        if (colliderCursor < count) return;
        // Once around: what is gone leaves the ground.
        colliderCursor = 0;
        std::vector<EntityId> gone;
        for (const auto& [e, s] : solids)
            if (!scene.isValid(e) || !scene.registry().has<ColliderComponent>(e)) gone.push_back(e);
        for (const EntityId e : gone) dropSolid(e);
    }

    void Navigation::Impl::lookAtBodies(Scene& scene, f32 dt)
    {
        ecs::Registry& reg = scene.registry();
        for (auto it = bodies.begin(); it != bodies.end();)
        {
            Body& b = it->second;
            const auto* c = reg.isAlive(b.e) ? reg.tryGet<ColliderComponent>(b.e) : nullptr;
            const auto* t = c ? reg.tryGet<TransformComponent>(b.e) : nullptr;
            const auto* rb = c ? reg.tryGet<RigidBodyComponent>(b.e) : nullptr;
            if (!t || !rb || rb->bodyType == RigidBodyType::Static || c->isTrigger)
            {
                dropSolid(b.e);
                it = bodies.erase(it);
                continue;
            }
            ++it;
            if (std::memcmp(&b.world, &t->world, sizeof(Mat4)) != 0)
            {
                const DVec3 before = b.shape.center;
                b.shape = shapeOf(scene, b.e, *c, *t);
                b.world = t->world;
                b.velocity = dt > 1e-5f ? (b.shape.center - before).toFloat() / dt : Vec3{};
                if (b.velocity.lengthSq() > 900.0f) b.velocity = {};  // it was put somewhere else
                const Quat &q = b.shape.rotation, &r = b.restRotation;
                if ((b.shape.center - b.restCenter).lengthSq() > 0.05 * 0.05 || std::abs(q.x * r.x + q.y * r.y + q.z * r.z + q.w * r.w) < 0.9996f)
                {
                    b.restCenter = b.shape.center;
                    b.restRotation = b.shape.rotation;
                    b.still = 0;
                    if (b.inMesh) { dropSolid(b.e); b.inMesh = false; }
                }
            }
            else b.velocity = {};
            if (b.still < kRestFrames) ++b.still;
            else if (!b.inMesh && !b.small_) { putSolid(b.e, b.shape, b.world, 0); b.inMesh = true; }
        }
    }

    void Navigation::Impl::lookAtTerrain(Scene& scene)
    {
        terrain = nullptr;
        largeTerrain = nullptr;
        scene.registry().each<TerrainComponent, TransformComponent>([&](EntityId, const TerrainComponent& tc, const TransformComponent& t) {
            if (terrain || tc.resolution < 2 || tc.heights.size() != static_cast<usize>(tc.resolution) * tc.resolution) return;
            terrain = &tc;
            terrainPlace = t.worldPosition;
        });
        if (!terrain)
            scene.registry().each<LargeTerrainComponent, TransformComponent>([&](EntityId, const LargeTerrainComponent& tc, const TransformComponent& t) {
                if (largeTerrain) return;
                largeTerrain = &tc;
                largeCorner = largeTerrainCorner(tc, t);
            });
        const std::shared_ptr<content::TerrainStore> store = largeTerrain ? largeTerrain->store : nullptr;
        std::vector<u64> edited;
        if (store != largeStore)
        {
            largeStore = store;
            largeCursor = 0;
            largeEdits.clear();
            if (store) store->changesSince(largeCursor, edited);  // already in it
            for (const auto& [key, s] : slots) again(key);
            return;
        }
        if (!store) return;
        store->changesSince(largeCursor, edited);
        for (const u64 key : edited)
        {
            if ((key >> 40) != 0) continue;  // coarser levels follow from this one
            const f64 side = content::kTerrainQuads * content::kTerrainSpacing;
            const DVec3 lo = largeCorner + DVec3{ static_cast<f64>(key & 0xfffffu) * side, 0, static_cast<f64>((key >> 20) & 0xfffffu) * side };
            const f64 size = owner.m_settings.tileSize;
            for (i32 tz = static_cast<i32>(std::floor((lo.z - 1.0) / size)); tz <= static_cast<i32>(std::floor((lo.z + side + 1.0) / size)); ++tz)
                for (i32 tx = static_cast<i32>(std::floor((lo.x - 1.0) / size)); tx <= static_cast<i32>(std::floor((lo.x + side + 1.0) / size)); ++tx)
                {
                    ++largeEdits[tileKey(tx, tz)];
                    again(tileKey(tx, tz));
                }
        }
    }

    void Navigation::Impl::lookAtAreas(Scene& scene)
    {
        u64 h = 1;
        const auto each = [&](auto&& fn) { scene.registry().each<NavAreaComponent, TransformComponent>(fn); };
        each([&](EntityId, const NavAreaComponent& a, const TransformComponent& t) {
            mixAll(h, &a.halfExtents, 1);
            mixAll(h, &a.cost, 1);
            mix(h, a.blocked);
            mixAll(h, &t.world, 1);
        });
        if (h == areasHash) return;
        const auto rebuild = [&] {
            for (const Area& a : areas) { const f64 r = a.box.half.length() + 1.0; againRange(a.center - DVec3{ r, 0, r }, a.center + DVec3{ r, 0, r }); }
        };
        areasHash = h;
        rebuild();
        areas.clear();
        each([&](EntityId e, const NavAreaComponent& a, const TransformComponent& t) {
            ColliderComponent box;
            box.halfExtents = a.halfExtents;
            const Shape s = shapeOf(scene, ecs::kNullEntity, box, t);
            areas.push_back({ e, { {}, s.rotation, s.half, (std::max)(a.cost, 1.0f), a.blocked }, s.center });
        });
        rebuild();
    }

    void Navigation::Impl::lookAtLinks(Scene& scene)
    {
        u64 h = 1;
        scene.registry().each<NavLinkComponent, TransformComponent>([&](EntityId e, const NavLinkComponent& l, const TransformComponent& t) {
            mix(h, e.pack());
            mixAll(h, &l.start, 1);
            mixAll(h, &l.end, 1);
            mixAll(h, &l.cost, 1);
            mix(h, l.bidirectional);
            mixAll(h, &t.world, 1);
        });
        if (h == linksHash && !linksStale && (changed.empty() || h == 1)) return;
        linksHash = h;
        linksStale = false;
        offLinks.clear();
        scene.registry().each<NavLinkComponent, TransformComponent>([&](EntityId e, const NavLinkComponent& l, const TransformComponent& t) {
            DVec3 a = t.worldPosition + DVec3(t.world.transformVector(l.start)), b = t.worldPosition + DVec3(t.world.transformVector(l.end));
            const PolyRef pa = mesh.nearest(a, 1.0f, 1.0f, 1.5f, a), pb = mesh.nearest(b, 1.0f, 1.0f, 1.5f, b);
            if (!pa || !pb) return;
            offLinks[pa].push_back({ pb, a, b, l.cost, e });
            if (l.bidirectional) offLinks[pb].push_back({ pa, b, a, l.cost, e });
        });
    }

    // =====================================================================================
    // Paths
    // =====================================================================================
    void Navigation::Impl::ask(NavAgentComponent& a)
    {
        a.askedGoal = a.goal;
        ++a.requestSerial;
    }

    void Navigation::Impl::giveUp(EntityId e, NavAgentComponent& a)
    {
        a.state = NavAgentState::Failed;
        a.pathReady = false;
        a.velocity = {};
        a.pathSerial = a.requestSerial;
        owner.m_events.push_back({ Event::Kind::Failed, e });
        ++owner.m_stats.pathFailedTotal;
    }

    void Navigation::Impl::runSearches(Scene& scene)
    {
        u32 budget = owner.m_settings.pathNodesPerFrame;
        const auto valid = [&](EntityId e) { return scene.isValid(e) ? scene.registry().tryGet<NavAgentComponent>(e) : nullptr; };
        bool begin = false;
        if (searching && !changed.empty() && searchRestarts < 3) { begin = true; ++searchRestarts; }  // polygons it knows may be others now
        while (budget > 0)
        {
            if (!searching)
            {
                if (asking.empty()) return;
                searching = asking.front();
                asking.pop_front();
                searchRestarts = 0;
                begin = true;
            }
            NavAgentComponent* a = valid(searching);
            const auto* t = a ? scene.registry().tryGet<TransformComponent>(searching) : nullptr;
            if (!a || !t || a->state != NavAgentState::Moving)
            {
                if (a) a->pathSerial = a->requestSerial;
                searching = ecs::kNullEntity;
                continue;
            }
            if (begin)
            {
                begin = false;
                --budget;
                searchSerial = a->requestSerial;
                DVec3 start = t->worldPosition, goal = a->askedGoal;
                const PolyRef from = mesh.nearest(start, 1.5f, 1.0f, 3.0f, start);
                if (!from)  // no ground under it yet
                {
                    a->pathSerial = a->requestSerial;
                    a->wait = 0.1f;
                    searching = ecs::kNullEntity;
                    continue;
                }
                const PolyRef to = mesh.nearest(goal, 1.5f, 1.5f, 3.0f, goal);
                search.begin(mesh, from, start, to, goal, 6000);
            }
            if (!search.step(mesh, offLinks, budget)) return;
            const EntityId e = searching;
            searching = ecs::kNullEntity;
            if (searchSerial != a->requestSerial || a->link)  // it wants to go somewhere else by now, or is in the middle of a jump
            {
                asking.push_back(e);
                if (a->link) return;
                continue;
            }
            a->pathSerial = a->requestSerial;
            search.result(mesh, a->path, a->pathLinks, a->pathTiles);
            a->pathIndex = 0;
            a->pathPartial = !search.reached();
            a->pathReady = true;
            a->pathRest = 0.0f;
            for (usize i = 1; i < a->path.size(); ++i) a->pathRest += static_cast<f32>((a->path[i] - a->path[i - 1]).length());
            a->pathLeft = a->pathRest + static_cast<f32>((a->path[0] - t->worldPosition).length());
            ++(a->pathPartial ? owner.m_stats.pathPartialTotal : owner.m_stats.paths);
        }
    }

    // =====================================================================================
    // Agents
    // =====================================================================================
    namespace
    {
        [[nodiscard]] u32 cellHash(i32 x, i32 z, usize mask) { return static_cast<u32>((static_cast<u32>(x) * 73856093u ^ static_cast<u32>(z) * 19349663u) & mask); }
        [[nodiscard]] i32 cellOf(f64 v) { return static_cast<i32>(std::floor(v / kGrid)); }
    }

    void Navigation::Impl::fillGrids(const Scene& scene)
    {
        const auto sizeFor = [](usize n) { usize s = 64; while (s < n * 2) s *= 2; return s; };
        walkerHead.assign(sizeFor(walkers.size()), kNone);
        walkerNext.resize(walkers.size());
        for (u32 i = 0; i < walkers.size(); ++i)
        {
            const u32 h = cellHash(cellOf(walkers[i].pos.x), cellOf(walkers[i].pos.z), walkerHead.size() - 1);
            walkerNext[i] = walkerHead[h];
            walkerHead[h] = i;
        }
        // Bodies on the move, and trees (they stand around the camera only, so they are no part of the mesh).
        obstacles.clear();
        obstacleCells.clear();
        for (const auto& [e, b] : bodies)
            if (!b.inMesh && !b.small_) obstacles.push_back({ &b, b.shape.center, 0.0f, 0.0f });
        for (const Scene::Trunk& k : scene.trunks()) obstacles.push_back({ nullptr, k.base, k.radius, k.height });
        if (obstacles.empty()) return;
        obstacleHead.assign(sizeFor(obstacles.size() * 2), kNone);
        for (u32 i = 0; i < obstacles.size(); ++i)
        {
            const Obstacle& o = obstacles[i];
            const Vec3 half = o.body ? extentOf(o.body->shape) : Vec3{ o.radius, 0, o.radius };
            for (i32 z = cellOf(o.base.z - half.z); z <= cellOf(o.base.z + half.z); ++z)
                for (i32 x = cellOf(o.base.x - half.x); x <= cellOf(o.base.x + half.x); ++x)
                {
                    u32& head = obstacleHead[cellHash(x, z, obstacleHead.size() - 1)];
                    obstacleCells.push_back({ i, head });
                    head = static_cast<u32>(obstacleCells.size() - 1);
                }
        }
    }

    bool Navigation::Impl::followPath(Walker& w, f32 dt)
    {
        NavAgentComponent& a = *w.a;
        a.wait = (std::max)(a.wait - dt, 0.0f);
        const bool waiting = a.requestSerial != a.pathSerial;
        const auto askFor = [&] {
            if (!waiting) asking.push_back(w.e);
            ask(a);
        };
        if (!(a.goal == a.askedGoal))
        {
            // Another goal. One that only moves on a little (somebody it runs after) is asked for a few times a second.
            const f64 far_ = (a.goal - w.pos).length(), moved = (a.goal - a.askedGoal).length();
            if (!a.pathReady || moved > (std::max)(far_ * 0.25, 0.5)) { a.pathReady &= moved < far_; a.retries = 0; a.lost = 0.0f; askFor(); }
            else if (!waiting && a.wait <= 0.0f) { a.wait = 0.2f; askFor(); }
        }
        else if (!a.pathReady && !waiting && a.wait <= 0.0f) askFor();

        if (!a.pathReady)
        {
            if (!a.poly) { a.lost += dt; if (a.lost > 5.0f) giveUp(w.e, a); }
            return false;
        }
        a.lost = 0.0f;

        const auto linkTo = [&](u32 i) { return i < a.pathLinks.size() ? a.pathLinks[i] : ecs::kNullEntity; };
        while (a.pathIndex < a.path.size())
        {
            const u32 i = a.pathIndex;
            const DVec3& p = a.path[i];
            const f32 here = flatDistance(w.pos, p);
            const bool last = i + 1 == a.path.size();
            if (!last && linkTo(i + 1))
            {
                if (here > 0.3f || std::abs(p.y - w.pos.y) > 1.5) break;
                a.link = linkTo(i + 1);
                a.linkFrom = w.pos;
                a.linkTo = a.path[i + 1];
                a.linkTime = 0.0f;
                a.linkSeconds = 0.0f;
                a.linkWait = 0.0f;
                a.velocity = {};
                owner.m_events.push_back({ Event::Kind::Link, w.e, a.link });
            }
            else
            {
                bool past = here <= (last ? a.stopDistance : (std::max)(0.25f, a.radius * 0.75f));
                if (!past && !last)  // pushed aside, but it is behind
                {
                    const DVec3 leg = a.path[i + 1] - p, to = w.pos - p;
                    past = here < 2.0f && leg.x * to.x + leg.z * to.z > 0.0;
                    if (past && a.poly)  // and nothing between it and the way that goes on there
                    {
                        const f64 l = leg.length();
                        DVec3 at = w.pos;
                        PolyRef ref = a.poly;
                        past = !mesh.walk(at, ref, p + leg * ((std::min)(l, 2.0) / (std::max)(l, 1e-6)) - w.pos, false);
                    }
                }
                if (!past) break;
            }
            if (!last) a.pathRest = (std::max)(a.pathRest - static_cast<f32>((a.path[i + 1] - p).length()), 0.0f);
            ++a.pathIndex;
            if (a.link) return true;
        }
        a.pathLeft = a.pathIndex < a.path.size() ? a.pathRest + static_cast<f32>((a.path[a.pathIndex] - w.pos).length()) : 0.0f;

        if (a.pathIndex < a.path.size())
        {
            // A path that stops short goes on while it walks.
            if (a.pathPartial && !waiting && a.wait <= 0.0f && a.pathLeft < a.speed * 1.5f && a.retries == 0) { a.wait = 1.0f; askFor(); }
            return true;
        }
        if (!a.pathPartial)
        {
            a.state = NavAgentState::Arrived;
            a.pathReady = false;
            a.velocity = {};
            a.retries = 0;
            a.pathSerial = a.requestSerial;
            owner.m_events.push_back({ Event::Kind::Arrived, w.e });
            return false;
        }
        // As near as it got. Tiles may still come, a door may open: a few more tries.
        const f32 left = static_cast<f32>((a.goal - w.pos).length());
        if (a.retries == 0 || left < a.nearestYet - 1.0f) { a.retries = 0; a.nearestYet = left; }
        if (++a.retries > 8) giveUp(w.e, a);
        else
        {
            a.pathReady = false;
            a.wait = 0.25f;
            ++owner.m_stats.pathRepairedTotal;
        }
        return false;
    }

    // Jumping, climbing, going through a door: along the link, whatever is below.
    bool Navigation::Impl::onLink(Scene& scene, Walker& w, f32 dt)
    {
        NavAgentComponent& a = *w.a;
        if (!a.link) return false;
        const auto* l = scene.isValid(a.link) ? scene.registry().tryGet<NavLinkComponent>(a.link) : nullptr;
        const Vec3 way = (a.linkTo - a.linkFrom).toFloat();
        const f32 across = flat(way), climb = std::abs(way.y);
        const NavLinkKind kind = l ? l->kind : NavLinkKind::Door;
        if (a.linkSeconds <= 0.0f)
        {
            a.linkWait = l ? l->wait : 0.0f;
            a.linkSeconds = kind == NavLinkKind::Ladder ? climb / 1.5f + across / a.speed : kind == NavLinkKind::Jump ? (std::max)(across / (std::max)(a.speed, 3.0f), 0.45f) : across / a.speed;
            a.linkSeconds = (std::max)(a.linkSeconds, 0.05f);
        }
        a.velocity = {};
        w.velocity = {};
        if (w.cc) { w.cc->aiMove = {}; w.cc->velocity = {}; }
        a.linkWait -= dt;
        if (a.linkWait > 0.0f) return true;
        a.linkTime += dt;
        const f32 t = (std::min)(a.linkTime / a.linkSeconds, 1.0f);
        DVec3 at = a.linkFrom + DVec3(way) * static_cast<f64>(t);
        if (kind == NavLinkKind::Jump) at.y += (0.3f + 0.12f * across + 0.25f * climb) * 4.0f * t * (1.0f - t);
        else if (kind == NavLinkKind::Ladder)
        {
            // Up: first the ladder, then over its edge. Down: the other way round.
            const f32 up = (climb / 1.5f) / a.linkSeconds, first = way.y > 0.0f ? up : 1.0f - up;
            const f32 one = first > 1e-4f ? (std::min)(t / first, 1.0f) : 1.0f, two = first < 0.9999f ? (std::max)(t - first, 0.0f) / (1.0f - first) : 0.0f;
            const f32 rise = way.y > 0.0f ? one : two, over = way.y > 0.0f ? two : one;
            at = a.linkFrom + DVec3{ way.x * over, way.y * rise, way.z * over };
        }
        a.velocity = DVec3(way) * static_cast<f64>(1.0f / a.linkSeconds);
        a.pathLeft = a.pathRest + static_cast<f32>((a.linkTo - at).length());
        w.next = at;
        if (t >= 1.0f)
        {
            a.link = ecs::kNullEntity;
            a.poly = 0;
            // The end of the link was path[pathIndex].
            if (a.pathIndex + 1 < a.path.size()) a.pathRest = (std::max)(a.pathRest - static_cast<f32>((a.path[a.pathIndex + 1] - a.path[a.pathIndex]).length()), 0.0f);
            ++a.pathIndex;
        }
        return true;
    }

    Vec3 Navigation::Impl::wanted(const Walker& w) const
    {
        // A little ahead along the path, not at the corner itself: a crowd that aims at one point meets there.
        const NavAgentComponent& a = *w.a;
        f32 ahead = (std::max)(1.0f, a.speed * 0.5f);
        DVec3 from = w.pos, target = a.path[a.pathIndex];
        for (u32 i = a.pathIndex; i < a.path.size() && ahead > 0.0f; ++i)
        {
            if (i > a.pathIndex && i < a.pathLinks.size() && a.pathLinks[i]) break;
            const f32 leg = flatDistance(from, a.path[i]);
            target = leg > ahead ? from + (a.path[i] - from) * static_cast<f64>(ahead / leg) : a.path[i];
            ahead -= leg;
            from = a.path[i];
        }
        if (a.poly && !(target == a.path[a.pathIndex]))
        {
            DVec3 p = w.pos;
            PolyRef ref = a.poly;
            if (mesh.walk(p, ref, target - w.pos, false)) target = a.path[a.pathIndex];  // around a corner: to the corner
        }
        Vec3 d = (target - w.pos).toFloat();
        d.y = 0.0f;
        const f32 l = d.length();
        if (l < 1e-4f) return {};
        const f32 speed = a.pathPartial ? a.speed : (std::min)(a.speed, std::sqrt(2.0f * (std::max)(a.acceleration, 0.5f) * a.pathLeft) + 0.1f);
        return d * (speed / l);
    }

    Vec3 Navigation::Impl::steer(u32 index, const Vec3& wish)
    {
        Walker& w = walkers[index];
        NavAgentComponent& a = *w.a;
        static thread_local std::vector<HalfPlane> planes;
        planes.clear();
        constexpr u32 kMost = 10;
        constexpr f32 kReach = 4.5f;
        struct Near { f32 d2; u32 i; } found[kMost];
        u32 count = 0;
        const i32 cx = cellOf(w.pos.x), cz = cellOf(w.pos.z);
        for (i32 z = cz - 1; z <= cz + 1; ++z)
            for (i32 x = cx - 1; x <= cx + 1; ++x)
                for (u32 j = walkerHead[cellHash(x, z, walkerHead.size() - 1)]; j != kNone; j = walkerNext[j])
                {
                    const Walker& o = walkers[j];
                    if (j == index || cellOf(o.pos.x) != x || cellOf(o.pos.z) != z || std::abs(o.pos.y - w.pos.y) > 2.0) continue;
                    const Vec3 to = (o.pos - w.pos).toFloat();
                    const f32 d2 = to.x * to.x + to.z * to.z;
                    if (d2 > kReach * kReach || (count == kMost && d2 >= found[kMost - 1].d2)) continue;
                    u32 at = count < kMost ? count++ : kMost - 1;
                    for (; at > 0 && found[at - 1].d2 > d2; --at) found[at] = found[at - 1];
                    found[at] = { d2, j };
                }

        // Bodies on the move and trees: the nearest place on them.
        struct Seen { Vec3 to, velocity; f32 radius; } seen[8];
        u32 things = 0;
        if (!obstacles.empty())
            for (i32 z = cz - 1; z <= cz + 1; ++z)
                for (i32 x = cx - 1; x <= cx + 1; ++x)
                    for (u32 c = obstacleHead[cellHash(x, z, obstacleHead.size() - 1)]; c != kNone && things < 8; c = obstacleCells[c].second)
                    {
                        const Obstacle& o = obstacles[obstacleCells[c].first];
                        Vec3 to = (o.base - w.pos).toFloat();
                        Seen s{ to, {}, o.radius };
                        if (o.body)
                        {
                            // As a capsule along its longer side: that is round enough to get past and close enough to a door.
                            const Vec3 half = extentOf(o.body->shape);
                            if (to.y + half.y < owner.m_settings.agentMaxClimb || to.y - half.y > owner.m_settings.agentHeight) continue;
                            s.velocity = o.body->velocity;
                            if (o.body->shape.kind == 0)
                            {
                                const Quat& q = o.body->shape.rotation;
                                Vec3 side[3] = { q.rotate({ o.body->shape.half.x, 0, 0 }), q.rotate({ 0, o.body->shape.half.y, 0 }), q.rotate({ 0, 0, o.body->shape.half.z }) };
                                std::sort(side, side + 3, [](const Vec3& l, const Vec3& r) { return flat(l) > flat(r); });
                                const f32 length = flat(side[0]), width = flat(side[1]), shaft = (std::max)(length - width, 0.0f);
                                if (shaft > 0.0f)
                                {
                                    const Vec3 dir{ side[0].x / length, 0.0f, side[0].z / length };
                                    s.to = to + dir * std::clamp(-(to.x * dir.x + to.z * dir.z), -shaft, shaft);
                                }
                                s.radius = width * 1.2f;
                            }
                            else s.radius = (std::max)(half.x, half.z);
                        }
                        else if (to.y > owner.m_settings.agentHeight || to.y + o.height < 0.0f) continue;
                        if (flat(s.to) > kReach + s.radius) continue;
                        bool twice = false;  // a large body lies in several cells
                        for (u32 k = 0; k < things; ++k) twice |= (seen[k].to - s.to).lengthSq() < 1e-6f;
                        if (!twice) seen[things++] = s;
                    }
        if (count + things == 0) return wish;

        // Against a stream everybody keeps a little to the right: lanes form, and nobody waits for the other one to choose.
        f32 against = 0.0f;
        const f32 ahead = flat(wish);
        for (u32 k = 0; k < count && ahead > 0.1f; ++k)
        {
            const Walker& o = walkers[found[k].i];
            const Vec3 to = (o.pos - w.pos).toFloat();
            if (to.x * wish.x + to.z * wish.z > 0.0f && o.velocity.x * wish.x + o.velocity.z * wish.z < -0.25f * ahead * ahead) against += 0.12f;
        }
        const Vec3 want = wish + Vec3{ wish.z, 0.0f, -wish.x } * (std::min)(against, 0.4f);

        // Walls first: what the crowd asks for never leads off the ground.
        if (a.poly)
            for (u32 side = 0; side < 4; ++side)
            {
                const Vec3 dir{ side == 0 ? -1.0f : side == 1 ? 1.0f : 0.0f, 0.0f, side == 2 ? -1.0f : side == 3 ? 1.0f : 0.0f };
                DVec3 p = w.pos;
                PolyRef ref = a.poly;
                if (!mesh.walk(p, ref, DVec3(dir) * 0.8, false)) continue;
                planes.push_back({ -dir.x, -dir.z, -flatDistance(p, w.pos) / 0.3f });
            }
        const usize hard = planes.size();
        const Vec3 v = w.velocity;
        HalfPlane h;
        for (u32 k = 0; k < things; ++k)
            if (avoid(seen[k].to, v, seen[k].velocity, seen[k].radius + w.radius + 0.05f, kLookAhead, 1.0f, h)) planes.push_back(h);
        for (u32 k = 0; k < count; ++k)
        {
            const Walker& o = walkers[found[k].i];
            // Somebody stands in its place, or got to the same goal before it, and there is no way past: that is as good as there.
            if (flat(v) < 0.35f * a.speed && o.a->state != NavAgentState::Moving && !a.pathPartial && a.pathLeft < 8.0f && std::sqrt(found[k].d2) < (w.radius + o.radius) * 1.25f)
            {
                const bool inPlace = flatDistance(o.pos, a.goal) < w.radius + o.radius;
                const bool sameGoal = o.a->state == NavAgentState::Arrived && (o.a->goal - a.goal).lengthSq() < 1.0 && flatDistance(o.pos, a.goal) < flatDistance(w.pos, a.goal);
                if (inPlace || sameGoal) a.pathIndex = static_cast<u32>(a.path.size());
            }
            const bool both = o.a->state == NavAgentState::Moving && o.a->avoidance;
            if (avoid((o.pos - w.pos).toFloat(), v, o.velocity, w.radius + o.radius, kLookAhead, both ? 0.5f : 1.0f, h)) planes.push_back(h);
        }
        return chooseVelocity(want, a.speed, planes, hard);
    }

    void Navigation::Impl::pushApart()
    {
        // Two that overlap all the same go apart, half the way each; one that does not walk is not moved.
        for (u32 pass = 0; pass < 2; ++pass)
            for (u32 i = 0; i < walkers.size(); ++i)
            {
                Walker& w = walkers[i];
                if (w.cc || w.a->link || !w.a->avoidance) continue;
                const i32 cx = cellOf(w.pos.x), cz = cellOf(w.pos.z);
                for (i32 z = cz - 1; z <= cz + 1; ++z)
                    for (i32 x = cx - 1; x <= cx + 1; ++x)
                        for (u32 j = walkerHead[cellHash(x, z, walkerHead.size() - 1)]; j != kNone; j = walkerNext[j])
                        {
                            Walker& o = walkers[j];
                            if (j <= i || cellOf(o.pos.x) != x || cellOf(o.pos.z) != z || o.cc || o.a->link || !o.a->avoidance) continue;
                            const bool one = w.a->state == NavAgentState::Moving, two = o.a->state == NavAgentState::Moving;
                            if (!one && !two) continue;
                            Vec3 d = (o.next - w.next).toFloat();
                            if (std::abs(d.y) > 1.5f) continue;
                            d.y = 0.0f;
                            const f32 l = d.length(), over = w.radius + o.radius - l;
                            if (over <= 0.0f) continue;
                            d = l > 1e-4f ? d / l : Vec3{ 1, 0, 0 };
                            const f32 most = (std::min)(over, 0.1f), mine = one && two ? 0.5f : one ? 1.0f : 0.0f;
                            if (mine > 0.0f && w.a->poly) (void)mesh.walk(w.next, w.a->poly, DVec3(d) * static_cast<f64>(-most * mine), true);
                            if (mine < 1.0f && o.a->poly) (void)mesh.walk(o.next, o.a->poly, DVec3(d) * static_cast<f64>(most * (1.0f - mine)), true);
                        }
            }
    }

    void Navigation::Impl::walk(Scene& scene, JobSystem* jobs, f32 dt)
    {
        ecs::Registry& reg = scene.registry();
        walkers.clear();
        reg.each<NavAgentComponent, TransformComponent>([&](EntityId e, NavAgentComponent& a, TransformComponent& t) {
            if ((scene.localPlayer() > 0 && reg.has<NetworkComponent>(e)) || reg.has<FlyerComponent>(e)) return;  // T25.8, T26.6
            Walker w{ e, &a, &t, reg.tryGet<CharacterControllerComponent>(e), t.worldPosition, t.worldPosition };
            w.velocity = w.cc ? Vec3{ w.cc->velocity.x, 0.0f, w.cc->velocity.z } : Vec3{ static_cast<f32>(a.velocity.x), 0.0f, static_cast<f32>(a.velocity.z) };
            w.radius = a.radius;
            w.root = !scene.parentOf(e);
            walkers.push_back(w);
        });
        fillGrids(scene);

        for (u32 i = 0; i < walkers.size(); ++i)
        {
            Walker& w = walkers[i];
            NavAgentComponent& a = *w.a;
            if (a.state != NavAgentState::Moving)
            {
                if (w.cc && a.velocity.lengthSq() > 0.0) w.cc->aiMove = {};
                a.velocity = {};
                continue;
            }
            if (!a.link && (!a.poly || !mesh.stillOn(a.poly, w.pos, 1.0f, 1.0f)))
            {
                DVec3 on = w.pos;
                a.poly = mesh.nearest(w.pos, 0.8f, 1.0f, 2.5f, on);
                if (!a.poly) want(mesh.keyAt(w.pos), true);
                else if (!w.cc) w.pos = w.next = on;
            }
            Vec3 wish{};
            if ((a.link || followPath(w, dt)) && dt > 0.0f)
            {
                if (onLink(scene, w, dt)) { place(scene, w, w.next); continue; }
                wish = wanted(w);
            }
            if (dt <= 0.0f || a.state != NavAgentState::Moving) { if (w.cc && dt > 0.0f) w.cc->aiMove = {}; continue; }

            w.wish = w.choice = wish;
            w.steers = true;
        }
        // T26.12: getting past each other is most of the work and changes nothing the others look at
        const auto choose = [this](usize begin, usize end) {
            for (usize i = begin; i < end; ++i)
                if (Walker& w = walkers[i]; w.steers && w.a->avoidance) w.choice = steer(static_cast<u32>(i), w.wish);
        };
        if (owner.m_settings.avoidance)
        {
            if (jobs && walkers.size() > 48) jobs->parallelFor(walkers.size(), 16, choose, jobs->frameThreads()); else choose(0, walkers.size());
        }
        for (Walker& w : walkers)
        {
            if (!w.steers) continue;
            NavAgentComponent& a = *w.a;
            const Vec3 wish = w.wish, choice = w.choice;
            Vec3 v = w.velocity, change = choice - v;
            const f32 most = a.acceleration * dt, l = change.length();
            if (l > most) change = change * (most / l);
            v += change;
            if (v.lengthSq() < 1e-8f) v = {};
            if (!w.cc && a.poly && mesh.walk(w.next, a.poly, DVec3(v) * static_cast<f64>(dt), true))  // a wall took some of it
            {
                v = ((w.next - w.pos) / static_cast<f64>(dt)).toFloat();
                v.y = 0.0f;
            }
            a.velocity = DVec3(v);
            // It wants to walk and does not get on: maybe there is another way by now.
            const Vec3 real = w.cc ? w.velocity : v;
            const f32 got = (real.x * wish.x + real.z * wish.z) / (std::max)(flat(wish), 1e-3f);  // sliding along a wall is not getting on
            a.stuck = flat(wish) > 0.3f && got < 0.1f * flat(wish) ? a.stuck + dt : (std::max)(a.stuck - dt, 0.0f);
            if (a.stuck > 2.0f)
            {
                a.stuck = 0.0f;
                if (a.requestSerial == a.pathSerial) { asking.push_back(w.e); ask(a); ++owner.m_stats.pathRepairedTotal; }
            }
            if (w.cc) w.cc->aiMove = choice;  // the physics has its own acceleration
        }
        if (dt <= 0.0f) return;
        if (owner.m_settings.avoidance) pushApart();
        for (Walker& w : walkers)
        {
            if (w.cc || w.a->link) continue;
            if (!(w.next == w.t->worldPosition)) place(scene, w, w.next);
            const Vec3 v = w.a->velocity.toFloat();
            if (!w.root || flat(v) < 0.2f) continue;
            const Vec3 ahead = w.t->rotation.rotate({ 0, 0, 1 });
            const f32 turn = std::remainder(std::atan2(v.x, v.z) - std::atan2(ahead.x, ahead.z), 2.0f * std::numbers::pi_v<f32>), most = 12.0f * dt;
            w.t->rotation = (Quat::fromAxisAngle({ 0, 1, 0 }, std::clamp(turn, -most, most)) * w.t->rotation).normalized();
        }
    }

    // =====================================================================================
    // One frame
    // =====================================================================================
    void Navigation::Impl::update(Scene& scene, JobSystem* jobs, f32 dt)
    {
        NavStats& st = owner.m_stats;
        if (scene.registry().candidates<NavAgentComponent, TransformComponent>().empty())
        {
            if (!slots.empty()) owner.reset();
            return;
        }
        const f64 t0 = nowMs();
        ++frame;
        changed.clear();
        lookAtTerrain(scene);
        lookAtColliders(scene);
        lookAtBodies(scene, dt);
        lookAtAreas(scene);
        needTiles(scene);
        // One tile per frame is compared with the world again: whatever changed without telling (a landscape that was sculpted) is found.
        if (reviewCursor >= review.size())
        {
            review.clear();
            reviewCursor = 0;
            for (const auto& [key, s] : slots) if (s.ready) review.push_back(key);
        }
        else if (const auto it = slots.find(review[reviewCursor++]); it != slots.end() && it->second.ready && !it->second.waiting && !it->second.building)
            if (const auto in = gather(it->first, it->second); in && in->hash != it->second.hash) again(it->first);
        startBuilds(jobs);
        takeTiles();
        dropTiles();
        lookAtLinks(scene);
        const f64 t1 = nowMs();
        runSearches(scene);
        const f64 t2 = nowMs();
        walk(scene, jobs, dt);

        fly(scene, jobs, dt);  // T26.6

        // Who walks through a tile that changed asks again, and walks on meanwhile.
        if (!changed.empty())
            for (Walker& w : walkers)
            {
                NavAgentComponent& a = *w.a;
                if (!a.pathReady || a.state != NavAgentState::Moving || a.requestSerial != a.pathSerial) continue;
                if (std::none_of(changed.begin(), changed.end(), [&](u32 key) { return std::binary_search(a.pathTiles.begin(), a.pathTiles.end(), key); })) continue;
                asking.push_back(w.e);
                ask(a);
                ++st.pathRepairedTotal;
            }

        st.tiles = static_cast<u32>(mesh.size());
        st.tilesBuilding = building;
        st.tilesWaiting = static_cast<u32>(waitingNear.size() + waitingFar.size());
        st.polys = mesh.polys;
        st.links = mesh.links;
        st.agents = static_cast<u32>(walkers.size());
        st.agentsMoving = static_cast<u32>(std::count_if(walkers.begin(), walkers.end(), [](const Walker& w) { return w.a->state == NavAgentState::Moving; }));
        const f64 t3 = nowMs();
        st.lastStreamMs = t1 - t0;
        st.lastPathMs = t2 - t1;
        st.lastAgentMs = t3 - t2;
        st.lastUpdateMs = t3 - t0;
    }

    // =====================================================================================
    // Public interface
    // =====================================================================================
    Navigation::Navigation() : m_impl(std::make_unique<Impl>(*this)) {}

    Navigation::~Navigation()
    {
        std::scoped_lock lock(g_activeMutex);
        std::erase_if(g_active, [this](const auto& a) { return a.second == this; });
        flush();
    }

    void Navigation::flush()
    {
        while (m_impl->finished->inFlight.load(std::memory_order_acquire) > 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    void Navigation::reset()
    {
        flush();
        m_impl = std::make_unique<Impl>(*this);
        m_events.clear();
        m_stats = {};
    }

    void Navigation::update(Scene& scene, f32 dt)
    {
        if (!enabled) return;
        {
            std::scoped_lock lock(g_activeMutex);
            g_active[&scene] = this;
        }
        m_impl->update(scene, m_jobs, dt);
    }

    Navigation* activeNavigation(const Scene& scene)
    {
        std::scoped_lock lock(g_activeMutex);
        const auto it = g_active.find(&scene);
        return it == g_active.end() ? nullptr : it->second;
    }

    bool Navigation::moveTo(Scene& scene, EntityId entity, const DVec3& goal)
    {
        auto* a = scene.isValid(entity) ? scene.registry().tryGet<NavAgentComponent>(entity) : nullptr;
        if (!a) return false;
        const bool other = a->state != NavAgentState::Moving || (goal - a->goal).lengthSq() > 1.0;
        if (auto* f = scene.registry().tryGet<FlyerComponent>(entity)) f->landing = false;  // T26.6
        a->goal = goal;
        // Who has arrived and is told to go where it stands (somebody keeps next to the player) stays arrived.
        if (a->state == NavAgentState::Arrived && flatDistance(scene.transform(entity).worldPosition, goal) < a->stopDistance + 0.1f && std::abs(scene.transform(entity).worldPosition.y - goal.y) < 1.0) return true;
        if (!other) return true;  // the same way: it notices the small change itself
        // Only the agent itself is touched (scripts call this from several threads); the next update asks for the way.
        a->pathReady = false;
        a->retries = 0;
        a->wait = 0.0f;
        a->lost = 0.0f;
        a->stuck = 0.0f;
        a->state = NavAgentState::Moving;
        return true;
    }

    void Navigation::stopMoving(Scene& scene, EntityId entity)
    {
        auto* a = scene.isValid(entity) ? scene.registry().tryGet<NavAgentComponent>(entity) : nullptr;
        if (!a) return;
        if (auto* cc = scene.registry().tryGet<CharacterControllerComponent>(entity); cc && a->state == NavAgentState::Moving) cc->aiMove = {};
        a->state = NavAgentState::Idle;
        a->path.clear();
        a->pathLinks.clear();
        a->pathIndex = 0;
        a->pathLeft = a->pathRest = 0.0f;
        a->pathReady = false;
        a->velocity = {};
        a->link = ecs::kNullEntity;
    }

    bool Navigation::nearestReachable(const DVec3& from, const DVec3& where, DVec3& out)
    {
        std::vector<DVec3> points;
        bool partial = false;
        if (!enabled || !findPathNow(from, where, points, partial)) return false;
        out = points.back();
        return true;
    }

    bool Navigation::findPathNow(const DVec3& start, const DVec3& goal, std::vector<DVec3>& out, bool& partial)
    {
        out.clear();
        partial = true;
        DVec3 a = start, b = goal;
        const PolyRef from = m_impl->mesh.nearest(start, 1.5f, 1.0f, 3.0f, a);
        if (!from) return false;
        const PolyRef to = m_impl->mesh.nearest(goal, 1.5f, 1.5f, 3.0f, b);
        std::scoped_lock lock(m_impl->atOnceMutex);
        PathSearch& s = m_impl->atOnce;
        s.begin(m_impl->mesh, from, a, to, b, 100000);
        u32 all = 0xffffffffu;
        (void)s.step(m_impl->mesh, m_impl->offLinks, all);
        std::vector<EntityId> links;
        std::vector<u32> tiles;
        s.result(m_impl->mesh, out, links, tiles);
        partial = !s.reached();
        return true;
    }

    bool Navigation::onGround(const DVec3& where, f32 aside, f32 up, f32 down, DVec3& out) const { return enabled && m_impl->mesh.nearest(where, aside, up, down, out) != 0; }

    void Navigation::edges(const DVec3& center, f32 radius, f32 step, std::vector<NavEdge>& out) const
    {
        out.clear();
        if (!enabled) return;
        m_impl->mesh.each([&](u32, const Tile& t) {
            const f64 size = m_settings.tileSize;
            const f32 cx = static_cast<f32>(center.x - t.origin.x), cz = static_cast<f32>(center.z - t.origin.z);
            if (cx < -radius || cz < -radius || cx > size + radius || cz > size + radius) return;
            for (const Poly& p : t.polys)
            {
                if (p.x1 < cx - radius || p.x0 > cx + radius || p.z1 < cz - radius || p.z0 > cz + radius || std::abs(t.origin.y + p.y - center.y) > radius) continue;
                for (u32 side = 0; side < 4; ++side)
                {
                    const bool alongZ = side < 2;
                    const f32 from = alongZ ? p.z0 : p.x0, to = alongZ ? p.z1 : p.x1, fixed = side == 0 ? p.x0 : side == 1 ? p.x1 : side == 2 ? p.z0 : p.z1;
                    const Vec3 over = side == 0 ? Vec3{ -1, 0, 0 } : side == 1 ? Vec3{ 1, 0, 0 } : side == 2 ? Vec3{ 0, 0, -1 } : Vec3{ 0, 0, 1 };
                    // At multiples of `step`, so that small pieces of a long wall do not give more places than a large one.
                    for (f32 k = std::ceil(from / step) * step; k < to; k += step)
                    {
                        const f32 x = alongZ ? fixed : k, z = alongZ ? k : fixed;
                        if (std::hypot(x - cx, z - cz) > radius) continue;
                        const DVec3 on = t.origin + DVec3(Vec3{ x, p.heightAt(x, z), z });
                        if (m_impl->mesh.polyAt(on + DVec3(over * 0.15f), 0.6f, 0.6f)) continue;
                        out.push_back({ on, over });
                    }
                }
            }
        });
        std::ranges::sort(out, [](const NavEdge& a, const NavEdge& b) { return a.at.x != b.at.x ? a.at.x < b.at.x : a.at.z != b.at.z ? a.at.z < b.at.z : a.out.x < b.out.x; });  // tiles come in any order
    }

    void Navigation::invalidateTiles(const DVec3& center, f32 radius)
    {
        const DVec3 r{ radius, 0, radius };
        m_impl->againRange(center - r, center + r);
    }

    void Navigation::debugLines(std::vector<DebugLine>& out, const Scene& scene, EntityId selected, const DVec3& viewCenter) const
    {
        const auto color = [](u32 r, u32 g, u32 b, u32 a) { return r | (g << 8) | (b << 16) | (a << 24); };
        const u32 ground = color(70, 210, 140, 190), costly = color(230, 120, 70, 200), way = color(240, 210, 80, 110), build = color(255, 140, 40, 220), path = color(80, 210, 255, 255), link = color(230, 120, 255, 255);
        const f64 size = m_settings.tileSize, reach = static_cast<f64>(m_settings.streamRadius) + size;
        const auto seen = [&](u32 key) { return std::hypot((tileX(key) + 0.5) * size - viewCenter.x, (tileZ(key) + 0.5) * size - viewCenter.z) < reach; };
        const auto line = [&](const DVec3& a, const DVec3& b, f32 up, u32 c) { out.push_back({ a.toFloat() + Vec3{ 0, up, 0 }, b.toFloat() + Vec3{ 0, up, 0 }, c }); };
        m_impl->mesh.each([&](u32 key, const Tile& t) {
            if (!seen(key)) return;
            for (const Poly& p : t.polys)
            {
                const DVec3 c[4] = { t.origin + DVec3{ p.x0, p.heightAt(p.x0, p.z0), p.z0 }, t.origin + DVec3{ p.x1, p.heightAt(p.x1, p.z0), p.z0 },
                                     t.origin + DVec3{ p.x1, p.heightAt(p.x1, p.z1), p.z1 }, t.origin + DVec3{ p.x0, p.heightAt(p.x0, p.z1), p.z1 } };
                for (u32 i = 0; i < 4; ++i) line(c[i], c[(i + 1) % 4], 0.05f, p.cost > 1.0f ? costly : ground);
            }
            for (const auto& side : t.across)
                for (const Link& l : side) line(t.origin + DVec3(l.left), t.origin + DVec3(l.right), 0.08f, way);
        });
        for (const auto& [key, s] : m_impl->slots)
        {
            if (!s.building || !seen(key)) continue;
            const DVec3 o{ tileX(key) * size, viewCenter.y - 1.0, tileZ(key) * size };
            line(o, o + DVec3{ size, 0, 0 }, 0, build);
            line(o, o + DVec3{ 0, 0, size }, 0, build);
        }
        for (const auto& [ref, list] : m_impl->offLinks)
            for (const OffLink& l : list) line(l.a, l.b, 0.15f, link);
        if (const auto* a = scene.isValid(selected) ? scene.registry().tryGet<NavAgentComponent>(selected) : nullptr; a && a->pathReady)
        {
            DVec3 from = scene.registry().get<TransformComponent>(selected).worldPosition;
            for (usize i = a->pathIndex; i < a->path.size(); ++i) { line(from, a->path[i], 0.2f, path); from = a->path[i]; }
        }
    }
} // namespace acheron::world
