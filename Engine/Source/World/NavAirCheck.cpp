// T26.6: self-test of flying and swimming. The boxes themselves are the judge: how near does a middle ever come to one?
#include "NavigationImpl.h"
#include <Acheron/Core/Logger.h>
#include <algorithm>
#include <cmath>
#include <format>

namespace acheron::world
{
    using namespace nav;

    namespace
    {
        struct Sky
        {
            struct Block { Vec3 c, half; f32 yaw; };
            Scene s;
            Navigation nav;
            std::vector<Block> blocks;
            u32 seed{ 1234 };
            f32 random(f32 lo, f32 hi) { seed = seed * 1664525u + 1013904223u; return lo + (hi - lo) * static_cast<f32>(seed >> 8) / 16777216.0f; }
            EntityId box(const Vec3& c, const Vec3& half, f32 yaw = 0.0f)
            {
                const EntityId e = s.createEntity("Box");
                s.registry().emplace<ColliderComponent>(e).halfExtents = half;
                s.transform(e).position = DVec3(c);
                s.transform(e).rotation = Quat::fromEulerDegrees({ 0, yaw, 0 });
                blocks.push_back({ c, half, yaw * kDegToRad });
                return e;
            }
            // From a place to the nearest box
            f32 away(const DVec3& p) const
            {
                f32 least = 1e30f;
                for (const Block& b : blocks)
                {
                    const Vec3 d = p.toFloat() - b.c;
                    const f32 c = std::cos(b.yaw), n = std::sin(b.yaw);
                    const Vec3 l{ std::abs(d.x * c - d.z * n) - b.half.x, std::abs(d.y) - b.half.y, std::abs(d.x * n + d.z * c) - b.half.z };
                    least = (std::min)(least, Vec3{ (std::max)(l.x, 0.0f), (std::max)(l.y, 0.0f), (std::max)(l.z, 0.0f) }.length());
                }
                return least;
            }
            EntityId flyer(const Vec3& p, f32 radius = 0.5f, FlyerMedium medium = FlyerMedium::Air)
            {
                const EntityId e = s.createEntity("Flyer");
                auto& a = s.registry().emplace<NavAgentComponent>(e);
                a.radius = radius; a.speed = 8.0f; a.acceleration = 10.0f; a.stopDistance = 0.4f;
                s.registry().emplace<FlyerComponent>(e).medium = medium;
                s.transform(e).position = DVec3(p);
                return e;
            }
            NavAgentComponent& of(EntityId e) { return s.registry().get<NavAgentComponent>(e); }
            DVec3 at(EntityId e) { return s.transform(e).position; }
            void step(f32 dt) { s.updateTransforms(); nav.update(s, dt); s.updateTransforms(); }
            // A town: houses, some with a gate through them, bridges between roofs, a tower
            void town()
            {
                (void)box({ 0, -0.5f, 0 }, { 80, 0.5f, 80 });
                for (i32 z = -3; z <= 3; ++z)
                    for (i32 x = -3; x <= 3; ++x)
                    {
                        const f32 cx = x * 18.0f, cz = z * 18.0f, h = 5.0f + static_cast<f32>((x * 7 + z * 13 + 100) % 5) * 1.6f;
                        if ((x + z) & 1) { (void)box({ cx, h * 0.5f, cz }, { 5, h * 0.5f, 5 }, static_cast<f32>((x * 31 + z * 17) % 20)); continue; }
                        // An arch 5 m wide and 4.5 m high
                        (void)box({ cx - 4.5f, h * 0.5f, cz }, { 2, h * 0.5f, 5 });
                        (void)box({ cx + 4.5f, h * 0.5f, cz }, { 2, h * 0.5f, 5 });
                        (void)box({ cx, 4.5f + (h - 4.5f) * 0.5f, cz }, { 2.5f, (h - 4.5f) * 0.5f, 5 });
                    }
                for (i32 i = -2; i <= 2; ++i) (void)box({ i * 18.0f + 9.0f, 6.5f, i * 9.0f }, { 5, 0.2f, 1 });
                (void)box({ 9, 15, 9 }, { 1.5f, 15, 1.5f });
            }
        };
    }

