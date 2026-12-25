#include "World.h"
#include <Acheron/World/LargeTerrain.h>
#include <Acheron/World/Terrain.h>
#include <algorithm>
#include <cmath>
#include <immintrin.h>
#include <thread>

// One step: who touches whom, then a few small steps of the solver. Contacts and joints are soft constraints with a stiffness that depends
// on the length of the small step, and every small step ends with a pass without push-out, so that this adds no speed (Macklin et al. 2019,
// "Small steps in physics simulation"; Catto, "Solver2D", box2d.org 2024).
namespace acheron::physics
{
    using namespace world;

    namespace
    {
        constexpr f32 kMargin = 0.02f;         // m: touches are found before they happen
        constexpr f32 kPushOut = 3.0f;         // m/s at most, for things that are in each other
        constexpr f32 kBounceFrom = 1.2f;      // m/s: slower ones do not bounce
        constexpr f32 kSleepAfter = 0.65f;     // s
        constexpr f32 kRolling = 0.02f;        // of the radius: a ball slows down by 0.2 m/s in a second
        constexpr u32 kColours = 32;

        f32 rollOf(const Shape& s) { return s.kind == Shape::Kind::Ball || s.kind == Shape::Kind::Capsule ? s.radius * kRolling : 0.0f; }

        // Runs stages one after another on several threads. Each stage is cut into blocks that any thread takes; nobody goes on before
        // the stage is done. The threads stay together for all of it: waking them for each of the 200 stages would cost more than the work.
        class Stages
        {
        public:
            struct Stage { void* self; void (*fn)(void*, u32, u32); u32 count, block; };
            template <typename Fn> void add(Fn& fn, u32 count, u32 block) { m_stages.push_back({ &fn, [](void* p, u32 b, u32 e) { (*static_cast<Fn*>(p))(b, e); }, count, block }); }
            void clear() { m_stages.clear(); }
            void run(JobSystem* jobs, u32 threads)
            {
                if (!jobs || threads <= 1) { for (const Stage& s : m_stages) if (s.count) s.fn(s.self, 0, s.count); return; }
                if (m_state.size() < m_stages.size()) m_state = std::vector<State>(m_stages.size() * 2);
                for (usize i = 0; i < m_stages.size(); ++i) { m_state[i].next.store(0, std::memory_order_relaxed); m_state[i].done.store(0, std::memory_order_relaxed); }
                std::atomic_thread_fence(std::memory_order_release);
                jobs->parallelFor(threads, 1, [&](usize, usize) { work(); }, threads);
            }

        private:
            struct alignas(64) State { std::atomic<u32> next{ 0 }, done{ 0 }; State() = default; State(const State&) {} State& operator=(const State&) { return *this; } };
            void work()
            {
                for (usize i = 0; i < m_stages.size(); ++i)
                {
                    const Stage& s = m_stages[i];
                    State& st = m_state[i];
                    const u32 blocks = (s.count + s.block - 1) / s.block;
                    for (;;)
                    {
                        const u32 b = st.next.load(std::memory_order_relaxed) < blocks ? st.next.fetch_add(1, std::memory_order_acq_rel) : blocks;
                        if (b >= blocks) break;
                        s.fn(s.self, b * s.block, (std::min)((b + 1) * s.block, s.count));
                        st.done.fetch_add(1, std::memory_order_acq_rel);
                    }
                    for (u32 spins = 0; st.done.load(std::memory_order_acquire) < blocks; ++spins) { if (spins < 2000) _mm_pause(); else std::this_thread::yield(); }
                }
            }
            std::vector<Stage> m_stages;
            std::vector<State> m_state;
        };

        template <typename Fn>
        void spread(JobSystem* jobs, usize count, usize chunk, Fn&& fn)
        {
            if (!count) return;
            if (jobs && count > chunk) jobs->parallelFor(count, chunk, fn, jobs->frameThreads());
            else fn(usize{ 0 }, count);
        }

        bool meets(const AABB& a, const AABB& b)
        {
            return a.min.x <= b.max.x && a.max.x >= b.min.x && a.min.y <= b.max.y && a.max.y >= b.min.y && a.min.z <= b.max.z && a.max.z >= b.min.z;
        }

        Quat turnedBy(const Quat& q, const Vec3& t)
        {
            const f32 l = t.length();
            return l > 1e-9f ? (Quat::fromAxisAngle(t / l, l) * q).normalized() : q;
        }

        // Relative place of a touch in one number: where on the normal, and which way it points. For the points of the last step.
        void takeOver(Touch& t, const Touch* first, const Touch* last)
        {
            for (const Touch* o = first; o != last; ++o)
            {
                if (Vec3::dot(o->normal, t.normal) < 0.95f) continue;
                t.rolled = o->rolled;
                bool used[4]{};
                for (u32 i = 0; i < t.count; ++i)
                {
                    TouchPoint& p = t.points[i];
                    f32 best = 0.05f * 0.05f;
                    u32 pick = 4;
                    for (u32 k = 0; k < o->count; ++k)
                        if (const f32 d = (o->points[k].ra - p.ra).lengthSq(); !used[k] && d < best) { best = d; pick = k; }
                    if (pick == 4) continue;
                    used[pick] = true;
                    const TouchPoint& q = o->points[pick];
                    p.push = q.push;
                    const Vec3 rub = o->t * q.rubT + o->u * q.rubU;
                    p.rubT = Vec3::dot(rub, t.t);
                    p.rubU = Vec3::dot(rub, t.u);
                }
                return;
            }
        }
    }

    // =====================================================================================
    // Who touches whom
    // =====================================================================================
    void World::prepare(Touch& t) const
    {
        const Vec3 n = t.normal;
        const Vec3 side = std::abs(n.y) < 0.9f ? Vec3{ 0, 1, 0 } : Vec3{ 1, 0, 0 };
        t.t = Vec3::cross(n, side).normalized();
        t.u = Vec3::cross(n, t.t);
        const Mover &a = m_movers[t.a], &b = m_movers[t.b];
        t.stiff = a.invMass == 0.0f || b.invMass == 0.0f;
        const f32 turns = a.inv.xx + a.inv.yy + a.inv.zz + b.inv.xx + b.inv.yy + b.inv.zz;
        t.rollMass = turns > 0.0f ? 1.0f / turns : 0.0f;
        for (u32 i = 0; i < t.count; ++i)
        {
            TouchPoint& p = t.points[i];
            const auto massOf = [&](const Vec3& w) {
                const Vec3 x = Vec3::cross(p.ra, w), y = Vec3::cross(p.rb, w);
                const f32 k = a.invMass + b.invMass + Vec3::dot(x, a.inv * x) + Vec3::dot(y, b.inv * y);
                return k > 1e-12f ? 1.0f / k : 0.0f;
            };
            p.mass  = massOf(n);
            p.massT = massOf(t.t);
            p.massU = massOf(t.u);
            const Vec3 v = a.v + Vec3::cross(a.w, p.ra) - b.v - Vec3::cross(b.w, p.rb);
            p.speed = Vec3::dot(v, n);
            p.most  = 0.0f;
        }
    }

