// T24.1: self-test of the navigation. Small worlds of boxes; time runs in steps of 1/60 s, tiles are built at once
// unless a test is about the background.

#include "NavigationImpl.h"
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/World/LargeTerrain.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <thread>

namespace acheron::world
{
    using namespace nav;

    namespace
    {
        constexpr f32 kStep = 1.0f / 60.0f;
        struct Rect { f32 x, z, hx, hz; };  // the footprint of a box

        struct World
        {
            Scene s;
            Navigation nav;
            u32 seed{ 4711 };

            f32 random(f32 lo, f32 hi) { seed = seed * 1664525u + 1013904223u; return lo + (hi - lo) * static_cast<f32>(seed >> 8) / 16777216.0f; }
            EntityId box(const Vec3& c, const Vec3& half, bool body = false, f32 yaw = 0.0f)
            {
                const EntityId e = s.createEntity("Box");
                auto& col = s.registry().emplace<ColliderComponent>(e);
                col.shape = ColliderShape::Box;
                col.halfExtents = half;
                if (body) s.registry().emplace<RigidBodyComponent>(e).bodyType = RigidBodyType::Kinematic;
                s.transform(e).position = DVec3(c);
                s.transform(e).rotation = Quat::fromEulerDegrees({ 0, yaw, 0 });
                return e;
            }
            EntityId floor(f32 x, f32 z, f32 hx, f32 hz) { return box({ x, -0.5f, z }, { hx, 0.5f, hz }); }
            EntityId agent(const Vec3& p)
            {
                const EntityId e = s.createEntity("Agent");
                s.registry().emplace<NavAgentComponent>(e);
                s.transform(e).position = DVec3(p);
                return e;
            }
            NavAgentComponent& of(EntityId e) { return s.registry().get<NavAgentComponent>(e); }
            DVec3 at(EntityId e) { return s.transform(e).worldPosition; }
            void step(f32 dt = kStep) { s.updateTransforms(); nav.update(s, dt); s.updateTransforms(); }
            // Until every tile that is wanted is there.
            bool settle(u32 frames = 1200)
            {
                for (u32 i = 0; i < frames; ++i)
                {
                    step(0.0f);
                    const auto& im = *nav.impl();
                    if (i > 32 && im.building == 0 && im.waitingNear.empty() && im.waitingFar.empty() && im.arrived.empty()) return true;
                }
                return false;
            }
            template <class Fn> bool until(f32 seconds, Fn&& done)
            {
                for (u32 i = 0; i < static_cast<u32>(seconds * 60.0f); ++i) { step(); if (done()) return true; }
                return false;
            }
        };

        f32 flatDistance(const DVec3& a, const DVec3& b) { return static_cast<f32>(std::hypot(a.x - b.x, a.z - b.z)); }
        f32 lengthOf(const DVec3& start, const std::vector<DVec3>& path)
        {
            f64 l = path.empty() ? 0.0 : (path[0] - start).length();
            for (usize i = 1; i < path.size(); ++i) l += (path[i] - path[i - 1]).length();
            return static_cast<f32>(l);
        }
        f32 distanceTo(const Rect& r, const DVec3& p)
        {
            const f32 dx = (std::max)(std::abs(static_cast<f32>(p.x) - r.x) - r.hx, 0.0f), dz = (std::max)(std::abs(static_cast<f32>(p.z) - r.z) - r.hz, 0.0f);
            return std::sqrt(dx * dx + dz * dz);
        }
        bool crosses(f32 ax, f32 az, f32 bx, f32 bz, const Rect& r)
        {
            f32 t0 = 0.0f, t1 = 1.0f;
            const f32 p[2] = { ax, az }, d[2] = { bx - ax, bz - az }, lo[2] = { r.x - r.hx, r.z - r.hz }, hi[2] = { r.x + r.hx, r.z + r.hz };
            for (i32 i = 0; i < 2; ++i)
            {
                if (std::abs(d[i]) < 1e-8f) { if (p[i] <= lo[i] || p[i] >= hi[i]) return false; continue; }
                const f32 a = (lo[i] - p[i]) / d[i], b = (hi[i] - p[i]) / d[i];
                t0 = (std::max)(t0, (std::min)(a, b));
                t1 = (std::min)(t1, (std::max)(a, b));
            }
            return t1 - t0 > 1e-5f;
        }
        // The shortest way around boxes for a point that keeps `away` from them (as squares): Dijkstra over the corners.
        f32 shortest(const std::vector<Rect>& boxes, const Vec3& a, const Vec3& b, f32 away)
        {
            std::vector<Rect> grown = boxes;
            std::vector<std::pair<f32, f32>> nodes{ { a.x, a.z }, { b.x, b.z } };
            for (Rect& r : grown)
            {
                r.hx += away;
                r.hz += away;
                for (const f32 sx : { -1.0f, 1.0f }) for (const f32 sz : { -1.0f, 1.0f }) nodes.push_back({ r.x + sx * r.hx, r.z + sz * r.hz });
            }
            std::vector<f32> dist(nodes.size(), 1e30f);
            std::vector<bool> done(nodes.size(), false);
            dist[0] = 0;
            for (;;)
            {
                usize u = nodes.size();
                for (usize k = 0; k < nodes.size(); ++k) if (!done[k] && dist[k] < 1e29f && (u == nodes.size() || dist[k] < dist[u])) u = k;
                if (u == nodes.size() || u == 1) return dist[1];
                done[u] = true;
                for (usize v = 0; v < nodes.size(); ++v)
                {
                    const f32 d = std::hypot(nodes[v].first - nodes[u].first, nodes[v].second - nodes[u].second);
                    if (done[v] || dist[u] + d >= dist[v]) continue;
                    if (std::none_of(grown.begin(), grown.end(), [&](const Rect& r) { return crosses(nodes[u].first, nodes[u].second, nodes[v].first, nodes[v].second, r); })) dist[v] = dist[u] + d;
                }
            }
        }
    } // namespace