    void checkAir(JobSystem& jobs, const std::function<void(bool, const char*)>& report)
    {
        // ---- the cubes against the boxes ----
        {
            Sky w;
            w.town();
            bool safe = true;
            u32 lost = 0, open = 0;
            std::vector<EntityId> made;
            for (const f32 r : { 0.5f, 1.0f, 2.0f, 4.0f }) made.push_back(w.flyer({ 0, 20, 0 }, r));
            for (const EntityId e : made) { w.of(e).goal = { 30, 20, 30 }; w.of(e).state = NavAgentState::Moving; }
            for (u32 i = 0; i < 200; ++i) w.step(0.0f);
            for (const f32 r : { 0.5f, 1.0f, 2.0f, 4.0f })
            {
                const u32 layer = airLayerOf(r, false);
                const f32 cs = 32.0f / static_cast<f32>(airLayer(layer).cells);
                for (u32 i = 0; i < 20000; ++i)
                {
                    const DVec3 p{ w.random(1, 31), w.random(0, 24), w.random(1, 31) };
                    const AirCube c = w.nav.impl()->air.at(layer, p);
                    if (!c.known) { safe = false; continue; }
                    const f32 d = w.away(p);
                    if (c.free && d < r - 1e-3f) safe = false;
                    if (d > r + cs * 2.9f + 0.05f) { ++open; lost += !c.free; }
                }
            }
            if (!safe || lost) ACH_LOG_WARN("Navigation", "air cubes: safe {}, {} of {} open places are shut", safe, lost, open);
            report(safe && lost == 0 && open > 10000, "T26.6: free cubes keep the radius from every wall, for four sizes");
        }

        // ---- a way through a gate, over a wall, and none ----
        {
            Sky w;
            (void)w.box({ 0, -0.5f, 0 }, { 60, 0.5f, 60 });
            (void)w.box({ -22, 15, 0 }, { 19, 15, 1 });   // a wall 30 high with a gate 6 wide, 6 high at x = 0
            (void)w.box({ 22, 15, 0 }, { 19, 15, 1 });
            (void)w.box({ 0, 18, 0 }, { 3, 12, 1 });
            const EntityId e = w.flyer({ 12, 3, -12 });
            (void)w.nav.moveTo(w.s, e, { 12, 3, 12 });
            f64 length = 0.0, least = 1e9;
            DVec3 before = w.at(e);
            u32 frames = 0;
            for (; frames < 60 * 20 && w.of(e).state == NavAgentState::Moving; ++frames)
            {
                w.step(1.0f / 60.0f);
                length += (w.at(e) - before).length();
                before = w.at(e);
                least = (std::min)(least, static_cast<f64>(w.away(w.at(e))));
            }
            // Straight to the corner of the gate that a body of 0.5 m can take, through it, and on.
            const f64 best = 2.0 * std::hypot(12.0 - 2.5, 12.0 - 1.5) + 3.0;
            const bool gate = w.of(e).state == NavAgentState::Arrived && (w.at(e) - DVec3{ 12, 3, 12 }).length() < 0.6 && least >= 0.499 && length < best * 1.12;
            const f64 took = length;
            // Shut in: no way, and it is told
            for (const Vec3& c : { Vec3{ 40, 5, 40 } })
                for (const Vec3& d : { Vec3{ 5, 0, 0 }, Vec3{ -5, 0, 0 }, Vec3{ 0, 5, 0 }, Vec3{ 0, 0, 5 }, Vec3{ 0, 0, -5 } })
                    (void)w.box(c + d, { d.x != 0 ? 0.5f : 5.5f, d.y != 0 ? 0.5f : 5.5f, d.z != 0 ? 0.5f : 5.5f });
            for (u32 i = 0; i < 90; ++i) w.step(1.0f / 60.0f);
            (void)w.nav.moveTo(w.s, e, { 40, 5, 40 });
            for (u32 i = 0; i < 60 * 25 && w.of(e).state == NavAgentState::Moving; ++i) { w.step(1.0f / 60.0f); least = (std::min)(least, static_cast<f64>(w.away(w.at(e)))); }
            const DVec3 end = w.at(e);
            const bool shut = w.of(e).state != NavAgentState::Moving && !(std::abs(end.x - 40) < 4.5 && std::abs(end.z - 40) < 4.5 && end.y < 9.5) && least >= 0.499;
            if (!gate || !shut) ACH_LOG_WARN("Navigation", "air: gate {} ({:.1f} m, best {:.1f} m, {} frames, nearest wall {:.2f} m), shut {} (state {}, at {:.1f} {:.1f} {:.1f})", gate, took, best, frames, least, shut, static_cast<i32>(w.of(e).state), end.x, end.y, end.z);
            ACH_LOG_INFO("Navigation", "T26.6: through a gate {:.1f} m, the shortest way is {:.1f} m", took, best);
            report(gate, "T26.6: the short way through a gate");
            report(shut, "T26.6: a room without a door is not entered");
        }

        // ---- something is built in the way ----
        {
            Sky w;
            (void)w.box({ 0, -0.5f, 0 }, { 60, 0.5f, 60 });
            const EntityId e = w.flyer({ -20, 4, 0 });
            w.of(e).speed = 5.0f;
            (void)w.nav.moveTo(w.s, e, { 20, 4, 0 });
            for (u32 i = 0; i < 90; ++i) w.step(1.0f / 60.0f);
            (void)w.box({ 6, 6, 0 }, { 1, 6, 12 });
            f32 least = 1e9f;
            for (u32 i = 0; i < 60 * 20 && w.of(e).state == NavAgentState::Moving; ++i) { w.step(1.0f / 60.0f); least = (std::min)(least, w.away(w.at(e))); }
            const bool round = w.of(e).state == NavAgentState::Arrived && least >= 0.499f;
            if (!round) ACH_LOG_WARN("Navigation", "air: built in the way: state {}, nearest wall {:.2f} m", static_cast<i32>(w.of(e).state), least);
            report(round, "T26.6: a wall that is built in the way is gone around");
        }

        // ---- sitting down and taking off ----
        {
            Sky w;
            (void)w.box({ 0, -0.5f, 0 }, { 60, 0.5f, 60 });
            (void)w.box({ 10, 2, 0 }, { 2, 2, 2 });
            const EntityId e = w.flyer({ -10, 8, 0 });
            (void)w.nav.landAt(w.s, e, { 10, 4, 0 });
            f32 touch = 0.0f;
            for (u32 i = 0; i < 60 * 15 && w.of(e).state == NavAgentState::Moving; ++i) { w.step(1.0f / 60.0f); if (w.of(e).state == NavAgentState::Moving) touch = static_cast<f32>(w.of(e).velocity.length()); }
            const auto& f = w.s.registry().get<FlyerComponent>(e);
            const bool down = f.landed && (w.at(e) - DVec3{ 10, 4, 0 }).length() < 0.01 && touch < 1.5f;
            for (u32 i = 0; i < 60; ++i) w.step(1.0f / 60.0f);
            const bool sits = (w.at(e) - DVec3{ 10, 4, 0 }).length() < 0.01;
            (void)w.nav.moveTo(w.s, e, { -10, 3, 5 });
            f32 lowest = 1e9f;
            for (u32 i = 0; i < 60 * 15 && w.of(e).state == NavAgentState::Moving; ++i) { w.step(1.0f / 60.0f); if (i > 90) lowest = (std::min)(lowest, w.away(w.at(e))); }
            const bool off = !f.landed && w.of(e).state == NavAgentState::Arrived && lowest >= 0.499f;
            if (!down || !sits || !off) ACH_LOG_WARN("Navigation", "air: down {} (touches at {:.2f} m/s, {:.2f} {:.2f} {:.2f}), sits {}, off {} ({:.2f})", down, touch, w.at(e).x, w.at(e).y, w.at(e).z, sits, off, lowest);
            report(down && sits && off, "T26.6: landing on a roof, sitting, taking off");
        }

        // ---- under water ----
        {
            Sky w;
            (void)w.box({ 0, -12.5f, 0 }, { 60, 0.5f, 60 });
            (void)w.box({ 0, -6, 0 }, { 2, 6, 14 });      // a reef up to the surface
            auto& sea = w.s.registry().emplace<OceanComponent>(w.s.createEntity("Sea"));
            sea.seaLevel = 0.0f;
            const EntityId e = w.flyer({ -15, -5, 0 }, 0.5f, FlyerMedium::Water);
            w.of(e).speed = 4.0f;
            (void)w.nav.moveTo(w.s, e, { 15, 3, 0 });  // above the surface: as high as it can
            f64 highest = -1e9;
            f32 least = 1e9f;
            for (u32 i = 0; i < 60 * 30 && w.of(e).state == NavAgentState::Moving; ++i) { w.step(1.0f / 60.0f); highest = (std::max)(highest, w.at(e).y); least = (std::min)(least, w.away(w.at(e))); }
            const DVec3 end = w.at(e);
            const bool swims = w.of(e).state == NavAgentState::Arrived && highest <= -0.49 && least >= 0.499f && end.x > 13.0 && end.y > -3.0;
            if (!swims) ACH_LOG_WARN("Navigation", "water: state {}, highest {:.2f}, nearest wall {:.2f} m, ends at {:.1f} {:.1f} {:.1f}", static_cast<i32>(w.of(e).state), highest, least, end.x, end.y, end.z);
            report(swims, "T26.6: a swimmer goes around a reef and stays below the surface");
        }

        // ---- 50 over and through a town ----
        for (const f32 fps : { 60.0f, 30.0f, 144.0f })
        {
            Sky w;
            w.town();
            w.nav.setJobs(&jobs);
            std::vector<EntityId> birds;
            for (u32 i = 0; i < 50; ++i) birds.push_back(w.flyer({ -58.0f + 2.4f * static_cast<f32>(i), 2.0f + static_cast<f32>(i % 5) * 2.0f, i % 2 ? -66.0f : 66.0f }));
            for (u32 i = 0; i < 40; ++i) { w.step(0.0f); w.nav.flush(); }
            const f32 dt = 1.0f / fps, seconds = fps == 60.0f ? 60.0f : 20.0f;
            f32 wall = 1e9f, each = 1e9f;
            f64 ms = 0.0, most = 0.0, flown = 0.0, steepest = 0.0;
            u32 arrived = 0, failed = 0, frames = 0, near1 = 0, touching = 0, under = 0, jolts = 0;
            std::vector<DVec3> before(birds.size());
            std::vector<Vec3> speed(birds.size());
            for (; frames < static_cast<u32>(seconds * fps); ++frames)
            {
                for (usize i = 0; i < birds.size(); ++i)
                {
                    before[i] = w.at(birds[i]);
                    NavAgentComponent& a = w.of(birds[i]);
                    if (a.state == NavAgentState::Moving) continue;
                    arrived += a.state == NavAgentState::Arrived;
                    failed += a.state == NavAgentState::Failed;
                    DVec3 goal{};
                    do goal = { w.random(-66, 66), w.random(1.5f, 12.0f), w.random(-66, 66) }; while (w.away(goal) < 2.2f);
                    (void)w.nav.moveTo(w.s, birds[i], goal);
                }
                w.step(dt);
                const NavStats& st = w.nav.stats();
                ms += st.lastAirMs;
                if (frames > 120) most = (std::max)(most, st.lastAirMs);
                for (usize i = 0; i < birds.size(); ++i)
                {
                    const DVec3 p = w.at(birds[i]);
                    const f32 d = w.away(p);
                    wall = (std::min)(wall, d);
                    near1 += d < 2.0f;
                    if (p.y < 4.5) for (i32 z = -3; z <= 3; ++z) for (i32 x = -3; x <= 3; ++x) under += !((x + z) & 1) && std::abs(p.x - x * 18.0) < 2.5 && std::abs(p.z - z * 18.0) < 5.0;
                    flown += (p - before[i]).length();
                    const Vec3 v = (p - before[i]).toFloat() * fps;
                    jolts += frames > 30 && (v - speed[i]).length() * fps > 60.0f;
                    if (frames > 30) steepest = (std::max)(steepest, static_cast<f64>((v - speed[i]).length()) * fps);
                    speed[i] = v;
                    for (usize k = i + 1; k < birds.size(); ++k) { const f32 q = static_cast<f32>((p - w.at(birds[k])).length()); each = (std::min)(each, q); touching += q < 1.0f; }
                }
            }
            const f64 average = ms / frames;
            ACH_LOG_INFO("Navigation", "T26.6: 50 flyers over a town at {:.0f} fps for {:.0f} s: {:.3f} ms a frame ({:.2f} at most), {} arrived, {} failed, {:.1f} m/s, nearest wall {:.2f} m, {:.0f} % of the time within 2 m of one, {:.1f} % under an arch, hardest change of speed {:.0f} m/s2, {:.2f} jolts a minute and flyer, nearest pair {:.2f} m, touching {:.3f} % of the time, {} tiles of {:.1f} ms",
                fps, seconds, average, most, arrived, failed, flown / (50.0 * seconds), wall, 100.0 * near1 / (50.0 * frames), 100.0 * under / (50.0 * frames), steepest, jolts / (50.0 * seconds / 60.0), each, 100.0 * touching / (50.0 * frames), w.nav.stats().airTiles, w.nav.stats().airBuildMsAvg);
            const bool fine = wall >= 0.499f && failed == 0 && arrived > static_cast<u32>(seconds * 2.5f) && under > 0 && average < 1.0 && flown / (50.0 * seconds) > 4.5 && touching * 1000 < 50 * frames;
            report(fine, fps == 60.0f ? "T26.6: 50 cross a town with arches and never touch a wall, for less than 1 ms" : fps == 30.0f ? "T26.6: the same at 30 frames a second" : "T26.6: the same at 144 frames a second");
        }
    }
} // namespace acheron::world