    void World::touchPair(u64 key, f32 dt, std::vector<Touch>& out) const
    {
        const u32 ia = static_cast<u32>(key >> 32), ib = static_cast<u32>(key);
        const Slot &a = slots[ia], &b = slots[ib];
        Manifold m[kMostManifolds];
        // Fast ones a little earlier, so that they are not deep in each other first; not so early that they catch on what they only pass.
        const auto thin = [&](const Slot& s) { return s.body != kNone ? bodies[s.body].thin : 1e30f; };
        const f32 early = (std::min)((m_movers[m_moverOf[ia]].v - m_movers[m_moverOf[ib]].v).length() * dt, 0.25f * (std::min)(thin(a), thin(b)));
        f32 sink = kSink;
        if (a.shape.letsThrough() || b.shape.letsThrough())  // T25.7: what comes from below goes through
        {
            const f32 up = (m_movers[m_moverOf[ia]].v.y - m_movers[m_moverOf[ib]].v.y) * (b.shape.letsThrough() ? 1.0f : -1.0f);
            sink = up > 0.1f ? -1.0f : kSink - up * dt * 2.0f;
        }
        const u32 n = collide(a.shape, b.shape, kMargin + early, m, sink);
        const bool slides = (a.fresh || b.fresh) && a.whole && a.whole == b.whole;  // T25.9
        for (u32 i = 0; i < n; ++i)
        {
            Touch& t = out.emplace_back();
            t.key = key;
            t.a = m_moverOf[ia];
            t.b = m_moverOf[ib];
            t.normal = m[i].normal;
            t.friction    = slides ? 0.0f : std::sqrt((std::max)(0.0f, a.friction * b.friction));
            t.restitution = slides ? 0.0f : (std::max)(a.restitution, b.restitution);
            t.roll  = (std::max)(rollOf(a.shape), rollOf(b.shape));
            t.count = m[i].count;
            for (u32 k = 0; k < t.count; ++k)
            {
                t.points[k].ra  = m[i].points[k] - m_movers[t.a].x;
                t.points[k].rb  = m[i].points[k] - m_movers[t.b].x;
                t.points[k].gap = m[i].gaps[k];
            }
        }
    }

    void World::touchTerrain(const Scene& s, u32 slot, f32 dt, std::vector<Touch>& out) const
    {
        const Slot& a = slots[slot];
        const Shape& h = a.shape;
        const Mover& mover = m_movers[m_moverOf[slot]];
        f32 ground = 0.0f;
        Vec3 up{ 0, 1, 0 };
        const Vec3 c = (h.bounds.min + h.bounds.max) * 0.5f;
        const f32 wide = (std::max)(h.bounds.max.x - h.bounds.min.x, h.bounds.max.z - h.bounds.min.z);
        const f32 reach = kMargin + (std::max)(-mover.v.y, 0.0f) * dt;
        const auto groundAt = [&](const Vec3& p, f32& g, Vec3& n) { return groundFor(s, { anchor.x + p.x, anchor.y + h.bounds.min.y, anchor.z + p.z }, g, n); };  // T26.10: a body in a cave as a whole
        const bool under = groundAt(c, ground, up);
        if (!under && wide < 2.0f) return;
        if (under && h.bounds.min.y > ground + reach + wide * 2.0f) return;

        Vec3 points[40], normals[40];
        f32 gaps[40];
        u32 n = 0;
        const auto test = [&](const Vec3& p, f32 radius) {  // a point of the body, or the middle of a round end
            if (n >= 40 || !groundAt(p, ground, up)) return;
            f32 gap = (p.y - ground) * up.y - radius;
            if (radius > 0.0f && gap < reach)  // once more where the round end is nearest
            {
                const Vec3 foot = p - up * radius;
                Vec3 un{ 0, 1, 0 };
                if (f32 g = 0.0f; groundAt(foot, g, un)) { up = un; gap = (std::min)(gap, (foot.y - g) * un.y); }
            }
            if (gap > reach) return;
            points[n]  = p - up * (radius + gap * 0.5f);
            normals[n] = up;
            gaps[n++]  = gap;
        };
        switch (h.kind)
        {
        case Shape::Kind::Ball: test(h.center, h.radius); break;
        case Shape::Kind::Capsule: test(h.center - h.axes[1] * h.halfHeight, h.radius); test(h.center + h.axes[1] * h.halfHeight, h.radius); break;
        case Shape::Kind::Hull: for (const Vec3& p : h.hull->points) test(h.origin + h.out(p), 0.0f); break;
        case Shape::Kind::Box:
            for (i32 i = 0; i < 8; ++i) test(h.center + h.axes[0] * ((i & 1) ? h.half.x : -h.half.x) + h.axes[1] * ((i & 2) ? h.half.y : -h.half.y) + h.axes[2] * ((i & 4) ? h.half.z : -h.half.z), 0.0f);
            break;
        default: return;
        }
        if (wide > 1.5f && (h.kind == Shape::Kind::Box || h.kind == Shape::Kind::Hull))  // hills that poke into it between its corners
        {
            for (i32 z = 0; z < 5; ++z)
                for (i32 x = 0; x < 5 && n < 40; ++x)
                {
                    Vec3 p{ h.bounds.min.x + (h.bounds.max.x - h.bounds.min.x) * (static_cast<f32>(x) + 0.5f) * 0.2f, 0.0f, h.bounds.min.z + (h.bounds.max.z - h.bounds.min.z) * (static_cast<f32>(z) + 0.5f) * 0.2f };
                    if (!groundAt(p, ground, up) || ground < h.bounds.min.y - reach) continue;
                    p.y = (std::min)(ground, h.bounds.max.y);
                    const Nearest q = nearest(h, p);
                    if (q.distance > kMargin || (q.distance > 0.0f && Vec3::dot(q.normal, up) > 0.0f)) continue;
                    points[n]  = p;
                    normals[n] = up;
                    gaps[n++]  = q.distance;
                }
        }
        if (!n) return;
        Manifold m[kMostManifolds];
        const u32 count = gather(points, normals, gaps, n, m);
        for (u32 i = 0; i < count; ++i)
        {
            Touch& t = out.emplace_back();
            t.key = static_cast<u64>(slot) << 32 | kNone;
            t.a = m_moverOf[slot];
            t.b = 0;
            t.normal = m[i].normal;
            t.friction    = a.friction;
            t.restitution = a.restitution;
            t.roll  = rollOf(h);
            t.count = m[i].count;
            for (u32 k = 0; k < t.count; ++k) { t.points[k].ra = m[i].points[k] - mover.x; t.points[k].rb = m[i].points[k]; t.points[k].gap = m[i].gaps[k]; }
        }
    }

