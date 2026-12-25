// Self-test of things that break (T25.9).
#include <Acheron/Core/JobSystem.h>
#include <Acheron/Physics/CollisionShapes.h>
#include <Acheron/World/Breaking.h>
#include <Acheron/World/Navigation.h>
#include <cmath>
#include <format>
#include <map>

namespace acheron::world
{
    using content::MeshData;
    using content::Vertex;

    namespace
    {
        void quad(MeshData& m, const Vec3& a, const Vec3& b, const Vec3& c, const Vec3& d)  // clockwise from outside
        {
            const u32 at = static_cast<u32>(m.vertices.size());
            const Vec3 n = Vec3::cross(b - a, c - a).normalized();
            for (const Vec3& p : { a, b, c, d }) { Vertex v{}; v.position = p; v.normal = n; v.uv = { p.x, p.y }; m.vertices.push_back(v); }
            for (const u32 i : { 0u, 1u, 2u, 0u, 2u, 3u }) m.indices.push_back(at + i);
        }
        MeshData box(const Vec3& h)
        {
            MeshData m;
            quad(m, { -h.x, -h.y, -h.z }, { -h.x, h.y, -h.z }, { h.x, h.y, -h.z }, { h.x, -h.y, -h.z });
            quad(m, { h.x, -h.y, h.z }, { h.x, h.y, h.z }, { -h.x, h.y, h.z }, { -h.x, -h.y, h.z });
            quad(m, { -h.x, -h.y, h.z }, { -h.x, h.y, h.z }, { -h.x, h.y, -h.z }, { -h.x, -h.y, -h.z });
            quad(m, { h.x, -h.y, -h.z }, { h.x, h.y, -h.z }, { h.x, h.y, h.z }, { h.x, -h.y, h.z });
            quad(m, { -h.x, h.y, -h.z }, { -h.x, h.y, h.z }, { h.x, h.y, h.z }, { h.x, h.y, -h.z });
            quad(m, { -h.x, -h.y, h.z }, { -h.x, -h.y, -h.z }, { h.x, -h.y, -h.z }, { h.x, -h.y, h.z });
            return m;
        }
        MeshData ring(f32 r, f32 thick, u32 around, u32 across)
        {
            MeshData m;
            const auto at = [&](u32 i, u32 k) {
                const f32 a = static_cast<f32>(i % around) * 6.2831853f / static_cast<f32>(around), b = static_cast<f32>(k % across) * 6.2831853f / static_cast<f32>(across);
                return Vec3{ (r + thick * std::cos(b)) * std::cos(a), thick * std::sin(b), (r + thick * std::cos(b)) * std::sin(a) }; };
            for (u32 i = 0; i < around; ++i) for (u32 k = 0; k < across; ++k) quad(m, at(i, k), at(i, k + 1), at(i + 1, k + 1), at(i + 1, k));
            return m;
        }

        struct Shape { f64 volume; bool closed; f32 gap; u32 open; };
        Shape look(const MeshData& a, const MeshData& b)
        {
            f64 v = 0.0;
            std::map<std::array<f32, 6>, i32> edges;
            for (const MeshData* m : { &a, &b })
                for (usize i = 0; i + 2 < m->indices.size(); i += 3)
                {
                    const Vec3 p[3] = { m->vertices[m->indices[i]].position, m->vertices[m->indices[i + 1]].position, m->vertices[m->indices[i + 2]].position };
                    v += Vec3::dot(p[0], Vec3::cross(p[1], p[2])) / 6.0;
                    for (i32 k = 0; k < 3; ++k)
                    {
                        const Vec3 &x = p[k], &y = p[(k + 1) % 3];
                        ++edges[{ x.x + 0.0f, x.y + 0.0f, x.z + 0.0f, y.x + 0.0f, y.y + 0.0f, y.z + 0.0f }];
                        --edges[{ y.x + 0.0f, y.y + 0.0f, y.z + 0.0f, x.x + 0.0f, x.y + 0.0f, x.z + 0.0f }];
                    }
                }
            bool closed = true;
            f32 gap = 0.0f;
            u32 open = 0;
            for (const auto& [e, n] : edges) if (n != 0) { closed = false; ++open; gap = (std::max)(gap, (Vec3{ e[0], e[1], e[2] } - Vec3{ e[3], e[4], e[5] }).length()); }
            return { v, closed, gap, open };
        }
    }