    void Navigation::check(JobSystem& jobs, const std::function<void(bool, const char*)>& report)
    {
        // ---- avoidance on its own: the velocity it picks never leads into the other one within the time it looks ahead ----
        {
            World w;
            u32 bad = 0, changed = 0, impossible = 0;
            for (u32 i = 0; i < 4000; ++i)
            {
                const Vec3 to{ w.random(-4, 4), 0, w.random(-4, 4) }, v{ w.random(-3, 3), 0, w.random(-3, 3) }, o{ w.random(-3, 3), 0, w.random(-3, 3) };
                if (to.length() < 0.85f) continue;
                HalfPlane h;
                if (!avoid(to, v, o, 0.8f, 1.5f, 1.0f, h)) { ++impossible; continue; }
                const Vec3 c = chooseVelocity(v, 100.0f, { h }, 0), rel = c - o;
                const f32 t = std::clamp(Vec3::dot(rel, to) / (std::max)(rel.lengthSq(), 1e-6f), 0.0f, 1.5f);
                if ((to - rel * t).length() < 0.8f - 0.01f) ++bad;
                // Who is on a safe course already keeps it.
                const Vec3 before = v - o;
                const f32 tb = std::clamp(Vec3::dot(before, to) / (std::max)(before.lengthSq(), 1e-6f), 0.0f, 1.5f);
                if ((to - before * tb).length() > 0.8f + 0.01f && (c - v).length() > 0.01f) ++changed;
            }
            // Too many at once: the wall is kept, and the breach is shared.
            const std::vector<HalfPlane> tight{ { 0, 1, 0.0f }, { 1, 0, 1.0f }, { -1, 0, 1.0f } };
            const Vec3 c = chooseVelocity({ 0, 0, -1 }, 2.0f, tight, 1);
            ACH_LOG_INFO("Navigation", "T24.1 avoidance: {} into the other one, {} safe courses changed, {} without an answer; squeezed {:.2f} {:.2f}", bad, changed, impossible, c.x, c.z);
            report(bad == 0 && changed == 0 && impossible == 0 && std::abs(c.x) < 0.05f && c.z > -0.01f, "T24.1: avoidance: safe velocities, safe courses kept, walls before crowds");
        }

        // ---- around a wall, tiles built in the background ----
        {
            World w;
            w.nav.setJobs(&jobs);
            w.floor(0, 0, 30, 12);
            w.box({ 0, 1.5f, 0 }, { 0.5f, 1.5f, 3 });
            const EntityId e = w.agent({ -12, 0, 0 });
            w.s.updateTransforms();
            w.nav.moveTo(w.s, e, { 12, 0, 0 });
            const Rect wall{ 0, 0, 0.5f, 3 };
            f32 nearest = 1e9f;
            bool arrived = false;
            for (u32 i = 0; i < 3000 && !arrived; ++i)
            {
                w.step();
                nearest = (std::min)(nearest, distanceTo(wall, w.at(e)));
                arrived = w.of(e).state == NavAgentState::Arrived;
                if (!w.of(e).pathReady) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            const bool told = std::any_of(w.nav.events().begin(), w.nav.events().end(), [&](const Event& ev) { return ev.agent == e && ev.kind == Event::Kind::Arrived; });
            ACH_LOG_INFO("Navigation", "T24.1 wall: nearest {:.2f} m, tiles {:.1f} ms average, {:.1f} ms most", nearest, w.nav.stats().tileBuildMsAvg, w.nav.stats().tileBuildMsMax);
            report(arrived && told && nearest > 0.25f && flatDistance(w.at(e), { 12, 0, 0 }) < 0.3f, "T24.1: an agent walks around a wall and says that it has arrived");
        }

        // ---- over and under a bridge; a slope that is too steep; stairs ----
        content::MeshAsset cube;
        {
            content::MeshData data = content::primitives::cube();
            cube.id          = 77;
            cube.revision    = 1;
            cube.cpuVertices = std::move(data.vertices);
            cube.cpuIndices  = std::move(data.indices);
        }
        for (const ColliderShape made : { ColliderShape::Box, ColliderShape::Hull, ColliderShape::Mesh })
        {
            World w;
            w.floor(0, 0, 20, 20);
            w.box({ 0, 5, 0 }, { 10, 0.25f, 2 });
            for (i32 i = 0; i < 12; ++i) w.box({ -16.0f + static_cast<f32>(i) * 0.3f, 0.09f * static_cast<f32>(i + 1), 14 }, { 0.15f, 0.09f * static_cast<f32>(i + 1), 2 });  // 12 steps of 18 cm
            w.box({ -10.55f, 1.08f, 14 }, { 2, 1.08f, 2 });
            const EntityId steep = w.box({ 12, 1.0f, 12 }, { 4, 0.25f, 2 });
            w.s.transform(steep).rotation = Quat::fromEulerDegrees({ 0, 0, 60 });
            if (made != ColliderShape::Box)  // T25.1: the same boxes as hulls and as triangles
                w.s.registry().each<ColliderComponent, TransformComponent>([&](EntityId, ColliderComponent& c, TransformComponent& t) { c.shape = made; c.mesh.id = cube.id; t.scale = c.halfExtents * 2.0f; });
            w.s.setMeshes([&cube](u64) { return &cube; });
            (void)w.agent({ 0, 0, 0 });
            const bool ready = w.settle();
            std::vector<DVec3> over, under, up;
            bool p1 = true, p2 = true, p3 = true;
            (void)w.nav.findPathNow({ -8, 5.25, 0 }, { 8, 5.25, 0 }, over, p1);
            (void)w.nav.findPathNow({ -8, 0, 0 }, { 8, 0, 0 }, under, p2);
            (void)w.nav.findPathNow({ -19, 0, 14 }, { -10, 2.16, 14 }, up, p3);
            const bool levels = !p1 && !p2 && over.back().y > 5.0 && under.back().y < 0.2 && lengthOf({ -8, 0, 0 }, under) < 16.5f;
            const PolyRef onSteep = w.nav.impl()->mesh.polyAt({ 12, 1.5, 12 }, 0.6f, 0.6f);
            ACH_LOG_INFO("Navigation", "T24.1 levels: over {} under {} stairs {} (partial {}, {:.2f} m), steep {}", over.size(), under.size(), up.size(), p3, up.empty() ? 0.0 : up.back().y, onSteep != 0);
            report(ready && levels && !p3 && up.back().y > 2.0 && !onSteep, made == ColliderShape::Box ? "T24.1: over and under a bridge, up stairs, not up a wall of 60 degrees" : made == ColliderShape::Hull ? "T25.1: the same with hulls" : "T25.1: the same with triangles");
        }

        // ---- clearance: also behind a tile border, from thin and turned walls ----
        {
            World w;
            w.floor(0, 0, 60, 30);
            std::vector<Rect> walls;
            const auto wall = [&](f32 x, f32 z, f32 hx, f32 hz) { w.box({ x, 1, z }, { hx, 1, hz }); walls.push_back({ x, z, hx, hz }); };
            wall(32.03f, 8, 0.02f, 6);          // 4 cm thin, just behind a tile border
            wall(-32.3f, -8, 0.3f, 6);          // its face on the other side of a border
            wall(10, 0.5f, 6, 0.5f);            // on the border along x
            w.box({ -10, 1, 10 }, { 0.02f, 1, 7 }, false, 45.0f);  // thin and turned
            (void)w.agent({ 0, 0, 0 });
            w.nav.settings().streamRadius = 90.0f;
            const bool ready = w.settle();
            f32 nearest = 1e9f;
            bool leak = false, partial = false;
            w.nav.impl()->mesh.each([&](u32, const Tile& t) {
                for (const Poly& p : t.polys)
                    for (const Rect& r : walls)
                        for (const f32 x : { p.x0, (p.x0 + p.x1) * 0.5f, p.x1 })
                            for (const f32 z : { p.z0, (p.z0 + p.z1) * 0.5f, p.z1 })
                                if (p.y < 1.0f) nearest = (std::min)(nearest, distanceTo(r, t.origin + DVec3{ x, 0, z }));
            });
            std::vector<DVec3> path;
            (void)w.nav.findPathNow({ -10 - 1.5, 0, 10 + 1.5 }, { -10 + 1.5, 0, 10 - 1.5 }, path, partial);
            leak = partial || lengthOf({ -10 - 1.5, 0, 10 + 1.5 }, path) < 14.0f;
            // A gap of 1 m lets somebody of 80 cm through, wherever it is on the grid.
            u32 through = 0;
            for (u32 i = 0; i < 10; ++i)
            {
                World g;
                const f32 off = 0.02f * static_cast<f32>(i);
                g.floor(0, 0, 8, 8);
                g.box({ 0, 1, -4.5f + off }, { 0.2f, 1, 4 });
                g.box({ 0, 1, 4.5f + off }, { 0.2f, 1, 4 });
                (void)g.agent({ -5, 0, 0 });
                (void)g.settle();
                std::vector<DVec3> q;
                bool cut = true;
                (void)g.nav.findPathNow({ -5, 0, 0 }, { 5, 0, 0 }, q, cut);
                through += !cut;
            }
            ACH_LOG_INFO("Navigation", "T24.1 clearance: the ground ends {:.2f} m from walls at least, leak {}, {} of 10 gaps of 1 m open", nearest, leak, through);
            report(ready && nearest > 0.19f && nearest < 0.6f && !leak && through == 10, "T24.1: the ground keeps away from walls, also thin ones and behind a tile border; a gap of 1 m is open");
        }

        // ---- a door and a crate: on the move they are walked around, at rest they are ground ----
        {
            World w;
            w.floor(0, 0, 30, 12);
            w.box({ -29, 1.5f, 0 }, { 1, 1.5f, 0.4f });         // -30 .. -28
            w.box({ -15.5f, 1.5f, 0 }, { 9.5f, 1.5f, 0.4f });   // -25 .. -6
            w.box({ 13.5f, 1.5f, 0 }, { 16.5f, 1.5f, 0.4f });   // -3 .. 30
            const EntityId door = w.box({ -4.5f, 1.5f, 0 }, { 1.5f, 1.5f, 0.1f }, true);
            w.s.transform(door).position = { -6, 1.5, 1.5 };
            w.s.transform(door).rotation = Quat::fromEulerDegrees({ 0, 90, 0 });
            const EntityId crate = w.box({ 20, 0.5f, -7 }, { 0.5f, 0.5f, 0.5f }, true);
            const EntityId e = w.agent({ -20, 0, -8 });
            (void)w.settle();
            const auto way = [&] {
                std::vector<DVec3> p;
                bool partial = true;
                (void)w.nav.findPathNow({ -20, 0, -8 }, { 20, 0, 8 }, p, partial);
                return partial ? 1e9f : lengthOf({ -20, 0, -8 }, p);
            };
            const auto hall = [&] {  // straight past the crate, in the same large polygon
                std::vector<DVec3> p;
                bool partial = true;
                (void)w.nav.findPathNow({ 5, 0, -9.5 }, { 25, 0, -9.5 }, p, partial);
                return partial ? 1e9f : lengthOf({ 5, 0, -9.5 }, p);
            };
            const f32 open = way(), free = hall();
            w.s.transform(door).position = { -4.5, 1.5, 0 };
            w.s.transform(door).rotation = {};
            w.nav.moveTo(w.s, e, { 20, 0, 8 });
            for (u32 i = 0; i < 60; ++i) w.step();
            const f32 shut = way();
            // The crate rolls through the hall: no tile is built for it until it stops.
            const u32 before = w.nav.stats().tilesBuiltTotal;
            for (u32 i = 0; i < 60; ++i) { w.s.transform(crate).position.x -= 0.1; w.step(); }
            const u32 rolling = w.nav.stats().tilesBuiltTotal - before;
            for (u32 i = 0; i < 60; ++i) w.step();
            const PolyRef under = w.nav.impl()->mesh.polyAt({ 14, 0, -7 }, 0.2f, 0.2f), was = w.nav.impl()->mesh.polyAt({ 20, 0, -7 }, 0.2f, 0.2f);
            ACH_LOG_INFO("Navigation", "T24.1 door: {:.1f} m open, {:.1f} m shut; hall with a crate {:.1f} m; tiles built while it rolls {}, ground under it {}, where it was {}", open, shut, free, rolling, under != 0, was != 0);
            report(open < 48.0f && shut > open + 6.0f && shut < 90.0f && free < 20.5f && rolling <= 4 && !under && was, "T24.1: a door that closes makes a detour, a crate does not close a hall, a body at rest is ground");
        }

        // ---- a moved wall rebuilds its tiles only, and the counters are right ----
        {
            World w;
            w.floor(0, 0, 150, 20);
            const EntityId b = w.box({ 5, 0.5f, 5 }, { 0.5f, 0.5f, 0.5f });
            (void)w.agent({ 0, 0, 0 });
            w.nav.settings().streamRadius = 96.0f;
            (void)w.settle();
            const u32 t0 = w.nav.stats().tilesBuiltTotal;
            w.s.transform(b).position = { 6, 0.5, 5 };
            for (u32 i = 0; i < 60; ++i) w.step(0.0f);
            const u32 same = w.nav.stats().tilesBuiltTotal - t0;
            w.s.transform(b).position = { 70, 0.5, 5 };
            for (u32 i = 0; i < 60; ++i) w.step(0.0f);
            const u32 across = w.nav.stats().tilesBuiltTotal - t0 - same;
            w.s.destroyEntity(b);
            for (u32 i = 0; i < 70; ++i) w.step(0.0f);
            const u32 gone = w.nav.stats().tilesBuiltTotal - t0 - same - across;
            u32 polys = 0, links = 0, tiles = 0, oneWay = 0;
            const NavMesh& m = w.nav.impl()->mesh;
            m.each([&](u32 key, const Tile& t) {
                ++tiles;
                polys += static_cast<u32>(t.polys.size());
                links += static_cast<u32>(t.links.size() + t.across[0].size() + t.across[1].size() + t.across[2].size() + t.across[3].size());
                for (u32 i = 0; i < t.polys.size(); ++i)
                    m.waysOut(polyRef(key, i), [&](PolyRef to, const Link&, const Tile&) {
                        bool back = false;
                        m.waysOut(to, [&](PolyRef home, const Link&, const Tile&) { back |= home == polyRef(key, i); });
                        oneWay += !back;
                    });
            });
            ACH_LOG_INFO("Navigation", "T24.1 moved wall: {} + {} + {} tiles built, {} one-way portals", same, across, gone, oneWay);
            report(same == 1 && across == 2 && gone == 1 && oneWay == 0 && tiles == w.nav.stats().tiles && polys == w.nav.stats().polys && links == w.nav.stats().links,
                   "T24.1: a moved wall rebuilds exactly the tiles it leaves and enters; every portal has two sides; counters are right");
        }

        // ---- no way: as near as it gets, then it says so ----
        {
            World w;
            w.floor(0, 0, 5, 5);
            w.floor(40, 0, 5, 5);
            const EntityId e = w.agent({ 0, 0, 0 });
            w.s.updateTransforms();
            w.nav.moveTo(w.s, e, { 40, 0, 0 });
            const bool failed = w.until(20.0f, [&] { return w.of(e).state == NavAgentState::Failed; });
            const bool told = std::any_of(w.nav.events().begin(), w.nav.events().end(), [&](const Event& ev) { return ev.agent == e && ev.kind == Event::Kind::Failed; });
            DVec3 near_{};
            const bool some = w.nav.nearestReachable({ 0, 0, 0 }, { 40, 0, 0 }, near_);
            report(failed && told && w.at(e).x > 4.0 && some && near_.x > 4.2 && near_.x < 5.0, "T24.1: without a way it walks as near as it gets and says that it failed");
        }

        // ---- 1000 random paths: on the ground all the way, never longer than they have to be ----
        {
            World w;
            w.floor(0, 0, 40, 40);
            std::vector<Rect> boxes;
            for (i32 i = 0; i < 40; ++i)
            {
                const Rect r{ w.random(-36, 36), w.random(-36, 36), w.random(0.5f, 3.0f), w.random(0.5f, 3.0f) };
                w.box({ r.x, 1.5f, r.z }, { r.hx, 1.5f, r.hz });
                boxes.push_back(r);
            }
            (void)w.agent({ 0, 0, 0 });
            w.nav.settings().streamRadius = 96.0f;
            const bool ready = w.settle();
            const NavMesh& m = w.nav.impl()->mesh;
            // Between somebody one cell thinner and one cell thicker than the agent: that is what a grid can promise.
            const f32 thick = w.nav.settings().agentRadius + w.nav.settings().cellSize;
            u32 tested = 0, offGround = 0, longer = 0, wrong = 0;
            f32 worst = 0, most = 0;
            Vec3 lastA{}, lastB{};
            f64 sum = 0, ms = 0;
            for (u32 i = 0; i < 4000 && tested < 1000; ++i)
            {
                const Vec3 a{ w.random(-39, 39), 0, w.random(-39, 39) }, b{ w.random(-39, 39), 0, w.random(-39, 39) };
                if (std::any_of(boxes.begin(), boxes.end(), [&](const Rect& r) { return distanceTo(r, a) < thick * 1.5f || distanceTo(r, b) < thick * 1.5f; })) continue;
                const f32 best = shortest(boxes, a, b, thick);
                std::vector<DVec3> path;
                bool partial = true;
                const auto t0 = std::chrono::steady_clock::now();
                (void)w.nav.findPathNow(a, b, path, partial);
                ms += std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t0).count();
                if (partial != (best > 1e29f)) { if (best < 1e29f) ++wrong; continue; }
                if (partial) continue;
                ++tested;
                lastA = a;
                lastB = b;
                DVec3 p = a;
                PolyRef on = m.polyAt(p, 0.3f, 0.3f);
                for (const DVec3& q : path)
                {
                    if (m.walk(p, on, q - p, false) && flatDistance(p, q) > 0.02f) { ++offGround; break; }
                    p = q;
                }
                const f32 ratio = lengthOf(a, path) / (std::max)(best, 0.5f);
                sum += ratio;
                worst = (std::max)(worst, ratio);
                if (ratio > 1.05f) ++longer;
                most = (std::max)(most, lengthOf(a, path) - best);
            }
            std::vector<DVec3> one, two;
            bool c1 = false, c2 = false;
            (void)w.nav.findPathNow(lastA, lastB, one, c1);
            (void)w.nav.findPathNow(lastA, lastB, two, c2);
            ACH_LOG_INFO("Navigation", "T24.1 paths: {} tested, {} leave the ground, {} without a path, {} more than 5 % longer (worst {:.3f}, average {:.3f}, {:.2f} m most), {:.3f} ms each, {} polygons",
                tested, offGround, wrong, longer, worst, sum / (std::max)(tested, 1u), most, ms / (std::max)(tested, 1u), w.nav.stats().polys);
            report(ready && tested == 1000 && offGround == 0 && wrong == 0 && longer == 0 && !one.empty() && one == two, "T24.1: 1000 random paths stay on the ground and are at most 5 % longer than the shortest way");
        }

        // ---- areas, links ----
        {
            World w;
            w.floor(0, 0, 20, 20);
            const auto area = [&](const Vec3& c, const Vec3& half, f32 cost, bool blocked) {
                const EntityId e = w.s.createEntity("Area");
                w.s.registry().emplace<NavAreaComponent>(e) = { half, cost, blocked };
                w.s.transform(e).position = DVec3(c);
                return e;
            };
            const EntityId swamp = area({ 0, 0, 0 }, { 3, 2, 6 }, 8.0f, false);
            const EntityId a = w.agent({ -10, 0, 0 });
            (void)w.settle();
            const auto length = [&] {
                std::vector<DVec3> p;
                bool partial = true;
                (void)w.nav.findPathNow({ -10, 0, 0 }, { 10, 0, 0 }, p, partial);
                return partial ? 1e9f : lengthOf({ -10, 0, 0 }, p);
            };
            const f32 around = length();
            w.s.registry().get<NavAreaComponent>(swamp).cost = 1.05f;
            (void)w.settle(200);
            const f32 across = length();
            w.s.registry().get<NavAreaComponent>(swamp) = { { 3, 2, 30 }, 1.0f, true };
            (void)w.settle(200);
            const f32 closed = length();

            // A jump leads over it, up a ledge there is a ladder, and both are walked.
            w.box({ 14, 1.5f, 14 }, { 4, 1.5f, 4 });
            const auto link = [&](NavLinkKind kind, const Vec3& from, const Vec3& to) {
                const EntityId e = w.s.createEntity("Link");
                auto& l = w.s.registry().emplace<NavLinkComponent>(e);
                l.kind = kind;
                l.end = to - from;
                w.s.transform(e).position = DVec3(from);
                return e;
            };
            const EntityId jump = link(NavLinkKind::Jump, { -4, 0, 5 }, { 4, 0, 5 });
            const EntityId ladder = link(NavLinkKind::Ladder, { 9, 0, 14 }, { 11, 3, 14 });
            (void)w.settle(200);
            w.nav.moveTo(w.s, a, { 15, 3, 15 });
            f32 highest = 0, leap = 0;
            DVec3 last = w.at(a);
            const bool there = w.until(40.0f, [&] {
                const DVec3 p = w.at(a);
                if (std::abs(p.x) < 3.0) highest = (std::max)(highest, static_cast<f32>(p.y));
                leap = (std::max)(leap, static_cast<f32>((p - last).length()));
                last = p;
                return w.of(a).state == NavAgentState::Arrived;
            });
            u32 links = 0;
            for (const Event& ev : w.nav.events()) if (ev.kind == Event::Kind::Link && (ev.link == jump || ev.link == ladder)) ++links;
            ACH_LOG_INFO("Navigation", "T24.1 areas: {:.1f} m around, {:.1f} m across, closed {}; links: there {} at {:.2f} m, {:.2f} m high over the gap, {:.2f} m most in a frame, {} told", around, across, closed > 1e8f, there, w.at(a).y, highest, leap, links);
            report(around > 22.0f && across < 20.2f && closed > 1e8f && there && w.at(a).y > 2.9 && highest > 0.8f && leap < 0.3f && links == 2, "T24.1: costly and closed areas; a jump and a ladder are walked, not skipped");
        }

        // ---- two that meet; a crowd that wants to the same place; pushed in a corridor ----
        {
            World w;
            w.floor(0, 0, 20, 5);
            const EntityId a = w.agent({ -8, 0, 0 }), b = w.agent({ 8, 0, 0 });
            (void)w.settle();
            const auto meet = [&](bool avoidance) {
                w.nav.settings().avoidance = avoidance;
                w.s.transform(a).position = { -8, 0, 0 };
                w.s.transform(b).position = { 8, 0, 0 };
                w.s.updateTransforms();
                w.nav.moveTo(w.s, a, { 8, 0, 0 });
                w.nav.moveTo(w.s, b, { -8, 0, 0 });
                f32 closest = 1e9f;
                (void)w.until(8.0f, [&] {
                    closest = (std::min)(closest, flatDistance(w.at(a), w.at(b)));
                    return w.of(a).state == NavAgentState::Arrived && w.of(b).state == NavAgentState::Arrived;
                });
                return w.of(a).state == NavAgentState::Arrived && w.of(b).state == NavAgentState::Arrived ? closest : -1.0f;
            };
            const f32 with = meet(true), without = meet(false);

            World c;
            c.floor(0, 0, 25, 25);
            std::vector<EntityId> all;
            for (u32 i = 0; i < 16; ++i) all.push_back(c.agent({ -20.0f + static_cast<f32>(i % 4) * 1.5f, 0, -3.0f + static_cast<f32>(i / 4) * 1.5f }));
            (void)c.settle();
            for (const EntityId e : all) c.nav.moveTo(c.s, e, { 10, 0, 0 });
            const bool gathered = c.until(20.0f, [&] { return std::all_of(all.begin(), all.end(), [&](EntityId e) { return c.of(e).state == NavAgentState::Arrived; }); });
            f32 spread = 0;
            for (const EntityId e : all) spread = (std::max)(spread, flatDistance(c.at(e), { 10, 0, 0 }));

            World k;
            k.floor(0, 0, 15, 1.5f);
            k.box({ 0, 1, 1.75f }, { 15.5f, 1, 0.25f });
            k.box({ 0, 1, -1.75f }, { 15.5f, 1, 0.25f });
            std::vector<EntityId> group;
            for (u32 i = 0; i < 20; ++i) group.push_back(k.agent({ -12.0f + static_cast<f32>(i) * 1.2f, 0, (i % 2) ? 0.6f : -0.6f }));
            (void)k.settle();
            for (u32 i = 0; i < 20; ++i) k.nav.moveTo(k.s, group[i], { (i % 2) ? 12.0 : -12.0, 0, 0 });
            u32 off = 0;
            f32 wrongLeft = 0;
            for (u32 f = 0; f < 600; ++f)
            {
                k.step();
                for (const EntityId e : group)
                {
                    off += k.nav.impl()->mesh.polyAt(k.at(e), 0.2f, 0.2f) == 0;
                    const auto& n = k.of(e);
                    if (n.state != NavAgentState::Moving || !n.pathReady || n.pathIndex >= n.path.size()) continue;
                    f64 left = (n.path[n.pathIndex] - k.at(e)).length();
                    for (usize i = n.pathIndex + 1; i < n.path.size(); ++i) left += (n.path[i] - n.path[i - 1]).length();
                    wrongLeft = (std::max)(wrongLeft, static_cast<f32>(std::abs(left - n.pathLeft)));
                }
            }
            ACH_LOG_INFO("Navigation", "T24.1 crowds: two meet at {:.2f} m ({:.2f} without avoidance); 16 gather {} within {:.2f} m; corridor: {} times off the ground, path length off by {:.2f} m", with, without, gathered, spread, off, wrongLeft);
            report(with > 0.75f && without >= 0.0f && without < 0.3f && gathered && spread < 4.0f && off == 0 && wrongLeft < 0.2f, "T24.1: two pass each other, a crowd finds room around one goal, nobody is pushed off the ground");
        }

        // ---- 20 against 20 through a gap of 4 m ----
        {
            World w;
            w.floor(0, 0, 45, 20);
            w.box({ 0, 1.5f, -11 }, { 0.5f, 1.5f, 9 });
            w.box({ 0, 1.5f, 11 }, { 0.5f, 1.5f, 9 });
            std::vector<EntityId> all;
            for (u32 i = 0; i < 40; ++i)
            {
                const f32 side = i < 20 ? -1.0f : 1.0f;
                all.push_back(w.agent({ side * (30.0f + static_cast<f32>(i % 4) * 2.5f), 0, -15.0f + static_cast<f32>(i % 20) * 1.5f + (i < 20 ? 0.0f : 0.7f) }));
                w.of(all.back()).speed = 2.0f;
            }
            (void)w.settle();
            for (u32 i = 0; i < 40; ++i) w.nav.moveTo(w.s, all[i], { i < 20 ? 32.0 : -32.0, 0, -15.0 + (i % 20) * 1.5 });
            f32 closest = 1e9f, seconds = 0;
            u32 through = 0;
            (void)w.until(60.0f, [&] {
                seconds += kStep;
                for (u32 i = 0; i < 40; ++i) for (u32 j = i + 1; j < 40; ++j) closest = (std::min)(closest, flatDistance(w.at(all[i]), w.at(all[j])));
                through = 0;
                for (u32 i = 0; i < 40; ++i) through += i < 20 ? w.at(all[i]).x > 1.5 : w.at(all[i]).x < -1.5;
                return through == 40;
            });
            ACH_LOG_INFO("Navigation", "T24.1 20 against 20 through a gap of 4 m: {} of 40 after {:.1f} s, closest {:.2f} m", through, seconds, closest);
            report(through == 40 && closest >= 0.64f, "T24.1: 20 against 20 get through a gap of 4 m without touching");
        }

        // ---- somebody runs after a goal that moves; walks around a body on the move ----
        {
            World w;
            w.floor(0, 0, 30, 30);
            w.box({ 0, 1, 0 }, { 4, 1, 4 });
            const EntityId a = w.agent({ -15, 0, 0 });
            const EntityId ball = w.box({ 15, 0.8f, -20 }, { 0.8f, 0.8f, 0.8f }, true);
            (void)w.settle();
            f32 t = 0, farthest = 0;
            (void)w.until(12.0f, [&] {
                t += kStep;
                const DVec3 goal{ 12.0 * std::cos(t * 0.25), 0, 12.0 * std::sin(t * 0.25) };
                w.nav.moveTo(w.s, a, goal);
                if (t > 10.0f) farthest = (std::max)(farthest, flatDistance(w.at(a), goal));
                return false;
            });
            const u32 asked = w.of(a).requestSerial;
            w.s.transform(a).position = { -15, 0, -20 };
            w.s.updateTransforms();
            w.nav.moveTo(w.s, a, { 15, 0, -20 });
            f32 closest = 1e9f;
            const bool there = w.until(14.0f, [&] {
                if (w.at(ball).x > -28) w.s.transform(ball).position.x -= 3.0 * kStep;
                const DVec3 p = w.at(a), b = w.at(ball);
                closest = (std::min)(closest, distanceTo({ static_cast<f32>(b.x), static_cast<f32>(b.z), 0.8f, 0.8f }, p));
                return w.of(a).state == NavAgentState::Arrived;
            });
            ACH_LOG_INFO("Navigation", "T24.1 chase: {:.2f} m behind at most, {} requests in 12 s; a box that comes towards it passes at {:.2f} m, there {}", farthest, asked, closest, there);
            report(farthest < 1.5f && asked < 90 && there && closest > 0.3f, "T24.1: it follows a goal that moves, and steps aside for a body that comes towards it");
        }

        // ---- set by hand in the editor, a child of something, a goal inside a wall, a tree in the way ----
        {
            World w;
            w.floor(0, 0, 30, 30);
            w.box({ 10, 1, 0 }, { 0.6f, 1, 3 });
            const EntityId cart = w.s.createEntity("Cart");
            w.s.transform(cart).position = { 3, 0, -4 };
            w.s.transform(cart).rotation = Quat::fromEulerDegrees({ 0, 90, 0 });
            const EntityId child = w.agent({ 2, 0, 2 });
            w.s.setParent(child, cart, false);
            const EntityId a = w.agent({ -8, 0, 0 });
            const EntityId tree = w.s.createEntity("Trunk");
            (void)tree;
            w.s.trunks().push_back({ DVec3{ 0, 0, 0 }, 0.4f, 6.0f });
            (void)w.settle();
            w.of(a).goal = { 9.8, 0, 0 };  // in the middle of the wall
            w.of(a).state = NavAgentState::Moving;
            w.of(child).goal = { -5, 0, 12 };
            w.of(child).state = NavAgentState::Moving;
            f32 trunk = 1e9f;
            const bool there = w.until(20.0f, [&] {
                trunk = (std::min)(trunk, flatDistance(w.at(a), { 0, 0, 0 }));
                return w.of(a).state == NavAgentState::Arrived && w.of(child).state == NavAgentState::Arrived;
            });
            ACH_LOG_INFO("Navigation", "T24.1 by hand: there {}, {:.2f} m from the middle of the trunk, ends at {:.2f} {:.2f}, the child at {:.2f} {:.2f}", there, trunk, w.at(a).x, w.at(a).z, w.at(child).x, w.at(child).z);
            report(there && trunk > 0.75f && trunk < 1.5f && w.at(a).x > 8.4 && w.at(a).x < 9.2 && flatDistance(w.at(child), { -5, 0, 12 }) < 0.3f, "T24.1: a goal set in the editor, a child of something, a goal inside a wall, a tree in the way");
        }

        // ---- cost: 10,000 colliders and 100 agents ----
        {
            World w;
            w.nav.setJobs(&jobs);
            w.floor(0, 0, 200, 200);
            for (u32 i = 0; i < 10000; ++i) w.box({ w.random(-190, 190), 0.5f, w.random(-190, 190) }, { 0.3f, 0.5f, 0.3f });
            std::vector<EntityId> all;
            for (u32 i = 0; i < 100; ++i) all.push_back(w.agent({ w.random(-150, 150), 0, w.random(-150, 150) }));
            w.nav.settings().streamRadius = 40.0f;
            for (u32 i = 0; i < 4000 && (i < 40 || w.nav.stats().tilesWaiting + w.nav.stats().tilesBuilding > 0); ++i)
            {
                w.step(0.0f);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            for (const EntityId e : all) w.nav.moveTo(w.s, e, w.at(e) + DVec3{ w.at(e).x > 0 ? -60.0 : 60.0, 0, 0 });
            f64 sum = 0, most = 0, stream = 0, path = 0, agents = 0;
            for (u32 i = 0; i < 360; ++i)
            {
                w.step();
                if (i < 60) continue;  // the first answers
                const NavStats& s = w.nav.stats();
                sum += s.lastUpdateMs; stream += s.lastStreamMs; path += s.lastPathMs; agents += s.lastAgentMs;
                most = (std::max)(most, s.lastUpdateMs);
            }
            ACH_LOG_INFO("Navigation", "T24.1 cost: 10,000 colliders, 100 agents walking: {:.3f} ms per frame ({:.3f} tiles, {:.3f} paths, {:.3f} agents), {:.3f} ms most; {} tiles, {} polygons, {:.1f} ms to build one",
                sum / 300, stream / 300, path / 300, agents / 300, most, w.nav.stats().tiles, w.nav.stats().polys, w.nav.stats().tileBuildMsAvg);
            report(sum / 300 <= 0.5, "T24.1: 10,000 colliders and 100 agents at or under 0.5 ms");
        }

        // ---- a large terrain ----
        {
            World w;
            const EntityId ground = w.s.createEntity("LargeTerrain");
            auto& tc = w.s.registry().emplace<LargeTerrainComponent>(ground);
            tc.size = LargeTerrainSize::Km2;
            const EntityId e = w.agent({ -60, 0, 0 });
            w.nav.settings().streamRadius = 32.0f;
            for (u32 i = 0; i < 60; ++i) w.step();
            const u32 before = w.nav.stats().tiles;  // nothing to stand on yet: the tiles wait
            const std::filesystem::path file = std::filesystem::temp_directory_path() / "acheron_nav_selftest_terrain.bin";
            {
                content::TerrainWriter writer(file, 8, 0x5e1f, &jobs);
                std::vector<i32> heights(static_cast<usize>(content::kTerrainRegionSide) * content::kTerrainRegionSide);
                std::vector<u32> splat(static_cast<usize>(content::kTerrainSplatRegionSide) * content::kTerrainSplatRegionSide, 0);
                for (u32 z = 0; z < content::kTerrainRegionSide; ++z)
                    for (u32 x = 0; x < content::kTerrainRegionSide; ++x) heights[static_cast<usize>(z) * content::kTerrainRegionSide + x] = (static_cast<i32>(x) - 16) * 8;
                writer.addRegion(0, 0, heights.data(), splat.data());
                std::string error;
                if (writer.finish(error)) tc.store = content::TerrainStore::open(file, 0x5e1f);
            }
            bool there = false;
            f32 off = 0, rise = 0;
            if (tc.store)
            {
                f32 h0 = 0, h1 = 0;
                Vec3 n;
                w.s.updateTransforms();
                (void)sampleLargeTerrain(tc, w.s.transform(ground), -60, 0, h0, n);
                (void)sampleLargeTerrain(tc, w.s.transform(ground), 60, 0, h1, n);
                w.s.transform(e).position.y = h0;
                w.s.updateTransforms();
                w.nav.moveTo(w.s, e, { 60, h1, 0 });
                there = w.until(60.0f, [&] {
                    const DVec3 p = w.at(e);
                    f32 h = 0;
                    if (sampleLargeTerrain(tc, w.s.transform(ground), p.x, p.z, h, n) && w.of(e).pathReady) off = (std::max)(off, std::abs(h - static_cast<f32>(p.y)));
                    return w.of(e).state == NavAgentState::Arrived;
                });
                rise = static_cast<f32>(w.at(e).y) - h0;
            }
            ACH_LOG_INFO("Navigation", "T24.1 large terrain: {} tiles before it is there, arrived {}, {:.2f} m higher, {:.2f} m off the ground at most", before, there, rise, off);
            report(before == 0 && there && rise > 1.5f && off < 0.15f, "T24.1: a large terrain: tiles wait for it, and an agent walks on it");
            tc.store = nullptr;
            w.nav.reset();
            std::error_code ec;
            std::filesystem::remove(file, ec);
        }
        checkAir(jobs, report);  // T26.6
    }
} // namespace acheron::world