    void World::findTouches(Scene& s, f32 dt, JobSystem* jobs, SimPhysicsStats& stats)
    {
        const PhysicsRules& rule = rules();
        m_before.swap(m_touches);
        m_touches.clear();

        const auto enlist = [&](u32 body) {  // a solver body for it
            Body& b = bodies[body];
            Mover m;
            const Vec3 middle = b.rotation.rotate(b.middle);
            m.x = (b.position - anchor).toFloat() + middle;
            m.q = b.rotation;
            m.invMass = b.invMass;
            const Vec3 axes[3]{ b.rotation.rotate({ 1, 0, 0 }), b.rotation.rotate({ 0, 1, 0 }), b.rotation.rotate({ 0, 0, 1 }) };
            m.inv = b.invInertia.turned(axes);
            m.v = b.rb->linearVelocity;
            m.w = b.rb->angularVelocity;
            if (b.rb->plane != world::MotionPlane::Free)  // T25.7
            {
                const bool x = b.rb->plane == world::MotionPlane::AcrossX;
                (x ? m.v.z : m.v.x) = 0.0f;
                m.w   = x ? Vec3{ 0, 0, m.w.z } : Vec3{ m.w.x, 0, 0 };
                m.inv = x ? Sym3{ 0, 0, m.inv.zz, 0, 0, 0 } : Sym3{ m.inv.xx, 0, 0, 0, 0, 0 };
            }
            m.body = body;
            b.mover = static_cast<u32>(m_movers.size());
            m_movers.push_back(m);
            for (u32 k = b.first; k != kNone; k = slots[k].next) m_moverOf[k] = b.mover;
        };
        m_movers.clear();
        m_movers.push_back({});
        m_moverOf.assign(slots.size(), 0);
        for (Body& b : bodies) b.mover = 0;
        for (u32 i = 0; i < bodies.size(); ++i) if (const Body& b = bodies[i]; b.entity && b.dynamic && !b.rb->sleeping) enlist(i);
        const u32 awake = static_cast<u32>(m_movers.size());
        for (u32 i = 0; i < slots.size(); ++i)  // platforms and the like
            if (const Slot& c = slots[i]; c.entity && !c.trigger && m_moverOf[i] == 0 && c.in == Slot::In::Moving && c.velocity.lengthSq() + c.turning.lengthSq() > 0.0f)
            {
                Mover m;
                m.x = (c.position - anchor).toFloat();
                m.v = c.velocity;
                m.w = c.turning;
                m_movers.push_back(m);
                m_moverOf[i] = static_cast<u32>(m_movers.size() - 1);
                if (c.body != kNone && !bodies[c.body].mover) bodies[c.body].mover = m_moverOf[i];
            }

        // Rounds: the first for what is awake, then for what these woke up. So a whole pile wakes in the step in which it is hit.
        std::vector<u32>&asking = m_asking, &woken = m_woken;
        asking.clear();
        for (u32 i = 1; i < awake; ++i)
            for (u32 k = bodies[m_movers[i].body].first; k != kNone; k = slots[k].next) if (!slots[k].trigger) asking.push_back(k);
        std::sort(asking.begin(), asking.end());
        std::vector<u8>& asked = m_asked;  // in which round it asked
        asked.assign(slots.size(), 0);
        std::vector<Part>& parts = m_parts;
        std::vector<u64>& pairs = m_pairs;
        for (u8 round = 1; !asking.empty() && round < 250; ++round)
        {
            for (const u32 i : asking) asked[i] = round;
            constexpr usize kChunk = 32;
            const usize chunks = (asking.size() + kChunk - 1) / kChunk;
            if (parts.size() < chunks) parts.resize(chunks);
            spread(jobs, chunks, 1, [&](usize from, usize to) {
                for (usize c = from; c < to; ++c)
                {
                    Part& p = parts[c];
                    p.pairs.clear();
                    p.looked = 0;
                    for (usize q = c * kChunk; q < (std::min)((c + 1) * kChunk, asking.size()); ++q)
                    {
                        const u32 i = asking[q];
                        const Slot& a = slots[i];
                        const AABB box{ a.bounds.min - Vec3(kMargin), a.bounds.max + Vec3(kMargin) };
                        around(box, [&](u32 k) {
                            const Slot& b = slots[k];
                            if (k == i || !meets(box, b.bounds)) return;
                            ++p.looked;
                            if (a.body == b.body || (asked[k] == round && k < i) || (asked[k] && asked[k] < round)) return;
                            if (!((rule.meets[a.layer] >> b.layer) & 1u)) return;
                            if (!m_apart.empty() && b.body != kNone && m_apart.contains(static_cast<u64>((std::min)(a.body, b.body)) << 32 | (std::max)(a.body, b.body))) return;
                            p.pairs.push_back(static_cast<u64>((std::min)(i, k)) << 32 | (std::max)(i, k));
                        });
                        if (m_terrain) p.pairs.push_back(static_cast<u64>(i) << 32 | kNone);
                    }
                }
            });
            pairs.clear();
            for (usize c = 0; c < chunks; ++c) { pairs.insert(pairs.end(), parts[c].pairs.begin(), parts[c].pairs.end()); stats.broadphasePairs += parts[c].looked; }
            std::sort(pairs.begin(), pairs.end());
            pairs.erase(std::unique(pairs.begin(), pairs.end()), pairs.end());

            constexpr usize kPairs = 48;
            const usize blocks = (pairs.size() + kPairs - 1) / kPairs;
            if (parts.size() < blocks) parts.resize(blocks);
            spread(jobs, blocks, 1, [&](usize from, usize to) {
                for (usize c = from; c < to; ++c)
                {
                    parts[c].touches.clear();
                    for (usize q = c * kPairs; q < (std::min)((c + 1) * kPairs, pairs.size()); ++q)
                        if (static_cast<u32>(pairs[q]) == kNone) touchTerrain(s, static_cast<u32>(pairs[q] >> 32), dt, parts[c].touches);
                        else touchPair(pairs[q], dt, parts[c].touches);
                }
            });
            woken.clear();
            for (usize c = 0; c < blocks; ++c)
                for (const Touch& t : parts[c].touches)
                {
                    m_touches.push_back(t);
                    if (static_cast<u32>(t.key) == kNone) continue;
                    f32 least = 1.0f;
                    for (u32 i = 0; i < t.count; ++i) least = (std::min)(least, t.points[i].gap);
                    if (least > 0.002f) continue;
                    for (const u32 k : { static_cast<u32>(t.key >> 32), static_cast<u32>(t.key) })
                        if (const u32 b = slots[k].body; b != kNone && bodies[b].dynamic && bodies[b].rb->sleeping) { wake(b); woken.push_back(b); }
                }
            asking.clear();
            for (const u32 b : woken)
            {
                enlist(b);
                for (u32 k = bodies[b].first; k != kNone; k = slots[k].next) if (!slots[k].trigger) asking.push_back(k);
            }
            std::sort(asking.begin(), asking.end());
        }
        for (Touch& t : m_touches)  // those of what was woken later than they were found
        {
            const u32 ka = static_cast<u32>(t.key >> 32), kb = static_cast<u32>(t.key);
            if (const u32 m = m_moverOf[ka]; m != t.a) { for (u32 i = 0; i < t.count; ++i) t.points[i].ra += m_movers[t.a].x - m_movers[m].x; t.a = m; }
            if (kb != kNone) if (const u32 m = m_moverOf[kb]; m != t.b) { for (u32 i = 0; i < t.count; ++i) t.points[i].rb += m_movers[t.b].x - m_movers[m].x; t.b = m; }
        }
        std::stable_sort(m_touches.begin(), m_touches.end(), [](const Touch& a, const Touch& b) { return a.key < b.key; });

        // What they pushed in the last step: the solver starts from there.
        spread(jobs, m_touches.size(), 64, [&](usize from, usize to) {
            for (usize i = from; i < to; ++i)
            {
                Touch& t = m_touches[i];
                prepare(t);
                const auto low = std::lower_bound(m_before.begin(), m_before.end(), t.key, [](const Touch& x, u64 k) { return x.key < k; });
                auto high = low;
                while (high != m_before.end() && high->key == t.key) ++high;
                if (low != high) takeOver(t, &*low, &*low + (high - low));
                else if (!m_asleep.empty()) if (const auto it = m_asleep.find(t.key); it != m_asleep.end()) takeOver(t, it->second.data(), it->second.data() + it->second.size());
            }
        });
        if (!m_asleep.empty()) for (const Touch& t : m_touches) m_asleep.erase(t.key);
    }

    // =====================================================================================
    // Joints
    // =====================================================================================
    World::End World::endOf(u32 body, const Vec3& point) const
    {
        if (body == kNone) return { 0, point, {}, {} };
        const Body& b = bodies[body];
        const Mover& m = m_movers[b.mover];
        End e;
        e.mover = b.mover;
        if (b.mover && m.invMass > 0.0f)
        {
            e.turn  = turnedBy(m.q, m.t);
            e.lever = e.turn.rotate(point - b.middle);
            e.point = m.x + m.d + e.lever;
            return e;
        }
        e.turn  = b.rotation;
        e.point = (b.position - anchor).toFloat() + b.rotation.rotate(point);
        if (b.mover) e.lever = e.point - m.x;
        return e;
    }