    std::string checkBreaking(JobSystem& jobs)
    {
        (void)jobs;
        struct Case { const char* name; MeshData mesh; Vec3 scale; f64 volume; };
        std::vector<Case> cases;
        cases.push_back({ "box", box({ 0.5f, 0.5f, 0.5f }), { 1, 1, 1 }, 1.0 });
        cases.push_back({ "wall", box({ 0.5f, 0.5f, 0.5f }), { 4.0f, 3.0f, 0.3f }, 3.6 });
        cases.push_back({ "mirrored", box({ 0.5f, 0.5f, 0.5f }), { -2.0f, 1.0f, 1.0f }, 2.0 });
        cases.push_back({ "ring", ring(1.0f, 0.3f, 24, 12), { 1, 1, 1 }, 0.0 });
        MeshData hollow = box({ 1, 1, 1 });  // a box with a room in it
        MeshData room = box({ 0.7f, 0.7f, 0.7f });
        const u32 more = static_cast<u32>(hollow.vertices.size());
        hollow.vertices.insert(hollow.vertices.end(), room.vertices.begin(), room.vertices.end());
        for (usize i = 0; i + 2 < room.indices.size(); i += 3) for (const usize k : { i, i + 2, i + 1 }) hollow.indices.push_back(more + room.indices[k]);
        cases.push_back({ "hollow box", hollow, { 1, 1, 1 }, 8.0 - 2.744 });
        cases[3].volume = look(cases[3].mesh, {}).volume;
        for (const Case& c : cases)
            for (const BreakPattern pattern : { BreakPattern::Chunks, BreakPattern::Splinters, BreakPattern::Bricks })
                for (const u32 pieces : { 2u, 13u, 60u })
                    for (const f32 rough : { 0.0f, 0.5f })
                    {
                        FractureSettings how;
                        how.pattern = pattern; how.pieces = pieces; how.rough = rough; how.scale = c.scale; how.seed = pieces + 1; how.apart = rough > 0.0f && pieces == 13;
                        const Fracture f = fracture(c.mesh.vertices, c.mesh.indices, how);
                        const std::string what = std::format("{} into {} {}{}", c.name, pieces, pattern == BreakPattern::Chunks ? "chunks" : pattern == BreakPattern::Splinters ? "splinters" : "bricks", rough > 0 ? ", rough" : "");
                        if (f.pieces.size() < 2 || f.pieces.size() > pieces * 3 + 8) return std::format("{}: {} pieces", what, f.pieces.size());
                        f64 sum = 0.0;
                        u32 leaks = 0, open = 0;
                        f32 gap = 0.0f;
                        for (const FracturePiece& p : f.pieces)
                        {
                            const Shape s = look(p.skin, p.inside);
                            sum += s.volume;
                            if (rough == 0.0f) { leaks += !s.closed; gap = (std::max)(gap, s.gap); open += s.open; }
                            if (s.volume <= 0.0) return std::format("{}: a piece of {} cubic metres", what, s.volume);
                        }
                        if (std::abs(sum - c.volume) > c.volume * 0.003) return std::format("{}: together {:.4f} instead of {:.4f} cubic metres", what, sum, c.volume);
                        if (leaks) return std::format("{}: {} of {} pieces are not closed, {} edges, up to {:.6f} m long", what, leaks, f.pieces.size(), open, gap);
                        // Everything hangs together.
                        std::vector<u32> up(f.pieces.size());
                        for (u32 i = 0; i < up.size(); ++i) up[i] = i;
                        const auto top = [&](u32 i) { while (up[i] != i) i = up[i]; return i; };
                        for (const FractureBond& b : f.bonds) up[top(b.a)] = top(b.b);
                        for (u32 i = 0; i < up.size(); ++i) if (top(i) != top(0)) return std::format("{}: piece {} touches nobody", what, i);
                        const Fracture again = fracture(c.mesh.vertices, c.mesh.indices, how);
                        if (again.pieces.size() != f.pieces.size() || again.pieces.back().skin.vertices.size() != f.pieces.back().skin.vertices.size() || std::memcmp(again.pieces.back().skin.vertices.data(), f.pieces.back().skin.vertices.data(), f.pieces.back().skin.vertices.size() * sizeof(Vertex)) != 0)
                            return what + ": not the same twice";
                    }
        return {};
    }