    // Puts right what is off by moving and turning the bodies, not by speed: in a long chain some of such a speed would stay behind after
    // every small step, and a bridge that hangs between two posts would swing more and more by itself.
    void World::placeJoints()
    {
        static const Mover kWorldMover{};
        constexpr f32 kShare = 0.5f, kMost = 0.1f, kMostTurn = 0.2f;  // of what is off; m and radians at once
        const usize all = m_jointOrder.size();
        for (usize turn = 0; turn < all * 2; ++turn)
        {
            JointState& j = *m_jointOrder[turn < all ? turn : all * 2 - 1 - turn];
            const JointComponent& c = *j.joint;
            if (c.broken) continue;
            End ea = endOf(j.a, j.pointA), eb = endOf(j.b, j.pointB);
            Mover &a = m_movers[ea.mover], &b = m_movers[eb.mover];
            const f32 inv = a.invMass + b.invMass;
            if (inv == 0.0f) continue;
            Vec3 ra = ea.lever, rb = eb.lever;
            const auto shove = [&](const Vec3& p) {
                a.d += p * a.invMass; a.t += a.inv * Vec3::cross(ra, p);
                b.d -= p * b.invMass; b.t -= b.inv * Vec3::cross(rb, p);
            };
            const auto twist = [&](const Vec3& t) { a.t += a.inv * t; b.t -= b.inv * t; };
            const auto line = [&](const Vec3& n, f32 off) {  // moves the first end by -off along n
                const Vec3 x = Vec3::cross(ra, n), y = Vec3::cross(rb, n);
                const f32 k = inv + Vec3::dot(x, a.inv * x) + Vec3::dot(y, b.inv * y);
                if (k > 1e-12f) shove(n * (std::clamp(off * kShare, -kMost, kMost) / -k));
            };
            const auto around_ = [&](const Vec3& n, f32 off) {
                const f32 k = Vec3::dot(n, a.inv * n) + Vec3::dot(n, b.inv * n);
                if (k > 1e-12f) twist(n * (std::clamp(off * kShare, -kMostTurn, kMostTurn) / -k));
            };
            const auto beyond = [&](f32 now, f32 unit) {  // how far outside its limits
                if (!c.limited) return 0.0f;
                const f32 low = (std::min)(c.low, c.high) * unit, high = (std::max)(c.low, c.high) * unit;
                return now < low ? now - low : now > high ? now - high : 0.0f;
            };
            const Quat fa = ea.turn * j.turnA, fb = eb.turn * j.turnB;
            const Vec3 axisA = fa.rotate({ 1, 0, 0 }), axisB = fb.rotate({ 1, 0, 0 });
            switch (c.kind)
            {
                case JointKind::Fixed:
                case JointKind::Slider:
                {
                    Quat e = fa * fb.conjugate();
                    if (e.w < 0.0f) e = { -e.x, -e.y, -e.z, -e.w };
                    const Vec3 off = Vec3{ e.x, e.y, e.z } * 2.0f;
                    if (const f32 l = off.length(); l > 1e-7f) around_(off / l, l);
                    break;
                }
                case JointKind::Hinge:
                {
                    const Vec3 off = Vec3::cross(axisB, axisA);
                    if (const f32 l = off.length(); l > 1e-7f) around_(off / l, l);
                    const Vec3 u = fb.rotate({ 0, 1, 0 }), ur = fa.rotate({ 0, 1, 0 });
                    const f32 angle = std::atan2(Vec3::dot(Vec3::cross(u, ur), axisB), Vec3::dot(u, ur));
                    if (const f32 o = beyond(j.last + std::remainder(angle - j.last, kTwoPi), kDegToRad); o != 0.0f) around_(axisB, o);
                    break;
                }
                case JointKind::Ball:
                {
                    const Vec3 cross = Vec3::cross(axisB, axisA);
                    const f32 away = std::atan2(cross.length(), Vec3::dot(axisA, axisB)), most = (std::max)(c.high, 0.0f) * kDegToRad;
                    if (c.limited && away > most && cross.lengthSq() > 1e-10f) around_(cross.normalized(), away - most);
                    break;
                }
                default: break;
            }
            ea = endOf(j.a, j.pointA);  // as they are now
            eb = endOf(j.b, j.pointB);
            ra = ea.lever;
            rb = eb.lever;
            const Vec3 d = ea.point - eb.point;
            if (c.kind == JointKind::Distance)
            {
                const f32 l = d.length(), held = c.target > 0.0f ? c.target : c.heldLength;
                const Vec3 n = l > 1e-5f ? d / l : Vec3{ 0, 1, 0 };
                const f32 off = c.spring > 0.0f ? beyond(l, 1.0f) : (std::max)(l - held, 0.0f);
                if (off != 0.0f) line(n, off);
            }
            else if (c.kind == JointKind::Slider)
            {
                rb += d;
                const Vec3 across = d - axisB * Vec3::dot(d, axisB);
                if (const f32 l = across.length(); l > 1e-7f) line(across / l, l);
                if (const f32 o = beyond(Vec3::dot(d, axisB), 1.0f); o != 0.0f) line(axisB, o);
            }
            else if (const f32 l = d.length(); l > 1e-7f)
            {
                Sym3 k;
                k.xx = k.yy = k.zz = inv;
                const auto add = [&](const Sym3& i, const Vec3& r) {
                    const Vec3 cx = Vec3::cross(i * Vec3::cross(r, { 1, 0, 0 }), r), cy = Vec3::cross(i * Vec3::cross(r, { 0, 1, 0 }), r), cz = Vec3::cross(i * Vec3::cross(r, { 0, 0, 1 }), r);
                    k += { cx.x, cy.y, cz.z, cx.y, cx.z, cy.z };
                };
                add(a.inv, ra);
                add(b.inv, rb);
                shove(k.inverse() * (d * (-(std::min)(l * kShare, kMost) / l)));
            }
            m_movers[0] = kWorldMover;
        }
    }

    void World::solveJoints(f32 h, bool first)
    {

        static const Mover kWorldMover{};
        // There and back: what pulls at one end of a chain gets to the other end in the same small step.
        const usize all = m_jointOrder.size();
        for (usize turn = 0; turn < all * 2; ++turn)
        {
            JointState& j = *m_jointOrder[turn < all ? turn : all * 2 - 1 - turn];
            JointComponent& c = *j.joint;
            if (c.broken) continue;
            const End ea = endOf(j.a, j.pointA), eb = endOf(j.b, j.pointB);
            Mover &a = m_movers[ea.mover], &b = m_movers[eb.mover];
            if (a.invMass == 0.0f && b.invMass == 0.0f) continue;
            const f32 inv = a.invMass + b.invMass;
            const Vec3 ra = ea.lever, rb = eb.lever, pa = ea.point, pb = eb.point;
            const Quat fa = ea.turn * j.turnA, fb = eb.turn * j.turnB;
            const Vec3 axisA = fa.rotate({ 1, 0, 0 }), axisB = fb.rotate({ 1, 0, 0 });
            const Vec3 d = pa - pb;

            const Soft hard{};  // what is off is put right by placeJoints()
            const auto shove = [&](const Vec3& p, const Vec3& at, const Vec3& bt) {
                a.v += p * a.invMass; a.w += a.inv * Vec3::cross(at, p);
                b.v -= p * b.invMass; b.w -= b.inv * Vec3::cross(bt, p);
            };
            const auto twist = [&](const Vec3& t) { a.w += a.inv * t; b.w -= b.inv * t; };
            // One row along a line; `at` and `bt` are levers
            const auto line = [&](const Vec3& n, const Vec3& at, const Vec3& bt, f32 wanted, const Soft& s, f32& sum, f32 low, f32 high) {
                const Vec3 x = Vec3::cross(at, n), y = Vec3::cross(bt, n);
                const f32 k = inv + Vec3::dot(x, a.inv * x) + Vec3::dot(y, b.inv * y);
                if (k < 1e-12f) return;
                const f32 v = Vec3::dot(a.v + Vec3::cross(a.w, at) - b.v - Vec3::cross(b.w, bt), n);
                const f32 next = std::clamp(sum - (v + wanted) / k * s.mass - s.impulse * sum, low, high);
                shove(n * (next - sum), at, bt);
                sum = next;
            };
            const auto around_ = [&](const Vec3& n, f32 wanted, const Soft& s, f32& sum, f32 low, f32 high) {
                const f32 k = Vec3::dot(n, a.inv * n) + Vec3::dot(n, b.inv * n);
                if (k < 1e-12f) return;
                const f32 next = std::clamp(sum - (Vec3::dot(a.w - b.w, n) + wanted) / k * s.mass - s.impulse * sum, low, high);
                twist(n * (next - sum));
                sum = next;
            };
            // Free play up to a border: `left` is how far away it is
            const auto border = [&](f32 left) { struct R { f32 wanted; Soft s; }; return left > 0.0f ? R{ left / h, Soft{} } : R{ 0.0f, hard }; };
            constexpr f32 kAll = 1e30f;

            // Rows along the free way: spring, motor, limits
            const auto free = [&](auto&& row, f32 now, f32 unit) {
                if (c.spring > 0.0f && first) { const Soft s = Soft::of(c.spring, c.springDamping, h); row(1.0f, s.bias * (now - c.target * unit), s, j.spring, -kAll, kAll); }
                if (c.motor) row(1.0f, -c.motorSpeed * unit, Soft{}, j.motor, -c.motorForce * h, c.motorForce * h);
                if (c.limited)
                {
                    const auto low = border(now - (std::min)(c.low, c.high) * unit), high = border((std::max)(c.low, c.high) * unit - now);
                    row(1.0f, low.wanted, low.s, j.low, 0.0f, kAll);
                    row(-1.0f, high.wanted, high.s, j.high, 0.0f, kAll);
                }
            };

            const bool turnLocked = c.kind == JointKind::Fixed || c.kind == JointKind::Slider;
            if (turnLocked)
            {
                Sym3 k = a.inv;
                k += b.inv;
                const Vec3 p = (k.inverse() * (a.w - b.w)) * -1.0f;
                j.turn += p;
                twist(p);
            }
            else if (c.kind == JointKind::Hinge)
            {
                const Vec3 u = fb.rotate({ 0, 1, 0 }), w = fb.rotate({ 0, 0, 1 });
                const Vec3 ur = fa.rotate({ 0, 1, 0 });
                f32 angle = std::atan2(Vec3::dot(Vec3::cross(u, ur), axisB), Vec3::dot(u, ur));
                angle = j.last + std::remainder(angle - j.last, kTwoPi);
                if (first) j.last = angle;
                free([&](f32 sign, f32 wanted, const Soft& s, f32& sum, f32 low, f32 high) { around_(axisB * sign, wanted, s, sum, low, high); }, angle, kDegToRad);
                // Both axes across at once
                const Vec3 ku = a.inv * u + b.inv * u, kw = a.inv * w + b.inv * w;
                const f32 k11 = Vec3::dot(u, ku), k12 = Vec3::dot(u, kw), k22 = Vec3::dot(w, kw), det = k11 * k22 - k12 * k12;
                const Vec3 rel = a.w - b.w;
                const f32 c1 = Vec3::dot(rel, u), c2 = Vec3::dot(rel, w);
                const Vec3 sum = u * Vec3::dot(j.turn, u) + w * Vec3::dot(j.turn, w);
                if (std::abs(det) > 1e-20f)
                {
                    const Vec3 p = (u * ((k22 * c1 - k12 * c2) / det) + w * ((k11 * c2 - k12 * c1) / det)) * -1.0f;
                    j.turn = sum + p;
                    twist(p);
                }
                c.position = angle * kRadToDeg;
            }
            else if (c.kind == JointKind::Ball)
            {
                const Vec3 cross = Vec3::cross(axisB, axisA);
                const f32 away = std::atan2(cross.length(), Vec3::dot(axisA, axisB));
                c.position = away * kRadToDeg;
                if (c.motor)
                {
                    Sym3 k = a.inv;
                    k += b.inv;
                    Vec3 next = j.brake - k.inverse() * (a.w - b.w);
                    if (const f32 l = next.length(), most = c.motorForce * h; l > most) next = next * (most / l);
                    twist(next - j.brake);
                    j.brake = next;
                }
                if (c.spring > 0.0f && first)
                {
                    Quat e = fa * fb.conjugate();
                    if (e.w < 0.0f) e = { -e.x, -e.y, -e.z, -e.w };
                    const Vec3 v{ e.x, e.y, e.z };
                    const f32 l = v.length();
                    const Vec3 off = l > 1e-6f ? v * (2.0f * std::atan2(l, e.w) / l) : Vec3{};
                    const Soft s = Soft::of(c.spring, c.springDamping, h);
                    Sym3 k = a.inv;
                    k += b.inv;
                    const Vec3 p = (k.inverse() * (a.w - b.w + off * s.bias)) * -s.mass - j.turn * s.impulse;
                    j.turn += p;
                    twist(p);
                }
                if (c.limited && cross.lengthSq() > 1e-10f)
                {
                    const auto r = border((std::max)(c.high, 0.0f) * kDegToRad - away);
                    around_(-cross.normalized(), r.wanted, r.s, j.high, 0.0f, kAll);
                }
            }

            if (c.kind == JointKind::Slider)
            {
                const Vec3 u = fb.rotate({ 0, 1, 0 }), w = fb.rotate({ 0, 0, 1 }), bt = rb + d;
                const f32 now = Vec3::dot(d, axisB);
                free([&](f32 sign, f32 wanted, const Soft& s, f32& sum, f32 low, f32 high) { line(axisB * sign, ra, bt, wanted, s, sum, low, high); }, now, 1.0f);
                line(u, ra, bt, 0.0f, hard, j.push.x, -kAll, kAll);
                line(w, ra, bt, 0.0f, hard, j.push.y, -kAll, kAll);
                c.position = now;
            }
            else if (c.kind == JointKind::Distance)
            {
                const f32 l = d.length(), wantedLength = c.target > 0.0f ? c.target : j.joint->heldLength;
                const Vec3 n = l > 1e-5f ? d / l : Vec3{ 0, 1, 0 };
                c.position = l;
                if (c.spring > 0.0f) { if (first) { const Soft s = Soft::of(c.spring, c.springDamping, h); line(n, ra, rb, s.bias * (l - wantedLength), s, j.spring, -kAll, kAll); } }
                else { const auto r = border(wantedLength - l); line(-n, ra, rb, r.wanted, r.s, j.high, 0.0f, kAll); }
                if (c.limited && c.spring > 0.0f)
                {
                    const auto low = border(l - (std::max)((std::min)(c.low, c.high), 0.0f)), high = border((std::max)(c.low, c.high) - l);
                    line(n, ra, rb, low.wanted, low.s, j.low, 0.0f, kAll);
                    line(-n, ra, rb, high.wanted, high.s, j.high, 0.0f, kAll);
                }
            }
            else
            {
                // The point, all three directions at once
                Sym3 k;
                k.xx = k.yy = k.zz = inv;
                const auto add = [&](const Sym3& i, const Vec3& r) {
                    // -[r] I [r]
                    const Vec3 cx = Vec3::cross(i * Vec3::cross(r, { 1, 0, 0 }), r), cy = Vec3::cross(i * Vec3::cross(r, { 0, 1, 0 }), r), cz = Vec3::cross(i * Vec3::cross(r, { 0, 0, 1 }), r);
                    k += { cx.x, cy.y, cz.z, cx.y, cx.z, cy.z };
                };
                add(a.inv, ra);
                add(b.inv, rb);
                const Vec3 v = a.v + Vec3::cross(a.w, ra) - b.v - Vec3::cross(b.w, rb);
                const Vec3 p = (k.inverse() * v) * -1.0f;
                j.push += p;
                shove(p, ra, rb);
            }
            m_movers[0] = kWorldMover;  // the world does not move, whatever pushes it
        }
    }