    std::string checkBreaking(content::AssetDatabase& assets, JobSystem& jobs)
    {
        const u64 cube = assets.resolve("builtin://mesh/cube", reflect::AssetKind::Mesh);
        struct Play
        {
            Scene scene;
            physics::SimPhysics physics;
            Breakables breaks;
            content::AssetDatabase& assets;
            JobSystem& jobs;
            u32 off{ 0 };
            bool whole{ false };
            explicit Play(content::AssetDatabase& a, JobSystem& j) : assets(a), jobs(j) { scene.setMeshes([&a](u64 id) { return a.mesh(id); }); physics.setJobs(&j); }
            EntityId box(const char* name, const DVec3& at, const Vec3& scale, u64 mesh, bool moves, f32 mass = 0.0f)
            {
                const EntityId e = scene.createEntity(name);
                scene.transform(e).position = at;
                scene.transform(e).scale = scale;
                scene.registry().emplace<MeshRendererComponent>(e).mesh.id = mesh;
                scene.registry().emplace<ColliderComponent>(e).material = "Stone";
                if (moves) scene.registry().emplace<RigidBodyComponent>(e).mass = mass;
                return e;
            }
            void run(f32 seconds)
            {
                for (i32 i = 0; i < static_cast<i32>(seconds * 60.0f); ++i)
                {
                    physics.step(scene, 1.0f / 60.0f);
                    breaks.update(scene, assets, jobs, physics.collisions(), 1.0f / 60.0f, true, true);
                    for (const BreakEvent& e : breaks.events()) { off += e.pieces; whole |= e.whole; }
                    scene.updateTransforms();
                }
            }
            u32 left(EntityId e) { const auto& g = scene.registry().get<BreakableComponent>(e).groups; return static_cast<u32>(std::ranges::count(g, 0)); }
        };

        // ---- a wall: cracks first, then a hole; what hangs on nothing falls ----
        {
            Play p(assets, jobs);
            (void)p.box("Ground", { 0, -0.5, 0 }, { 60, 1, 60 }, cube, false);
            const EntityId wall = p.box("Wall", { 0, 1.5, 0 }, { 4, 3, 0.3f }, cube, false);
            {
                BreakableComponent& b = p.scene.registry().emplace<BreakableComponent>(wall);
                b.pieces = 40; b.strength = 10.0f; b.stays = 0.0f;
            }
            p.run(0.2f);
            if (p.scene.entityCount() != 2) return "pieces before anything happened";
            (void)breakAt(p.scene, { { 0, 1.5, -0.15 }, 4.0f, 0.0f, { 0, 0, 3 }, 0.0f }, wall);
            p.run(0.1f);
            if (p.off != 0) return "a weak blow broke the wall";
            for (i32 i = 0; i < 3; ++i) (void)breakAt(p.scene, { { 0, 1.5, -0.15 }, 4.0f, 0.0f, { 0, 0, 3 }, 0.0f }, wall);
            p.run(1.5f);
            const usize count = p.scene.registry().get<BreakableComponent>(wall).groups.size();
            if (p.off == 0 || p.off > 12) return std::format("blows that add up took {} of {} pieces", p.off, count);
            if (p.left(wall) + p.off != count) return "pieces were lost";
            if (!p.scene.registry().get<BreakableComponent>(wall).opened) return "the wall is still drawn as a whole";
            f64 low = 1e9;
            p.scene.registry().each<PieceComponent, RigidBodyComponent>([&](EntityId e, const PieceComponent&, const RigidBodyComponent&) { low = (std::min)(low, p.scene.transform(e).position.y); });
            if (low < -0.2 || low > 0.8)
            {
                std::string all;
                p.scene.registry().each<PieceComponent, RigidBodyComponent>([&](EntityId e, const PieceComponent& c, const RigidBodyComponent& r) { const auto& t = p.scene.transform(e).position; const auto* mr = p.scene.registry().tryGet<MeshRendererComponent>(e); const AABB bb = mr ? p.assets.mesh(mr->mesh.id)->bounds : AABB{ Vec3(0.0f), Vec3(0.0f) }; all += std::format(" [{} at {:.2f} {:.2f} {:.2f}, {:.2f} m/s, sleeps {}, {:.2f}x{:.2f}x{:.2f} m]", c.piece, t.x, t.y, t.z, r.linearVelocity.length(), r.sleeping, bb.max.x - bb.min.x, bb.max.y - bb.min.y, bb.max.z - bb.min.z); });
                return std::format("the lowest of {} loose pieces lies at {:.2f} m:{}", p.off, low, all);
            }
            physics::RayHit hit;
            if (physics::SimPhysics::raycast(p.scene, { 0, 1.5f, -5 }, { 0, 0, 1 }, 10.0f, hit))
            {
                const auto* c = p.scene.registry().tryGet<PieceComponent>(hit.entity);
                return std::format("no way through the hole: {} {} at {:.2f} {:.2f} {:.2f}", p.scene.name(hit.entity), c ? c->piece : -9, p.scene.transform(hit.entity).worldPosition.x, p.scene.transform(hit.entity).worldPosition.y, p.scene.transform(hit.entity).worldPosition.z);
            }
            if (!physics::SimPhysics::raycast(p.scene, { 1.8f, 0.3f, -5 }, { 0, 0, 1 }, 10.0f, hit) || breakableOf(p.scene, hit.entity) != wall) return "the rest of the wall is not solid";
            // A cut through all of it: the upper part comes down.
            for (f64 x = -1.9; x < 2.0; x += 0.2) (void)breakAt(p.scene, { { x, 0.9, 0 }, 100.0f, 0.4f, {}, 0.0f }, wall);
            p.run(2.0f);
            bool high = false;
            for (const EntityId c : p.scene.childrenOf(wall)) high |= p.scene.transform(c).worldPosition.y > 1.6;
            if (high) return "something floats";
            // It is saved without its pieces and comes back with the hole.
            const std::string saved = p.scene.serialize(&assets.resolver());
            const u32 stands = p.left(wall);
            Play q(assets, jobs);
            if (!q.scene.deserialize(saved, &assets.resolver())) return "the broken wall cannot be read";
            if (q.scene.entityCount() != 2) return std::format("{} entities were saved", q.scene.entityCount());
            q.run(0.1f);
            const EntityId again = q.scene.findByName("Wall");
            if (q.scene.childrenOf(again).size() != stands || q.off != 0) return std::format("{} of {} pieces came back", q.scene.childrenOf(again).size(), stands);
        }
        // ---- a crate that falls: low it holds, high it does not; it weighs the same after that ----
        for (const bool high : { false, true })
        {
            Play p(assets, jobs);
            (void)p.box("Ground", { 0, -0.5, 0 }, { 60, 1, 60 }, cube, false);
            const EntityId crate = p.box("Crate", { 0, high ? 8.0 : 0.75, 0 }, { 1, 1, 1 }, cube, true, 20.0f);
            BreakableComponent& b = p.scene.registry().emplace<BreakableComponent>(crate);
            b.pattern = BreakPattern::Splinters; b.pieces = 20; b.stays = 1.5f; b.strength = 10.0f;
            p.run(high ? 1.6f : 1.0f);
            if ((p.off > 0) != high) return high ? "a crate held a fall of 7 m" : "a crate broke from a fall of 25 cm";
            if (!high) continue;
            f32 mass = 0.0f;
            p.scene.registry().each<RigidBodyComponent>([&](EntityId, const RigidBodyComponent& rb) { mass += rb.mass; });
            if (p.scene.isValid(crate) && p.left(crate) == 0) mass -= p.scene.registry().get<RigidBodyComponent>(crate).mass;
            if (std::abs(mass - 20.0f) > 0.3f) return std::format("the pieces of a crate of 20 kg weigh {:.2f} kg", mass);
            const usize before = p.scene.entityCount();
            p.run(4.0f);
            if (p.scene.entityCount() >= before) return "pieces stay for ever";
            (void)breakAt(p.scene, { { 0, 0.5, 0 }, 1000.0f, 50.0f, { 0, 3, 0 }, 100.0f });  // blows at what is not there any more
            (void)breakAt(p.scene, { { 0, 0.5, 0 }, 1000.0f, 0.0f, { 0, 3, 0 }, 0.0f });
            p.run(0.2f);
        }
        // ---- an explosion breaks what stands near it, and throws the pieces away ----
        for (const f64 far_ : { 1.0, 9.0 })
        {
            Play p(assets, jobs);
            p.physics.gravity = {};
            const EntityId wall = p.box("Wall", { 0, 1.5, 0 }, { 4, 3, 0.3f }, cube, false);
            BreakableComponent& b = p.scene.registry().emplace<BreakableComponent>(wall);
            b.pieces = 40; b.strength = 10.0f; b.stays = 0.0f;
            p.run(0.1f);
            (void)physics::SimPhysics::explode(p.scene, { 0, 1.5, -far_ }, 4.0f, 800.0f, 0.0f);
            p.run(0.5f);
            if ((p.off > 0) != (far_ < 4.0)) return std::format("an explosion {} m away took {} pieces", far_, p.off);
            f64 most = 0.0;
            p.scene.registry().each<PieceComponent, RigidBodyComponent>([&](EntityId e, const PieceComponent&, const RigidBodyComponent&) { most = (std::max)(most, p.scene.transform(e).position.z); });
            if (p.off && most < 0.5) return std::format("the explosion threw nothing: {:.2f} m", most);
        }
        // ---- what stands of a wall is in the way of those that find their way, the hole is not ----
        {
            Play p(assets, jobs);
            (void)p.box("Ground", { 0, -0.5, 0 }, { 10, 1, 30 }, cube, false);
            const EntityId wall = p.box("Wall", { 0, 1.5, 0 }, { 10, 3, 0.4f }, cube, false);
            BreakableComponent& b = p.scene.registry().emplace<BreakableComponent>(wall);
            b.pieces = 120; b.strength = 10.0f; b.stays = 0.5f; b.pattern = BreakPattern::Bricks;
            const EntityId walker = p.scene.createEntity("Walker");
            p.scene.registry().emplace<NavAgentComponent>(walker);
            p.scene.transform(walker).position = { 3, 0, -8 };
            p.scene.updateTransforms();
            Navigation nav;
            const auto walk = [&](f32 seconds, f32& through) {
                nav.moveTo(p.scene, walker, { 3, 0, 8 });
                f64 before = p.scene.transform(walker).position.z;
                for (i32 i = 0; i < static_cast<i32>(seconds * 60.0f); ++i)
                {
                    p.run(0.02f);
                    nav.update(p.scene, 1.0f / 60.0f);
                    p.scene.updateTransforms();
                    const DVec3 at = p.scene.transform(walker).position;
                    if (before < 0.0 && at.z >= 0.0) through = static_cast<f32>(at.x);
                    before = at.z;
                }
                return p.scene.transform(walker).position.z; };
            for (i32 i = 0; i < 60; ++i) { p.run(0.02f); nav.update(p.scene, 0.0f); }
            f32 through = 99.0f;
            if (const f64 z = walk(5.0f, through); z > 0.0) return std::format("a walker went through a wall at x {:.2f}", through);
            (void)breakAt(p.scene, { { -2.5, 1.0, 0 }, 500.0f, 1.4f, { 0, 0, 4 }, 0.0f }, wall);
            p.run(2.0f);
            if (p.off < 5) return std::format("{} pieces for a way through the wall", p.off);
            const f64 z = walk(14.0f, through);
            if (z < 7.0 || through > -1.0f || through < -4.0f) return std::format("the walker does not take the hole: it is at {:.2f}, went through at {:.2f}", z, through);
        }
        // ---- something heavy goes through a wall and keeps most of its speed; a light thing does not ----
        for (const f32 heavy : { 2.0f, 8000.0f }  /* the wall weighs 4,500 */)
        {
            Play p(assets, jobs);
            p.physics.gravity = {};
            const EntityId wall = p.box("Wall", { 0, 1.5, 0 }, { 4, 3, 0.25f }, cube, false);
            BreakableComponent& b = p.scene.registry().emplace<BreakableComponent>(wall);
            b.pattern = BreakPattern::Bricks; b.pieces = 60; b.strength = 20.0f; b.stays = 0.0f;
            p.run(0.05f);
            const EntityId ram = p.box("Ram", { 0, 1.5, -3 }, { 1, 1, 1 }, cube, true, heavy);
            p.scene.registry().get<RigidBodyComponent>(ram).linearVelocity = { 0, 0, 12 };
            p.run(1.0f);
            const f32 speed = p.scene.registry().get<RigidBodyComponent>(ram).linearVelocity.z;
            if (heavy < 10.0f ? p.off > 0 || speed > 1.0f : p.off == 0 || speed < 5.0f) return std::format("{} kg at 12 m/s: {} pieces off, then {:.1f} m/s", heavy, p.off, speed);
        }
        // ---- weight: a wall that stands on a thin foot comes down only if it carries little ----
        for (const f32 carries : { 0.0f, 4.0f })
        {
            Play p(assets, jobs);
            (void)p.box("Ground", { 0, -0.5, 0 }, { 60, 1, 60 }, cube, false);
            const EntityId wall = p.box("Wall", { 0, 1.5, 0 }, { 4, 3, 0.3f }, cube, false);
            BreakableComponent& b = p.scene.registry().emplace<BreakableComponent>(wall);
            b.pieces = 60; b.stays = 0.0f; b.carries = carries; b.fromImpact = 0.0f;
            p.run(0.1f);
            for (f64 x = -1.9; x < 1.3; x += 0.2) (void)breakAt(p.scene, { { x, 0.3, 0 }, 100.0f, 0.35f, {}, 0.0f }, wall);
            p.run(2.5f);
            const f32 share = brokenShare(p.scene, wall);
            if (carries > 0.0f ? share < 0.6f : share > 0.5f) return std::format("on a thin foot, carrying {} m: {:.0f} % came off", carries, share * 100.0f);
        }
        return {};
    }
}