    void World::warmJoints()
    {
        for (JointState* js : m_jointOrder)
        {
            JointState& j = *js;
            const JointComponent& c = *j.joint;
            if (c.broken) continue;
            const End ea = endOf(j.a, j.pointA), eb = endOf(j.b, j.pointB);
            Mover &a = m_movers[ea.mover], &b = m_movers[eb.mover];
            if (a.invMass == 0.0f && b.invMass == 0.0f) continue;
            const Vec3 ra = ea.lever, rb = eb.lever;
            const Quat fb = eb.turn * j.turnB;
            const Vec3 axis = fb.rotate({ 1, 0, 0 }), d = ea.point - eb.point;
            Vec3 push{}, turn = j.turn + j.brake, bt = rb;
            switch (c.kind)
            {
            case JointKind::Slider:
                bt   = rb + d;
                push = fb.rotate({ 0, 1, 0 }) * j.push.x + fb.rotate({ 0, 0, 1 }) * j.push.y + axis * (j.low - j.high + j.motor + j.spring);
                break;
            case JointKind::Distance: push = d.normalized() * (j.spring + j.low - j.high); break;
            case JointKind::Hinge: push = j.push; turn += axis * (j.low - j.high + j.motor + j.spring); break;
            case JointKind::Ball:
            {
                push = j.push;
                const Vec3 cross = Vec3::cross(axis, (ea.turn * j.turnA).rotate({ 1, 0, 0 }));
                if (cross.lengthSq() > 1e-10f) turn -= cross.normalized() * j.high;
                break;
            }
            default: push = j.push; break;
            }
            a.v += push * a.invMass; a.w += a.inv * (Vec3::cross(ra, push) + turn);
            b.v -= push * b.invMass; b.w -= b.inv * (Vec3::cross(bt, push) + turn);
            m_movers[0] = {};
        }
    }

    // =====================================================================================
    // The solver
    // =====================================================================================
    void World::solve(f32 dt, const Vec3& gravity, JobSystem* jobs)
    {
        const u32 steps = std::clamp(static_cast<u32>(std::lround(dt * 240.0f)), 1u, 5u);
        const f32 h = dt / static_cast<f32>(steps), invH = 1.0f / h;
        const f32 hertz = (std::min)(30.0f, 0.25f * invH);
        const Soft soft = Soft::of(hertz, 10.0f, h), stiff = Soft::of(hertz * 2.0f, 10.0f, h);

        // Touches of one colour share no body, so they can be solved side by side. The last colour is for those that found none: one thread.
        m_colours.resize(kColours + 1);
        for (auto& c : m_colours) c.clear();
        {
            static thread_local std::vector<u32> taken;
            taken.assign(m_movers.size(), 0);
            for (u32 i = 0; i < m_touches.size(); ++i)
            {
                const Touch& t = m_touches[i];
                const bool ma = m_movers[t.a].invMass > 0.0f, mb = m_movers[t.b].invMass > 0.0f;
                if (!ma && !mb) continue;
                const u32 used = (ma ? taken[t.a] : 0u) | (mb ? taken[t.b] : 0u);
                u32 c = kColours;
                if (used != ~0u) { c = static_cast<u32>(std::countr_one(used)); if (ma) taken[t.a] |= 1u << c; if (mb) taken[t.b] |= 1u << c; }
                m_colours[c].push_back(i);
            }
        }
        // In memory in the order they are solved in
        std::vector<Touch>& sorted = m_before;
        sorted.clear();
        sorted.reserve(m_touches.size());
        std::vector<u32>& back = m_back;
        back.clear();
        for (const auto& c : m_colours) for (const u32 i : c) { sorted.push_back(m_touches[i]); back.push_back(i); }

        const f32 scale = h / m_lastH;  // of what is taken over from a step of another length
        m_lastH = h;
        for (Touch& t : sorted) for (u32 i = 0; i < t.count; ++i) { t.points[i].push *= scale; t.points[i].rubT *= scale; t.points[i].rubU *= scale; }
        for (Touch& t : sorted) t.rolled *= scale;
        for (JointState* j : m_jointOrder) { j->push *= scale; j->turn *= scale; j->brake *= scale; j->low *= scale; j->high *= scale; j->motor *= scale; j->spring *= scale; }

        auto speed = [&](u32 from, u32 to) {
            for (u32 i = (std::max)(from, 1u); i < to; ++i)
            {
                Mover& m = m_movers[i];
                if (m.invMass == 0.0f) continue;
                const RigidBodyComponent& rb = *bodies[m.body].rb;
                if (rb.useGravity) m.v += gravity * h;
                m.v += rb.forceAccum * (m.invMass * h);
                m.w += (m.inv * rb.torqueAccum) * h;
                m.v *= 1.0f / (1.0f + rb.linearDamping * h);
                m.w *= 1.0f / (1.0f + rb.angularDamping * h);
                if (const f32 l = m.w.length(); l > 200.0f) m.w = m.w * (200.0f / l);
            }
        };
        auto move = [&](u32 from, u32 to) {
            for (u32 i = (std::max)(from, 1u); i < to; ++i)
            {
                Mover& m = m_movers[i];
                if (m.invMass == 0.0f) continue;
                m.d += m.v * h;
                m.t += m.w * h;
            }
        };
        auto joint = [&](u32, u32) { solveJoints(h, true); };
        auto jointRelax = [&](u32, u32) { solveJoints(h, false); };
        auto jointPlace = [&](u32, u32) { placeJoints(); };
        auto jointWarm = [&](u32, u32) { warmJoints(); };

        const auto warm = [&](u32 from, u32 to) {
            for (u32 i = from; i < to; ++i)
            {
                Touch& t = sorted[i];
                Mover &a = m_movers[t.a], &b = m_movers[t.b];
                Vec3 p{}, ta = t.rolled, tb = t.rolled;
                for (u32 k = 0; k < t.count; ++k)
                {
                    const TouchPoint& q = t.points[k];
                    const Vec3 s = t.normal * q.push + t.t * q.rubT + t.u * q.rubU;
                    p += s;
                    ta += Vec3::cross(q.ra, s);
                    tb += Vec3::cross(q.rb, s);
                }
                if (a.invMass > 0.0f) { a.v += p * a.invMass; a.w += a.inv * ta; }
                if (b.invMass > 0.0f) { b.v -= p * b.invMass; b.w -= b.inv * tb; }
            }
        };
        const auto rows = [&](u32 from, u32 to, bool bias) {
            for (u32 i = from; i < to; ++i)
            {
                Touch& t = sorted[i];
                Mover &a = m_movers[t.a], &b = m_movers[t.b];
                Vec3 va = a.v, wa = a.w, vb = b.v, wb = b.w;
                const Vec3 n = t.normal;
                const Soft& s = t.stiff ? stiff : soft;
                const bool moveA = a.invMass > 0.0f, moveB = b.invMass > 0.0f;
                const Vec3 dd = a.d - b.d;
                const auto give = [&](const Vec3& p, const TouchPoint& q) {
                    if (moveA) { va += p * a.invMass; wa += a.inv * Vec3::cross(q.ra, p); }
                    if (moveB) { vb -= p * b.invMass; wb -= b.inv * Vec3::cross(q.rb, p); }
                };
                for (u32 k = 0; k < t.count; ++k)
                {
                    TouchPoint& q = t.points[k];
                    const f32 gap = q.gap + Vec3::dot(dd + Vec3::cross(a.t, q.ra) - Vec3::cross(b.t, q.rb), n);
                    f32 wanted = 0.0f, mass = 1.0f, keep = 0.0f;
                    if (gap > 0.0f) wanted = gap * invH;
                    else if (bias) { wanted = (std::max)(s.bias * gap, -kPushOut); mass = s.mass; keep = s.impulse; }
                    const Vec3 v = va + Vec3::cross(wa, q.ra) - vb - Vec3::cross(wb, q.rb);
                    const f32 next = (std::max)(q.push - q.mass * mass * (Vec3::dot(v, n) + wanted) - keep * q.push, 0.0f);
                    give(n * (next - q.push), q);
                    q.push = next;
                    q.most = (std::max)(q.most, next);
                }
                for (u32 k = 0; k < t.count; ++k)
                {
                    TouchPoint& q = t.points[k];
                    const Vec3 v = va + Vec3::cross(wa, q.ra) - vb - Vec3::cross(wb, q.rb);
                    f32 x = q.rubT - q.massT * Vec3::dot(v, t.t), y = q.rubU - q.massU * Vec3::dot(v, t.u);
                    const f32 most = t.friction * q.push, l2 = x * x + y * y;
                    if (l2 > most * most) { const f32 f = most / std::sqrt(l2); x *= f; y *= f; }
                    give(t.t * (x - q.rubT) + t.u * (y - q.rubU), q);
                    q.rubT = x;
                    q.rubU = y;
                }
                if (t.roll > 0.0f)
                {
                    f32 push = 0.0f;
                    for (u32 k = 0; k < t.count; ++k) push += t.points[k].push;
                    Vec3 next = t.rolled - (wa - wb) * t.rollMass;
                    if (const f32 l = next.length(), most = push * t.roll; l > most) next = next * (most / l);
                    const Vec3 p = next - t.rolled;
                    t.rolled = next;
                    if (moveA) wa += a.inv * p;
                    if (moveB) wb -= b.inv * p;
                }
                if (moveA) { a.v = va; a.w = wa; }
                if (moveB) { b.v = vb; b.w = wb; }
            }
        };
        const auto bounce = [&](u32 from, u32 to) {
            for (u32 i = from; i < to; ++i)
            {
                Touch& t = sorted[i];
                if (t.restitution <= 0.0f) continue;
                Mover &a = m_movers[t.a], &b = m_movers[t.b];
                for (u32 k = 0; k < t.count; ++k)
                {
                    TouchPoint& q = t.points[k];
                    if (q.speed > -kBounceFrom || q.most <= 0.0f) continue;
                    const Vec3 v = a.v + Vec3::cross(a.w, q.ra) - b.v - Vec3::cross(b.w, q.rb);
                    const f32 next = (std::max)(q.push - q.mass * (Vec3::dot(v, t.normal) + t.restitution * q.speed), 0.0f);
                    const Vec3 p = t.normal * (next - q.push);
                    q.push = next;
                    if (a.invMass > 0.0f) { a.v += p * a.invMass; a.w += a.inv * Vec3::cross(q.ra, p); }
                    if (b.invMass > 0.0f) { b.v -= p * b.invMass; b.w -= b.inv * Vec3::cross(q.rb, p); }
                }
            }
        };

        // Stages for the colours
        struct Pass { u32 first; const decltype(warm)* warmFn; const decltype(rows)* rowFn; const decltype(bounce)* bounceFn; int kind;
                      void operator()(u32 b, u32 e) const { if (kind == 0) (*warmFn)(first + b, first + e); else if (kind == 3) (*bounceFn)(first + b, first + e); else (*rowFn)(first + b, first + e, kind == 1); } };
        static thread_local std::vector<Pass> passes;
        passes.clear();
        passes.reserve(m_colours.size() * 4);
        static thread_local Stages stages;
        stages.clear();
        const u32 movers = static_cast<u32>(m_movers.size());
        usize which[kColours + 1][4]{};
        u32 first = 0;
        for (usize c = 0; c < m_colours.size(); ++c)
        {
            for (int k = 0; k < 4; ++k) { which[c][static_cast<usize>(k)] = passes.size(); passes.push_back({ first, &warm, &rows, &bounce, k }); }
            first += static_cast<u32>(m_colours[c].size());
        }
        const auto colours = [&](usize kind) {
            for (usize c = 0; c < m_colours.size(); ++c)
                if (const u32 n = static_cast<u32>(m_colours[c].size())) stages.add(passes[which[c][kind]], n, c == kColours ? n : 24u);
        };
        const bool joints = !m_jointOrder.empty();
        const bool parts = !m_wheels.empty() || !m_drives.empty() || !m_wings.empty() || !m_pushers.empty() || !m_floating.empty();  // T25.2
        f32 past = 0.0f;
        auto part = [&](u32, u32) { solveParts(h, past); past += h; };
        for (u32 i = 0; i < steps; ++i)
        {
            stages.add(speed, movers, 256);
            if (parts) stages.add(part, 1, 1);
            if (joints) stages.add(jointWarm, 1, 1);
            colours(0);
            if (joints) stages.add(joint, 1, 1);
            colours(1);
            stages.add(move, movers, 256);
            if (joints) { stages.add(jointPlace, 1, 1); stages.add(jointRelax, 1, 1); }
            colours(2);
        }
        colours(3);
        const u32 work = static_cast<u32>(sorted.size());
        const u32 threads = !jobs || work < 96 ? 1u : (std::min)((std::max)(work / 48u, 2u), jobs->frameThreads());
        stages.run(jobs, threads);

        for (usize i = 0; i < sorted.size(); ++i) m_touches[back[i]] = sorted[i];
    }

    // =====================================================================================
    // Fast things: a ball that fits inside flies along the way; where it hits something, the way ends.
    // =====================================================================================
    void World::stopFast(const Scene& s)
    {
        const PhysicsRules& rule = rules();
        for (u32 i = 1; i < m_movers.size(); ++i)
        {
            Mover& m = m_movers[i];
            if (m.body == kNone || m.invMass == 0.0f) continue;
            const Body& b = bodies[m.body];
            const f32 length = m.d.length();
            if (length < b.thin * 0.5f || length < 0.01f || b.first == kNone) continue;
            const Vec3 way = m.d / length;
            const f32 ball = b.thin * 0.8f;
            f32 reach = length;
            Vec3 normal{};
            const Slot& own = slots[b.first];
            along(m.x, way, reach, ball, [&](u32 k, f32& r) {
                const Slot& o = slots[k];
                if (b.held && o.body != kNone && bodies[o.body].dynamic) return;  // it would be torn off its joint
                if (o.body == m.body || !((rule.meets[own.layer] >> o.layer) & 1u)) return;
                if (!m_apart.empty() && o.body != kNone && m_apart.contains(static_cast<u64>((std::min)(m.body, o.body)) << 32 | (std::max)(m.body, o.body))) return;
                (void)cast(o.shape, m.x, way, ball, r, normal);
            });
            if (m_terrain)
            {
                const auto over = [&](f32 at) { f32 g = 0.0f; Vec3 n{}; const Vec3 p = m.x + way * at; return !groundFor(s, { anchor.x + p.x, anchor.y + m.x.y, anchor.z + p.z }, g, n) || p.y > g; };
                if (over(0.0f) && !over(reach))
                {
                    f32 low = 0.0f, high = reach;
                    for (i32 k = 0; k < 12; ++k) { const f32 mid = (low + high) * 0.5f; (over(mid) ? low : high) = mid; }
                    reach = (std::max)(low - ball * 0.5f, 0.0f);
                }
            }
            if (reach < length) m.d = way * reach;
        }
    }

    // =====================================================================================
    // One step
    // =====================================================================================
    void World::step(Scene& s, f32 dt, const Vec3& gravity, JobSystem* jobs, std::vector<CollisionEvent>& events, std::vector<ecs::EntityId>& broken, SimPhysicsStats& stats)
    {
        stirParts(s, dt);  // T25.2
        if (!(gravity == m_gravity))
        {
            if (m_gravity.lengthSq() > 0.0f) for (u32 i = 0; i < bodies.size(); ++i) if (bodies[i].entity && bodies[i].dynamic && bodies[i].rb->sleeping) wake(i);
            m_gravity = gravity;
        }
        for (bool again = true; again;)  // those that hold each other sleep and wake together
        {
            again = false;
            for (const JointState* j : m_jointOrder)
                if (j->b != kNone && bodies[j->a].dynamic && bodies[j->b].dynamic && bodies[j->a].rb->sleeping != bodies[j->b].rb->sleeping) { wake(j->a); wake(j->b); again = true; }
        }
        if (m_movingDirty) rebuildMoving();

        findTouches(s, dt, jobs, stats);
        prepareParts(s, dt, gravity, jobs);

        // How hard they meet, before anything is solved: one event for each pair, at its fastest point.
        for (usize i = 0; i < m_touches.size();)
        {
            const u64 key = m_touches[i].key;
            f32 fastest = 0.0f;
            const Touch* at = nullptr;
            u32 point = 0;
            for (; i < m_touches.size() && m_touches[i].key == key; ++i)
                for (u32 k = 0; k < m_touches[i].count; ++k)
                    if (const TouchPoint& p = m_touches[i].points[k]; -p.speed > fastest && p.gap + p.speed * dt < 0.002f) { fastest = -p.speed; at = &m_touches[i]; point = k; }
            if (at && fastest > 0.75f && events.size() < 64)
            {
                const u32 kb = static_cast<u32>(key);
                const Vec3 where = m_movers[at->a].x + at->points[point].ra;
                events.push_back({ slots[key >> 32].entity, kb != kNone ? slots[kb].entity : ecs::kNullEntity, (anchor + DVec3(where)).toFloat(), at->normal, fastest });
            }
        }
        for (const Touch& t : m_touches) stats.contacts += t.count;

        solve(dt, gravity, jobs);
        stopFast(s);

        // Joints that carry too much
        for (JointState* j : m_jointOrder)
        {
            JointComponent& c = *j->joint;
            const Vec3 push = c.kind == JointKind::Slider ? Vec3{ j->push.x, j->push.y, j->low - j->high } : c.kind == JointKind::Distance ? Vec3{ j->spring + j->low - j->high, 0, 0 } : j->push;
            c.force = push.length() / m_lastH;
            if (c.breakForce <= 0.0f || c.force <= c.breakForce) continue;
            c.broken = true;
            broken.push_back(j->entity);
        }

        // Back into the scene. Bodies that touch fall asleep together, or the first would be woken by the next.
        const u32 count = static_cast<u32>(m_movers.size());
        m_island.resize(count);
        for (u32 i = 0; i < count; ++i) m_island[i] = i;
        const auto rootOf = [&](u32 i) { while (m_island[i] != i) i = m_island[i] = m_island[m_island[i]]; return i; };
        static thread_local std::vector<f32> quiet;
        quiet.assign(count, 1e30f);
        const auto join = [&](u32 a, u32 b) {
            const bool ma = m_movers[a].invMass > 0.0f, mb = m_movers[b].invMass > 0.0f;
            if (ma && mb) m_island[rootOf(a)] = rootOf(b);
        };
        for (const Touch& t : m_touches) join(t.a, t.b);
        for (const JointState* j : m_jointOrder)
        {
            if (j->b != kNone) join(bodies[j->a].mover, bodies[j->b].mover);
        }
        // On something that is moved by somebody nobody sleeps. Not as a loop over pairs: MSVC 19.5x reads such a pair as one number of 64 bits
        // and then takes all of it as the index in rootOf (T25.9: a crash as soon as a platform touched two bodies that touch).
        const auto stir = [&](u32 body, u32 by) { if (body && by && m_movers[by].invMass == 0.0f) quiet[rootOf(body)] = 0.0f; };
        for (const Touch& t : m_touches) { stir(t.a, t.b); stir(t.b, t.a); }
        for (const JointState* j : m_jointOrder)
            if (j->joint->motor && j->joint->motorSpeed != 0.0f) for (const u32 b : { j->a, j->b }) if (b != kNone) quiet[rootOf(bodies[b].mover)] = 0.0f;  // a motor does not sleep

        for (const JointState* j : m_jointOrder)  // a spring brings a door home slowly
            if (j->joint->spring > 0.0f)
                for (const u32 b : { j->a, j->b })
                    if (b != kNone) if (const u32 m = bodies[b].mover; m_movers[m].v.lengthSq() + m_movers[m].w.lengthSq() > 4e-5f) quiet[rootOf(m)] = 0.0f;

        for (const u32 i : m_restless) quiet[rootOf(i)] = 0.0f;  // T25.2: driven, or in water that moves

        const auto write = [&](u32 i) {
            Mover& m = m_movers[i];
            Body& b = bodies[m.body];
            RigidBodyComponent& rb = *b.rb;
            if (rb.plane == world::MotionPlane::AcrossX) m.v.z = m.d.z = 0.0f;  // T25.7
            if (rb.plane == world::MotionPlane::AcrossZ) m.v.x = m.d.x = 0.0f;
            rb.linearVelocity  = m.v;
            rb.angularVelocity = m.w;
            const Quat turned = rb.freezeRotation ? b.rotation : turnedBy(b.rotation, m.t);
            const Vec3 shift = m.d + b.rotation.rotate(b.middle) - turned.rotate(b.middle);
            b.position += DVec3(shift);
            b.rotation = turned;
            if (!b.child) { b.tr->position = b.position; b.tr->rotation = turned; return; }
            const ecs::EntityId parent = s.parentOf(b.entity);
            worldPlace(s, parent, b.parentPosition, b.parentRotation, b.parentScale);
            const Quat inv = b.parentRotation.conjugate();
            const Vec3 d = inv.rotate((b.position - b.parentPosition).toFloat());
            const auto per = [](f32 v, f32 k) { return std::abs(k) > 1e-6f ? v / k : 0.0f; };
            b.tr->position = DVec3(Vec3{ per(d.x, b.parentScale.x), per(d.y, b.parentScale.y), per(d.z, b.parentScale.z) });
            b.tr->rotation = (inv * turned).normalized();
        };
        for (const bool children : { false, true })
            for (u32 i = 1; i < count; ++i)
                if (m_movers[i].body != kNone && m_movers[i].invMass > 0.0f && bodies[m_movers[i].body].child == children) write(i);

        showParts(dt);  // T25.2

        for (u32 i = 1; i < count; ++i)
        {
            const Mover& m = m_movers[i];
            if (m.body == kNone || m.invMass == 0.0f) continue;
            RigidBodyComponent& rb = *bodies[m.body].rb;
            const bool slow = m.v.lengthSq() < 0.015f && m.w.lengthSq() < 0.02f;
            rb.sleepTimer = slow ? rb.sleepTimer + dt : 0.0f;
            f32& least = quiet[rootOf(i)];
            least = (std::min)(least, rb.sleepTimer);
            ++stats.activeBodies;
        }
        bool slept = false;
        for (u32 i = 1; i < count; ++i)
        {
            const Mover& m = m_movers[i];
            if (m.body == kNone || m.invMass == 0.0f || quiet[rootOf(i)] <= kSleepAfter) continue;
            RigidBodyComponent& rb = *bodies[m.body].rb;
            rb.sleeping        = true;
            rb.linearVelocity  = {};
            rb.angularVelocity = {};
            slept = true;
        }
        if (slept)  // their touches are kept, so that they stand as firm when they wake up
        {
            for (const Touch& t : m_touches)
            {
                const auto out = [&](u32 i) { return m_movers[i].invMass == 0.0f || (m_movers[i].body != kNone && bodies[m_movers[i].body].rb->sleeping); };
                if (out(t.a) && out(t.b)) m_asleep[t.key].push_back(t);
            }
            if (m_asleep.size() > 200000) m_asleep.clear();
        }

        // Shapes where they are now
        spread(jobs, count, 64, [&](usize from, usize to) {
            for (usize i = (std::max)(from, usize{ 1 }); i < to; ++i)
            {
                const Mover& m = m_movers[i];
                if (m.body == kNone || m.invMass == 0.0f) continue;
                for (u32 k = bodies[m.body].first; k != kNone; k = slots[k].next)
                {
                    Slot& c = slots[k];
                    const TransformComponent& tr = s.registry().get<TransformComponent>(c.entity);
                    const ecs::EntityId parent = s.parentOf(c.entity);
                    if (parent && s.isValid(parent)) worldPlace(s, c.entity, c.position, c.rotation, c.scale);
                    else { c.position = tr.position; c.rotation = tr.rotation; c.scale = tr.scale; }
                    place(c);
                }
            }
        });
        if (m_movingDirty) rebuildMoving();
        else
        {
            for (u32 i = 0; i < m_moving.slots.size(); ++i) m_moving.boxes[i] = slots[m_moving.slots[i]].bounds;
            m_moving.tree.refit(m_moving.boxes);
        }
    }
}
