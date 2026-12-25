#include "World.h"
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/World/Sprites.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <random>

// Self-test of T25.1.
namespace acheron::physics
{
    using namespace world;

    namespace
    {
        constexpr f32 kStep = 1.0f / 60.0f;

        struct Place  // a scene with a floor and a few ways to put things into it
        {
            Scene scene;
            SimPhysics physics;
            std::unordered_map<u64, std::unique_ptr<content::MeshAsset>> meshes;

            explicit Place(JobSystem* jobs = nullptr, bool floor = true)
            {
                physics.setJobs(jobs);
                scene.setMeshes([this](u64 id) -> const content::MeshAsset* { const auto it = meshes.find(id); return it != meshes.end() ? it->second.get() : nullptr; });
                if (floor) ground = box({ 0, -0.5, 0 }, { 100, 0.5f, 100 }, 0.0f);
            }
            EntityId ground{ ecs::kNullEntity };

            u64 mesh(const std::vector<Vec3>& points, const std::vector<u32>& indices)
            {
                auto m = std::make_unique<content::MeshAsset>();
                m->id = 1000 + meshes.size();
                static u64 revision = 1000;
                m->revision = ++revision;
                for (const Vec3& p : points) { m->cpuVertices.emplace_back().position = p; }
                m->cpuIndices = indices;
                const u64 id = m->id;
                meshes[id] = std::move(m);
                return id;
            }
            EntityId box(const DVec3& at, const Vec3& half, f32 mass, const char* name = "Box")
            {
                const EntityId e = scene.createEntity(name);
                scene.transform(e).position = at;
                scene.registry().emplace<ColliderComponent>(e).halfExtents = half;
                if (mass > 0.0f) { auto& rb = scene.registry().emplace<RigidBodyComponent>(e); rb.mass = mass; rb.restitution = 0.0f; }
                return e;
            }
            EntityId ball(const DVec3& at, f32 radius, f32 mass)
            {
                const EntityId e = box(at, { 1, 1, 1 }, mass, "Ball");
                collider(e).shape  = ColliderShape::Sphere;
                collider(e).radius = radius;
                return e;
            }
            RigidBodyComponent& body(EntityId e) { return scene.registry().get<RigidBodyComponent>(e); }
            ColliderComponent& collider(EntityId e) { return scene.registry().get<ColliderComponent>(e); }
            DVec3& at(EntityId e) { return scene.transform(e).position; }
            JointComponent& joint(EntityId e, JointKind kind, EntityId other = ecs::kNullEntity)
            {
                JointComponent& j = scene.registry().emplace<JointComponent>(e);
                j.kind = kind;
                if (other) j.other.uuid = scene.uuid(other);
                return j;
            }
            void run(f32 seconds, f32 dt = kStep) { for (i32 i = 0; i < static_cast<i32>(std::lround(seconds / dt)); ++i) physics.step(scene, dt); }
        };

        std::string shapes()
        {
            std::mt19937 rng(7);
            std::uniform_real_distribution<f32> u(-1.0f, 1.0f);
            // A box from many points in it
            std::vector<Vec3> cloud;
            for (u32 i = 0; i < 8; ++i) cloud.push_back({ (i & 1) ? 1.0f : -1.0f, (i & 2) ? 0.5f : -0.5f, (i & 4) ? 2.0f : -2.0f });
            for (u32 i = 0; i < 500; ++i) cloud.push_back({ u(rng) * 0.99f, u(rng) * 0.495f, u(rng) * 1.98f });
            const auto box = buildConvexHull(cloud);
            if (box->points.size() != 8 || box->faces.size() != 6 || box->edges.size() != 12 || std::abs(box->volume - 8.0f) > 0.001f)
                return std::format("the hull of a box has {} points, {} faces, {} edges, volume {:.3f}", box->points.size(), box->faces.size(), box->edges.size(), box->volume);
            if (std::abs(box->inertia[0] - (0.25f + 4.0f) / 3.0f) > 1e-3f || std::abs(box->inertia[3]) > 1e-4f) return "the hull of a box turns wrongly";
            // A ball: everything inside, closed, of about the right size
            for (u32 round = 0; round < 40; ++round)
            {
                cloud.clear();
                const Vec3 stretch{ 1.0f + u(rng) * 0.9f, 1.0f + u(rng) * 0.9f, 1.0f + u(rng) * 0.9f }, off{ u(rng) * 5.0f, u(rng) * 5.0f, u(rng) * 5.0f };
                for (u32 i = 0; i < 400; ++i) cloud.push_back(Vec3{ u(rng), u(rng), u(rng) }.normalized() * stretch * (round % 2 ? 1.0f : 0.3f + 0.7f * std::abs(u(rng))) + off);
                const auto h = buildConvexHull(cloud);
                if (h->points.size() - h->edges.size() + h->faces.size() != 2) return std::format("hull {} is not closed: {} - {} + {}", round, h->points.size(), h->edges.size(), h->faces.size());
                f32 out = 0.0f;
                for (const ConvexHull::Face& f : h->faces) for (const Vec3& p : cloud) out = (std::max)(out, Vec3::dot(f.normal, p) - f.offset);
                if (out > 0.25f) return std::format("a point stands {:.3f} out of hull {}", out, round);
                const Shape s = [&] { Shape x; x.kind = Shape::Kind::Hull; x.hull = h.get(); x.center = h->center; x.measure(); return x; }();
                if (nearest(s, h->center).distance >= 0.0f) return "the middle of a hull is not inside";
                // A ray from outside to the middle and a ball on the same way
                const Vec3 from = h->center + Vec3{ u(rng), u(rng), u(rng) }.normalized() * 8.0f, way = (h->center - from).normalized();
                f32 a = 100.0f, b = 100.0f;
                Vec3 n{};
                if (!cast(s, from, way, 0.0f, a, n) || !cast(s, from, way, 0.2f, b, n)) return "a ray misses a hull";
                if (b > a + 1e-3f || std::abs(nearest(s, from + way * a).distance) > 2e-3f || std::abs(nearest(s, from + way * b).distance - 0.2f) > 2e-3f) return "a ray or a ball stops at the wrong place";
            }
            // Boxes as boxes and as hulls: the same answer. And what is pushed out by it is out.
            const Vec3 corners[2]{ { -0.5f, -0.5f, -0.5f }, { 0.5f, 0.5f, 0.5f } };
            const auto unit = buildConvexHull(corners);
            u32 hits = 0, differ = 0;
            for (u32 i = 0; i < 4000; ++i)
            {
                Shape a[2], b[2];
                std::shared_ptr<const ConvexHull> hold[2];
                for (u32 k = 0; k < 2; ++k)
                {
                    Shape& s = (k ? b : a)[0];
                    const Quat q = Quat::fromAxisAngle(Vec3{ u(rng), u(rng), u(rng) }.normalized(), u(rng) * 3.0f);
                    s.axes[0] = q.rotate({ 1, 0, 0 }); s.axes[1] = q.rotate({ 0, 1, 0 }); s.axes[2] = q.rotate({ 0, 0, 1 });
                    s.half = Vec3{ 0.6f + u(rng) * 0.4f, 0.6f + u(rng) * 0.4f, 0.6f + u(rng) * 0.4f };
                    s.center = k ? Vec3{ u(rng), u(rng), u(rng) } * 1.3f : Vec3{};
                    s.measure();
                    Shape& h = (k ? b : a)[1];
                    h = s;
                    hold[k]  = scaledHull(*unit, s.half * 2.0f);
                    h.kind   = Shape::Kind::Hull;
                    h.hull   = hold[k].get();
                    h.origin = s.center;
                    h.measure();
                }
                f32 gap[4];
                Vec3 normal[4];
                for (u32 v = 0; v < 4; ++v)
                {
                    Manifold m[kMostManifolds];
                    const u32 n = collide(a[v & 1], b[v >> 1], 0.0f, m);
                    gap[v] = 1.0f;
                    if (n) for (u32 k = 0; k < m[0].count; ++k) gap[v] = (std::min)(gap[v], m[0].gaps[k]);
                    normal[v] = m[0].normal;
                    if (!n) continue;
                    Shape out = a[v & 1];  // moved out along the normal it must be free, and not before
                    const Vec3 way = m[0].normal * (-gap[v] + 0.002f);
                    out.center += way; out.origin += way;
                    out.measure();
                    Manifold r[kMostManifolds];
                    if (collide(out, b[v >> 1], 0.0f, r) && r[0].gaps[0] < -0.012f) return std::format("two boxes ({}) still touch after the push-out: {:.4f} of {:.4f}", v, r[0].gaps[0], gap[v]);
                }
                hits += gap[0] < 0.0f;
                if (std::abs(gap[0] - gap[3]) > 0.02f) ++differ;
            }
            if (hits < 500 || differ > hits / 50) return std::format("boxes and hulls of boxes do not agree: {} of {}", differ, hits);
            return {};
        }

        std::string joints()
        {
            {   // A door: hangs on its hinge, stops at 80 degrees, a spring closes it
                Place p;
                const EntityId door = p.box({ 0.5, 1.2, 0 }, { 0.5f, 1.0f, 0.03f }, 20.0f, "Door");
                JointComponent& h = p.joint(door, JointKind::Hinge);
                h.anchor = { -0.5f, 0, 0 };
                h.limited = true; h.low = -80.0f; h.high = 80.0f;
                p.run(0.1f);
                p.body(door).angularVelocity = { 0, 6.0f, 0 };
                p.run(3.0f);
                const f32 open = p.scene.registry().get<JointComponent>(door).position;
                const Vec3 edge = (p.at(door)).toFloat() + p.scene.transform(door).rotation.rotate({ -0.5f, 0, 0 });
                if (std::abs(open) > 81.0f || std::abs(open) < 20.0f || (edge - Vec3{ 0, 1.2f, 0 }).length() > 0.01f) return std::format("the door is at {:.1f} degrees, its hinge {:.3f} m off", open, (edge - Vec3{ 0, 1.2f, 0 }).length());
                auto& j = p.scene.registry().get<JointComponent>(door);
                j.spring = 1.0f;
                p.run(4.0f);
                if (std::abs(j.position) > 1.0f) return std::format("the spring leaves the door open by {:.1f} degrees", j.position);
                j.spring = 0.0f; j.limited = false; j.motor = true; j.motorSpeed = 90.0f; j.motorForce = 500.0f;
                p.run(1.0f);
                if (std::abs(p.body(door).angularVelocity.y - kPi * 0.5f) > 0.05f) return std::format("the motor turns with {:.2f} rad/s", p.body(door).angularVelocity.y);
            }
            {   // 20 links with a load of 50 times their mass
                Place p(nullptr, false);
                EntityId before = ecs::kNullEntity;
                for (u32 i = 0; i < 20; ++i)
                {
                    const EntityId link = p.box({ 0.2 * i + 0.1, 0, 0 }, { 0.1f, 0.03f, 0.03f }, 1.0f, "Link");
                    p.collider(link).layer = 4;  // links do not touch each other
                    p.joint(link, JointKind::Ball, before).anchor = { -0.1f, 0, 0 };
                    before = link;
                }
                const EntityId load = p.ball({ 4.3, 0, 0 }, 0.3f, 50.0f);
                p.collider(load).layer = 4;
                p.joint(load, JointKind::Ball, before).anchor = { -0.3f, 0, 0 };
                f32 longest = 0.0f;
                for (u32 i = 0; i < 600; ++i) { p.physics.step(p.scene, kStep); longest = (std::max)(longest, p.at(load).toFloat().length()); }
                if (longest > 4.3f * 1.06f || !std::isfinite(longest)) return std::format("a chain of 4.3 m stretches to {:.2f} m", longest);
            }
            {   // A bridge tight between two posts: it sags, sways and comes to rest, and does not start to swing by itself
                Place p(nullptr, false);
                EntityId before = ecs::kNullEntity;
                std::vector<EntityId> planks;
                for (u32 i = 0; i < 16; ++i)
                {
                    const EntityId e = p.box({ 0.5 * i + 0.25, 0, 0 }, { 0.235f, 0.04f, 0.8f }, 12.0f, "Plank");
                    JointComponent& j = p.joint(e, JointKind::Hinge, before);
                    j.anchor = { -0.25f, 0, 0 };
                    j.axis   = { 0, 0, 1 };
                    planks.push_back(e);
                    before = e;
                }
                const EntityId hook = p.scene.createEntity("Hook", before);  // a second joint of the last one
                JointComponent& end = p.scene.registry().emplace<JointComponent>(hook);
                end.kind   = JointKind::Ball;
                end.anchor = { 0.25f, 0, 0 };
                f32 late = 0.0f;
                f64 lowest = 0.0;
                for (u32 i = 0; i < 900; ++i)
                {
                    p.physics.step(p.scene, kStep);
                    for (const EntityId e : planks) { if (i > 600) late = (std::max)(late, p.body(e).linearVelocity.length()); lowest = (std::min)(lowest, p.at(e).y); }
                }
                if (!(late < 1.5f) || lowest < -0.6) return std::format("a bridge moves at {:.1f} m/s after 10 s and sags {:.2f} m", late, -lowest);
            }
            {   // Slider, rope, brake, break
                Place p;
                const EntityId lift = p.box({ 0, 2, 0 }, { 0.5f, 0.1f, 0.5f }, 10.0f);
                auto& s = p.joint(lift, JointKind::Slider);
                s.limited = true; s.low = -1.0f; s.high = 0.5f;
                p.run(2.0f);
                if (std::abs(p.at(lift).y - 1.0) > 0.02 || std::abs(p.at(lift).x) > 0.002) return std::format("the slider rests at {:.3f}, {:.3f}", p.at(lift).x, p.at(lift).y);
                p.scene.registry().get<JointComponent>(lift).motor = true;
                p.scene.registry().get<JointComponent>(lift).motorSpeed = 1.0f;
                p.scene.registry().get<JointComponent>(lift).motorForce = 1000.0f;
                p.run(3.0f);
                if (std::abs(p.at(lift).y - 2.5) > 0.02) return std::format("the lift stops at {:.3f}", p.at(lift).y);

                const EntityId hook = p.scene.createEntity("Hook"), swing = p.ball({ 12, 5, 0 }, 0.2f, 5.0f);
                p.at(hook) = { 10, 5, 0 };
                p.joint(swing, JointKind::Distance, hook).breakForce = 1000.0f;
                f32 longest = 0.0f;
                for (u32 i = 0; i < 240; ++i) { p.physics.step(p.scene, kStep); longest = (std::max)(longest, (p.at(swing) - p.at(hook)).toFloat().length()); }
                if (longest > 2.03f || p.at(swing).y > 4.9) return std::format("a rope of 2 m is {:.3f} m long", longest);
                if (p.scene.registry().get<JointComponent>(swing).broken) return "the rope breaks under a small load";
                p.body(swing).mass = 500.0f;
                bool told = false;
                for (u32 i = 0; i < 120; ++i) { p.physics.step(p.scene, kStep); told |= !p.physics.brokenJoints().empty(); }
                if (!told || p.at(swing).y > 0.5) return "the rope holds what it cannot hold";
            }
            return {};
        }

        std::string fastAndMesh()
        {
            {   // Bullets against 2 cm of wall: as a box, as triangles, and against a crate that can move
                Place p;
                (void)p.box({ 0, 1, 5 }, { 3, 1, 0.01f }, 0.0f);
                const u64 sheet = p.mesh({ { -3, -1, 0 }, { 3, -1, 0 }, { 3, 1, 0 }, { -3, 1, 0 } }, { 0, 2, 1, 0, 3, 2 });
                const EntityId wall = p.box({ 20, 1, 5 }, { 1, 1, 1 }, 0.0f);
                p.collider(wall).shape = ColliderShape::Mesh;
                p.collider(wall).mesh.id = sheet;
                const EntityId crate = p.box({ 40, 0.5, 5 }, { 0.5f, 0.5f, 0.1f }, 50.0f);
                EntityId shots[3];
                for (u32 i = 0; i < 3; ++i) { shots[i] = p.ball({ 20.0 * i, 0.8, -5 + 0.37 * i }, 0.03f, 0.2f); p.body(shots[i]).linearVelocity = { 0, 0, 400.0f }; p.body(shots[i]).useGravity = false; }
                p.run(0.5f);
                for (u32 i = 0; i < 2; ++i) if (p.at(shots[i]).z > 5.0) return std::format("a bullet goes through wall {}: {:.2f}", i, p.at(shots[i]).z);
                if (p.at(crate).z < 5.05) return "a bullet does not move the crate";
            }
            {   // A crate slides over a floor of 800 triangles as over one plane
                f64 end[2]{};
                f32 hop = 0.0f;
                for (u32 kind = 0; kind < 2; ++kind)
                {
                    Place p(nullptr, kind == 0);
                    if (kind)
                    {
                        std::vector<Vec3> points;
                        std::vector<u32> indices;
                        for (u32 z = 0; z <= 20; ++z) for (u32 x = 0; x <= 20; ++x) points.push_back({ static_cast<f32>(x) * 0.7f - 2.0f, 0.0f, static_cast<f32>(z) * 0.7f - 7.0f });
                        for (u32 z = 0; z < 20; ++z) for (u32 x = 0; x < 20; ++x) { const u32 i = z * 21 + x; indices.insert(indices.end(), { i, i + 21, i + 1, i + 1, i + 21, i + 22 }); }
                        const EntityId f = p.box({}, { 1, 1, 1 }, 0.0f);
                        p.collider(f).shape = ColliderShape::Mesh;
                        p.collider(f).mesh.id = p.mesh(points, indices);
                    }
                    const EntityId crate = p.box({ 0, 0.25, 0.1 }, { 0.25f, 0.25f, 0.25f }, 10.0f);
                    p.run(0.2f);
                    p.body(crate).linearVelocity = { 6.0f, 0, 0.3f };
                    for (u32 i = 0; i < 180; ++i) { p.physics.step(p.scene, kStep); if (kind) hop = (std::max)(hop, static_cast<f32>(p.at(crate).y) - 0.25f); }
                    end[kind] = p.at(crate).x;
                    if (std::abs(p.at(crate).y - 0.25) > 0.02) return std::format("a crate on triangles lies at {:.3f}", p.at(crate).y);
                }
                if (hop > 0.01f || std::abs(end[0] - end[1]) > 0.05) return std::format("a crate on triangles hops {:.3f} m and slides {:.3f} m instead of {:.3f} m", hop, end[1], end[0]);
            }
            {   // Hulls: a pyramid stands on its base, a moving mesh is its hull, a crate rests on a hull
                Place p;
                const u64 pyramid = p.mesh({ { -0.5f, 0, -0.5f }, { 0.5f, 0, -0.5f }, { 0.5f, 0, 0.5f }, { -0.5f, 0, 0.5f }, { 0, 1, 0 } }, { 0, 1, 2, 0, 2, 3, 0, 4, 1, 1, 4, 2, 2, 4, 3, 3, 4, 0 });
                const EntityId e = p.box({ 0, 0.5, 0 }, { 1, 1, 1 }, 10.0f), table = p.box({ 5, 0, 0 }, { 1, 1, 1 }, 0.0f), on = p.box({ 5, 1.6, 0 }, { 0.2f, 0.2f, 0.2f }, 5.0f);
                p.collider(e).shape = ColliderShape::Mesh;
                p.collider(e).mesh.id = pyramid;
                p.scene.transform(e).rotation = Quat::fromAxisAngle({ 0, 0, 1 }, 0.4f);
                const u64 slab = p.mesh({ { -1, 0, -1 }, { 1, 0, -1 }, { 1, 0, 1 }, { -1, 0, 1 }, { -1, 1, -1 }, { 1, 1, -1 }, { 1, 1, 1 }, { -1, 1, 1 } }, { 0, 1, 2 });
                p.collider(table).shape = ColliderShape::Hull;
                p.collider(table).mesh.id = slab;
                p.run(5.0f);
                const f32 upright = p.scene.transform(e).rotation.rotate({ 0, 1, 0 }).y;
                if (upright < 0.999f || std::abs(p.at(e).y) > 0.02 || !p.body(e).sleeping) return std::format("the pyramid stands {:.3f} upright at {:.3f}{}", upright, p.at(e).y, p.body(e).sleeping ? "" : " and does not rest");
                if (std::abs(p.at(on).y - 1.2) > 0.02) return std::format("the crate on the hull lies at {:.3f}", p.at(on).y);
            }
            return {};
        }

        // T25.9: a pile on something that is moved from outside: see World::step about pairs of indices.
        std::string pushedPile()
        {
            Place p;
            const EntityId lift = p.box({ 0, 1, 0 }, { 3.0f, 0.1f, 3.0f }, 0.0f);
            std::vector<EntityId> pile;
            for (i32 i = 0; i < 12; ++i) pile.push_back(p.box({ -1.5 + 1.01 * (i % 4), 1.62 + 1.02 * (i / 4), 0 }, { 0.5f, 0.5f, 0.5f }, 5.0f));
            for (i32 i = 0; i < 90; ++i) { p.at(lift).x += 0.01; p.at(lift).y += 0.005; p.run(1.0f / 60.0f); }
            for (const EntityId e : pile) if (p.at(e).y < 1.7) return std::format("a crate of the pile on the lift is at {:.2f} m", p.at(e).y);
            return {};
        }

        std::string rulesAndZones()
        {
            const PhysicsRules before = rules();
            std::string wrong;
            {
                Place p;
                // Debris does not touch debris; ice slides, rubber does not
                const EntityId a = p.box({ 0, 0.5, 0 }, { 0.5f, 0.5f, 0.5f }, 1.0f), b = p.box({ 0, 2.5, 0 }, { 0.5f, 0.5f, 0.5f }, 1.0f);
                p.collider(a).layer = p.collider(b).layer = 4;
                const EntityId ice = p.box({ 5, 0.25, 0 }, { 0.25f, 0.25f, 0.25f }, 0.0f), rubber = p.box({ 10, 0.25, 0 }, { 0.25f, 0.25f, 0.25f }, 0.0f);
                for (const EntityId e : { ice, rubber }) p.scene.registry().emplace<RigidBodyComponent>(e).mass = 0.0f;
                p.collider(ice).material = "Ice";
                p.collider(rubber).material = "Rubber";
                p.run(0.1f);
                for (const EntityId e : { ice, rubber }) p.body(e).linearVelocity = { 0, 0, 4 };
                p.run(2.0f);
                if (std::abs(p.at(b).y - 0.5) > 0.02) wrong = "layers that do not meet touch";
                else if (p.at(ice).z < 4.0 || p.at(rubber).z > 1.5) wrong = std::format("ice slides {:.2f} m, rubber {:.2f} m", p.at(ice).z, p.at(rubber).z);
                // A hammer: a light handle and a heavy head below one body lands head first
                const EntityId hammer = p.scene.createEntity("Hammer"), handle = p.box({ 0, 0, 0 }, { 0.03f, 0.5f, 0.03f }, 0.0f), head = p.box({ 0, 0.5, 0 }, { 0.2f, 0.1f, 0.1f }, 0.0f);
                p.at(hammer) = { -10, 3, 0 };
                p.scene.registry().emplace<RigidBodyComponent>(hammer).mass = 0.0f;
                for (const EntityId e : { handle, head }) p.scene.setParent(e, hammer, false);
                p.collider(handle).material = "Wood";
                p.collider(head).material = "Metal";
                p.run(kStep);
                const World& w = *p.scene.physicsWorld();
                for (const Body& x : w.bodies)
                    if (x.entity == hammer && (std::abs(x.middle.y - 0.49f) > 0.03f || std::abs(x.mass - (0.0036f * 650.0f + 0.016f * 7800.0f)) > 5.0f)) wrong = std::format("the hammer weighs {:.2f} kg, its middle is at {:.3f}", x.mass, x.middle.y);
                // Wind lifts, and what is outside stays
                const EntityId zone = p.box({ 20, 5, 0 }, { 2, 5, 2 }, 0.0f), leaf = p.box({ 20, 0.1, 0 }, { 0.1f, 0.1f, 0.1f }, 1.0f), stone = p.box({ 25, 0.1, 0 }, { 0.1f, 0.1f, 0.1f }, 1.0f);
                p.collider(zone).isTrigger = true;
                p.scene.registry().emplace<ForceZoneComponent>(zone).strength = 15.0f;
                p.run(1.5f);
                if (p.at(leaf).y < 2.0 || p.at(stone).y > 0.12) wrong = std::format("wind lifts to {:.2f} and outside to {:.2f}", p.at(leaf).y, p.at(stone).y);
                // An explosion throws what it sees
                const EntityId near_ = p.box({ -20, 0.25, 2 }, { 0.25f, 0.25f, 0.25f }, 5.0f), hidden = p.box({ -20, 0.25, -4 }, { 0.25f, 0.25f, 0.25f }, 5.0f);
                (void)p.box({ -20, 1, -2 }, { 3, 1, 0.1f }, 0.0f);
                p.run(1.0f);
                p.scene.air().shared = true;  // T26.3
                const u32 count = SimPhysics::explode(p.scene, { -20, 0.3, 0 }, 6.0f, 60.0f);
                if (wrong.empty() && (p.scene.air().blasts.size() != 1 || p.scene.air().blasts[0].radius != 15.0f)) wrong = "an explosion does not reach the air";
                p.run(0.5f);
                if (count != 1 || p.at(near_).z < 3.0 || std::abs(p.at(hidden).z + 4.0) > 0.05) wrong = std::format("the explosion pushes {} and throws to {:.2f}", count, p.at(near_).z);
            }
            {   // They come back out of a file as they went in
                PhysicsRules r;
                r.layers[7] = "Water";
                r.setMeets(7, 2, false);
                r.materials.push_back({ "Mud", 0.9f, 0.0f, 1700.0f });
                PhysicsRules back;
                back.fromJson(r.toJson());
                if (!(back == r) || r.layer("Water") != 7 || !r.find("Mud")) wrong = "layers and materials are not kept";
            }
            setRules(before);
            return wrong;
        }

        std::string questions()
        {
            std::mt19937 rng(11);
            std::uniform_real_distribution<f64> u(-1.0, 1.0);
            Place p(nullptr, false), few(nullptr, false);
            for (u32 i = 0; i < 400; ++i)
            {
                const DVec3 at{ u(rng) * 20, u(rng) * 5, u(rng) * 20 };
                const Vec3 half{ 0.6f + static_cast<f32>(u(rng)) * 0.4f, 0.6f + static_cast<f32>(u(rng)) * 0.4f, 0.6f + static_cast<f32>(u(rng)) * 0.4f };
                const Quat q = Quat::fromAxisAngle(Vec3{ static_cast<f32>(u(rng)), 1.0f, static_cast<f32>(u(rng)) }.normalized(), static_cast<f32>(u(rng)) * 3.0f);
                for (Place* x : { &p, &few })
                {
                    const EntityId e = x->box(at, half, 0.0f);
                    x->scene.transform(e).rotation = q;
                    x->collider(e).shape  = static_cast<ColliderShape>(i % 3);
                    x->collider(e).radius = half.x;
                    x->collider(e).height = 2.0f * half.x + half.y;
                }
            }
            p.physics.step(p.scene, kStep);  // `few` never ran, so it looks at every collider one by one
            u32 hits = 0;
            for (u32 i = 0; i < 2000; ++i)
            {
                const Vec3 from{ static_cast<f32>(u(rng)) * 25, static_cast<f32>(u(rng)) * 6, static_cast<f32>(u(rng)) * 25 }, way{ static_cast<f32>(u(rng)), static_cast<f32>(u(rng)) * 0.3f, static_cast<f32>(u(rng)) };
                RayHit a, b;
                const bool x = SimPhysics::raycast(p.scene, from, way, 30.0f, a), y = SimPhysics::raycast(few.scene, from, way, 30.0f, b);
                if (x != y || (x && std::abs(a.distance - b.distance) > 1e-3f)) return std::format("ray {}: {:.4f} with trees, {:.4f} without", i, x ? a.distance : -1.0f, y ? b.distance : -1.0f);
                hits += x;
                if (i % 8) continue;
                QueryShape q;
                q.shape = static_cast<ColliderShape>(i / 8 % 3);
                q.radius = 0.3f;
                q.halfExtents = { 0.3f, 0.2f, 0.5f };
                RayHit c, d;
                const bool s = SimPhysics::shapecast(p.scene, q, DVec3(from), way, 10.0f, c), t = SimPhysics::shapecast(few.scene, q, DVec3(from), way, 10.0f, d);
                if (s != t || (s && std::abs(c.distance - d.distance) > 0.01f)) return std::format("shape {} on its way: {:.3f} with trees, {:.3f} without", i, c.distance, d.distance);
                std::vector<EntityId> in[2];
                SimPhysics::overlap(p.scene, q, DVec3(from), in[0]);
                SimPhysics::overlap(few.scene, q, DVec3(from), in[1]);
                if (in[0].size() != in[1].size()) return "trees change what is inside a shape";
                if (s)  // where it stops it touches, and a little before it does not
                {
                    std::vector<EntityId> at, short_;
                    q.radius += 0.004f; q.halfExtents += Vec3(0.004f); q.height += 0.008f;
                    SimPhysics::overlap(p.scene, q, DVec3(from) + DVec3(way.normalized() * c.distance), at);
                    if (std::find(at.begin(), at.end(), c.entity) == at.end()) return std::format("shape {} stops {:.3f} away from what it hits", i, c.distance);
                }
            }
            return hits > 300 ? std::string{} : std::format("only {} rays hit", hits);
        }

        std::string pile(JobSystem& jobs)
        {
            // 2,000 boxes, balls, capsules and hulls fall onto a heap, with and without threads: the same place to the last bit.
            constexpr u32 kCount = 2000;
            std::vector<DVec3> end[2];
            f64 worst = 0.0, mean = 0.0, asleepCost = 0.0;
            u32 points = 0, awake = 0, lost = 0;
            f32 deepest = 0.0f;
            for (u32 run = 0; run < 2; ++run)
            {
                Place p(run ? nullptr : &jobs);
                const u64 rock = p.mesh({ { -0.4f, -0.3f, -0.4f }, { 0.4f, -0.3f, -0.3f }, { 0.3f, -0.35f, 0.4f }, { -0.35f, -0.3f, 0.3f }, { 0.2f, 0.3f, 0.1f }, { -0.2f, 0.35f, -0.1f }, { 0.0f, 0.1f, 0.5f } }, { 0, 1, 2 });
                std::vector<EntityId> all;
                for (u32 i = 0; i < kCount; ++i)
                {
                    const EntityId e = p.box({ 1.1 * (i % 10) - 5.0 + 0.07 * (i % 7), 0.6 + 1.05 * (i / 100), 1.1 * (i / 10 % 10) - 5.0 + 0.05 * (i % 5) }, { 0.4f, 0.3f, 0.45f }, 10.0f);
                    ColliderComponent& c = p.collider(e);
                    c.shape  = static_cast<ColliderShape>(i % 4);
                    c.radius = 0.35f;
                    c.height = 1.1f;
                    c.mesh.id = rock;
                    all.push_back(e);
                }
                const u32 frames = run ? 90 : 900;
                for (u32 i = 0; i < frames; ++i)
                {
                    p.physics.step(p.scene, kStep);
                    if (run) { if (i == 89) for (const EntityId e : all) end[1].push_back(p.at(e)); continue; }
                    if (i == 89) for (const EntityId e : all) end[0].push_back(p.at(e));
                    const f64 ms = p.physics.stats().milliseconds;
                    if (i >= 60 && i < 180) { mean += ms / 120.0; worst = (std::max)(worst, ms); points = (std::max)(points, p.physics.stats().contacts); }
                    if (i >= frames - 20) asleepCost += ms / 20.0;
                }
                if (run) break;
                awake = p.physics.stats().activeBodies;
                for (const EntityId e : all) lost += !(p.at(e).y > -0.1);
                const World& w = *p.scene.physicsWorld();
                for (u32 i = 0; i < w.slots.size(); ++i)
                    if (const Slot& a = w.slots[i]; a.entity) w.around(a.shape.bounds, [&](u32 k) { if (k <= i) return; Manifold m[kMostManifolds]; const u32 n = collide(a.shape, w.slots[k].shape, 0.0f, m); for (u32 q = 0; q < n; ++q) for (u32 g = 0; g < m[q].count; ++g) deepest = (std::max)(deepest, -m[q].gaps[g]); });
            }
            for (u32 i = 0; i < end[0].size(); ++i) if (!(end[0][i] == end[1][i])) return std::format("threads change the result of body {}", i);
            ACH_LOG_INFO("Physics", "2,000 bodies in a heap: {:.2f} ms a step on average, {:.2f} ms at most with {} contact points; {} awake after 15 s, then {:.2f} ms; deepest in each other {:.1f} mm", mean, worst, points, awake, asleepCost, deepest * 1000.0f);
            if (lost) return std::format("{} of 2,000 bodies fell through the floor", lost);
            if (deepest > 0.06f) return std::format("bodies of the heap are {:.3f} m in each other", deepest);
            if (awake > 100) return std::format("{} bodies of the heap do not come to rest", awake);
            return {};
        }

        // ---- T25.2 ----
        struct Car { EntityId body{}, wheels[4]{}; };
        Car car(Place& p, const DVec3& at)
        {
            Car c;
            c.body = p.box(at + DVec3{ 0, 0.62, 0 }, { 0.88f, 0.3f, 2.1f }, 1300.0f, "Car");
            VehicleComponent& v = p.scene.registry().emplace<VehicleComponent>(c.body);
            v.torque = 340.0f;
            p.body(c.body).massOffset = { 0, -0.15f, 0.1f };
            p.body(c.body).linearDamping = 0.0f;
            p.body(c.body).friction = 0.3f;
            for (u32 i = 0; i < 4; ++i)
            {
                c.wheels[i] = p.scene.createEntity("Wheel", c.body);
                p.scene.transform(c.wheels[i]).position = { i & 1 ? 0.78 : -0.78, 0.34 - 0.62, i < 2 ? 1.35 : -1.35 };
                WheelComponent& w = p.scene.registry().emplace<WheelComponent>(c.wheels[i]);
                w.steerDegrees    = i < 2 ? 35.0f : 0.0f;
                w.power           = i < 2 ? 0.0f : 0.5f;
                w.handBrakeTorque = i < 2 ? 0.0f : 3000.0f;
            }
            return c;
        }
        std::string driving()
        {
            {   // Stands where it was put, each wheel with its share, and goes to sleep
                Place p;
                const Car c = car(p, {});
                p.run(4.0f);
                f32 load = 0.0f;
                for (const EntityId e : c.wheels) load += p.scene.registry().get<WheelComponent>(e).load;
                const f32 up = p.scene.transform(c.body).rotation.rotate({ 0, 1, 0 }).y;
                if (std::abs(p.at(c.body).y - 0.62) > 0.02 || up < 0.9999f || std::abs(p.at(c.body).x) + std::abs(p.at(c.body).z) > 0.02) return std::format("a car that stands lies at {:.3f} {:.3f} {:.3f}, {:.4f} upright", p.at(c.body).x, p.at(c.body).y, p.at(c.body).z, up);
                if (!p.body(c.body).sleeping || std::abs(load / (1300.0f * 9.81f) - 1.0f) > 0.03f) return std::format("the wheels carry {:.0f} N{}", load, p.body(c.body).sleeping ? "" : ", and it does not rest");
            }
            f32 far_[3]{};
            u32 n = 0;
            for (const f32 fps : { 60.0f, 30.0f, 144.0f })
            {   // Off, through the gears, to a stop
                Place p;
                p.collider(p.ground).halfExtents = { 100, 0.5f, 4000 };
                const Car c = car(p, {});
                VehicleComponent& v = p.scene.registry().get<VehicleComponent>(c.body);
                p.run(1.0f, 1.0f / fps);
                v.throttle = 1.0f;
                f32 hundred = 0.0f;
                i32 most = 0;
                for (u32 i = 0; i < static_cast<u32>(fps * 40.0f); ++i)
                {
                    p.physics.step(p.scene, 1.0f / fps);
                    if (hundred == 0.0f && v.speed > 27.78f) hundred = static_cast<f32>(i) / fps;
                    most = (std::max)(most, v.gear);
                }
                const f32 top = v.speed;
                far_[n++] = static_cast<f32>(p.at(c.body).z);
                while (v.speed > 27.78f) { v.throttle = 0.0f; v.brake = 0.5f; p.physics.step(p.scene, 1.0f / fps); }
                const DVec3 begin = p.at(c.body);
                const Vec3 heads = p.body(c.body).linearVelocity.normalized();
                v.brake = 1.0f;
                for (u32 i = 0; i < 600 && std::abs(v.speed) > 0.05f; ++i) p.physics.step(p.scene, 1.0f / fps);
                const Vec3 went = (p.at(c.body) - begin).toFloat();
                const f32 way = went.length(), off = went.x * heads.z - went.z * heads.x;
                ACH_LOG_INFO("Physics", "Car at {} fps: 0-100 km/h in {:.1f} s, {:.0f} km/h after 40 s in gear {}, 100-0 in {:.1f} m, {:.2f} m off line", fps, hundred, top * 3.6f, most, way, off);
                if (hundred < 4.0f || hundred > 13.0f || top < 45.0f || most != 5) return std::format("0-100 km/h in {:.1f} s, {:.0f} km/h, gear {}", hundred, top * 3.6f, most);
                if (way < 30.0f || way > 55.0f || std::abs(off) > 1.0f) return std::format("it stops within {:.1f} m, {:.2f} m off its line", way, off);
                p.run(1.0f, 1.0f / fps);
                v.brake = 0.0f;
                v.throttle = -0.6f;
                p.run(4.0f, 1.0f / fps);
                if (v.speed > -3.0f || v.gear != -1) return std::format("backwards it drives {:.1f} m/s", v.speed);
            }
            if ((std::max)(std::abs(far_[1] / far_[0] - 1.0f), std::abs(far_[2] / far_[0] - 1.0f)) > 0.03f) return std::format("after 40 s it is at {:.0f}, {:.0f} and {:.0f} m, by the frame rate", far_[0], far_[1], far_[2]);
            for (const f32 side : { 1.0f, -1.0f })
            {   // Round a curve: to the right side, as fast as tyres hold, on its wheels; then with the hand brake: the tail comes round
                Place p;
                const Car c = car(p, {});
                VehicleComponent& v = p.scene.registry().get<VehicleComponent>(c.body);
                p.body(c.body).linearVelocity = { 0, 0, 16 };
                for (const EntityId e : c.wheels) p.scene.registry().get<WheelComponent>(e).spin = 16.0f / 0.34f;
                v.steer = side;
                v.throttle = 0.4f;
                p.run(2.0f);
                const f32 turn = p.body(c.body).angularVelocity.y, speed = v.speed, g = std::abs(turn) * speed / 9.81f, up = p.scene.transform(c.body).rotation.rotate({ 0, 1, 0 }).y;
                ACH_LOG_INFO("Physics", "Car in a curve: {:.1f} m/s, {:.0f} degrees/s, {:.2f} g, {:.1f} degrees of roll", speed, turn * kRadToDeg, g, std::acos((std::min)(up, 1.0f)) * kRadToDeg);
                if (turn * side < 0.2f || g < 0.6f || g > 1.25f || up < 0.98f) return std::format("in a curve it turns {:.2f} rad/s at {:.1f} m/s, {:.2f} upright", turn, speed, up);
                v.throttle = 0.0f;
                v.handBrake = 1.0f;
                p.run(0.8f);
                const Vec3 ahead = p.scene.transform(c.body).rotation.rotate({ 0, 0, 1 }), way = p.body(c.body).linearVelocity.normalized();
                if (Vec3::dot(ahead, way) > 0.93f) return "with the hand brake the tail does not come round";
            }
            {   // Parked on a slope of 15 degrees; over a kerb; from a ramp
                Place p(nullptr, false);
                const EntityId hill = p.box({ 0, 0, 0 }, { 50, 0.5f, 50 }, 0.0f);
                const Quat tilt = Quat::fromEulerDegrees({ 15.0f, 0, 0 });
                p.scene.transform(hill).rotation = tilt;
                const Car c = car(p, {});
                p.at(c.body) = DVec3(tilt.rotate({ 0, 0.5f + 0.62f, 0 }));
                p.scene.transform(c.body).rotation = tilt;
                p.run(1.0f);
                const DVec3 from = p.at(c.body);
                p.run(6.0f);
                if (const f64 crept = (p.at(c.body) - from).length(); crept > 0.05) return std::format("parked on a slope it creeps {:.2f} m", crept);
            }
            {
                Place p;
                (void)p.box({ 0, 0.05, 12 }, { 5, 0.07f, 3 }, 0.0f);
                const Car c = car(p, {});
                p.at(c.body).y = 1.8;
                VehicleComponent& v = p.scene.registry().get<VehicleComponent>(c.body);
                p.run(2.0f);
                v.throttle = 0.5f;
                f64 high = 0.0;
                for (u32 i = 0; i < 240; ++i) { p.physics.step(p.scene, kStep); high = (std::max)(high, p.at(c.body).y); }
                const f32 up = p.scene.transform(c.body).rotation.rotate({ 0, 1, 0 }).y;
                if (p.at(c.body).z < 20.0 || high > 1.1 || up < 0.99f) return std::format("over a kerb: at {:.1f} m, {:.2f} m high, {:.3f} upright", p.at(c.body).z, high, up);
            }
            return {};
        }

        std::string swimming()
        {
            if (std::string w = checkWater(); !w.empty()) return w;
            const auto lake = [](Place& p, f32 depth = 6.0f) {
                const EntityId e = p.scene.createEntity("Lake");
                LakeComponent& l = p.scene.registry().emplace<LakeComponent>(e);
                l.radius = 200.0f; l.level = 0.0f; l.depth = depth;
                p.at(p.ground).y = -depth - 0.5;
                p.scene.updateTransforms();
            };
            {   // By weight: half in, a tenth in, to the ground; a cork stays calm; long things lie flat
                Place p;
                lake(p);
                const EntityId half = p.box({ 0, 2, 0 }, { 0.5f, 0.5f, 0.5f }, 500.0f), light = p.box({ 5, 0.2, 0 }, { 0.5f, 0.5f, 0.5f }, 1.0f), iron = p.ball({ 10, 1, 0 }, 0.3f, 880.0f), log = p.box({ 20, 1, 0 }, { 0.2f, 1.5f, 0.2f }, 250.0f), ball = p.ball({ 30, 1, 0 }, 0.5f, 262.0f);
                p.scene.transform(log).rotation = Quat::fromEulerDegrees({ 4.0f, 0, 3.0f });
                f32 fast = 0.0f;
                for (u32 i = 0; i < 900; ++i) { p.scene.tick(kStep); p.physics.step(p.scene, kStep); if (i > 300) fast = (std::max)(fast, p.body(light).linearVelocity.length()); }
                const f32 lies = std::abs(p.scene.transform(log).rotation.rotate({ 0, 1, 0 }).y);
                if (std::abs(p.at(half).y) > 0.06 || std::abs(p.at(light).y - 0.5) > 0.06 || std::abs(p.at(ball).y) > 0.06) return std::format("in water a crate lies at {:.2f}, a cork at {:.2f}, a ball at {:.2f}", p.at(half).y, p.at(light).y, p.at(ball).y);
                if (p.at(iron).y > -5.6 || lies > 0.25f || fast > 0.3f) return std::format("iron at {:.2f}, a log {:.2f} upright, a cork with {:.2f} m/s", p.at(iron).y, lies, fast);
                if (!p.body(half).sleeping) return "a crate in calm water does not rest";
            }
            {   // On the sea: goes up and down with it, stays there
                Place p;
                p.at(p.ground).y = -40;
                p.scene.registry().emplace<OceanComponent>(p.scene.createEntity("Sea")).wind = 12.0f;
                const EntityId buoy = p.box({ 3, 0, 4 }, { 0.6f, 0.4f, 0.6f }, 400.0f);
                f64 off = 0.0, low = 1e9, high = -1e9;
                for (u32 i = 0; i < 1800; ++i)
                {
                    p.scene.tick(kStep);
                    p.physics.step(p.scene, kStep);
                    if (i < 200) continue;
                    off = (std::max)(off, std::abs(p.at(buoy).y - p.scene.physicsWorld()->water.sample(p.at(buoy)).level));
                    low = (std::min)(low, p.at(buoy).y); high = (std::max)(high, p.at(buoy).y);
                }
                const f64 drift = std::hypot(p.at(buoy).x - 3, p.at(buoy).z - 4);
                ACH_LOG_INFO("Physics", "Buoy: {:.2f} m up and down, {:.2f} m off the surface at most, {:.1f} m away after 30 s", high - low, off, drift);
                if (off > 0.6 || high - low < 0.3 || drift > 30.0) return std::format("a buoy goes {:.2f} m up and down, {:.2f} m off the surface, {:.1f} m away", high - low, off, drift);
            }
            {   // A boat: a motor in the water and a rudder
                for (const f32 side : { 0.0f, 1.0f, -1.0f })
                {
                    Place p;
                    lake(p);
                    const EntityId boat = p.box({ 0, 0, -150 }, { 1.0f, 0.5f, 3.0f }, 1500.0f, "Boat");
                    p.body(boat).massOffset = { 0, -0.3f, 0 };
                    p.body(boat).waterDrag = 0.35f;
                    VehicleComponent& v = p.scene.registry().emplace<VehicleComponent>(boat);
                    const EntityId motor = p.scene.createEntity("Motor", boat), rudder = p.scene.createEntity("Rudder", boat);
                    p.scene.transform(motor).position = { 0, -0.5, -3 };
                    p.scene.transform(rudder).position = { 0, -0.6, -3.1 };
                    p.scene.transform(rudder).rotation = Quat::fromAxisAngle({ 0, 0, 1 }, -kPi * 0.5f);  // lifts to the right
                    ThrusterComponent& t = p.scene.registry().emplace<ThrusterComponent>(motor);
                    t.force = 6000.0f; t.medium = 2;
                    WingComponent& w = p.scene.registry().emplace<WingComponent>(rudder);
                    w.span = 0.7f; w.chord = 0.4f; w.control = Lever::Steer; w.controlDegrees = -25.0f;
                    v.throttle = 1.0f;
                    for (u32 i = 0; i < 600; ++i) { p.scene.tick(kStep); if (i == 300) v.steer = side; p.physics.step(p.scene, kStep); }
                    const f32 up = p.scene.transform(boat).rotation.rotate({ 0, 1, 0 }).y, turn = p.body(boat).angularVelocity.y;
                    ACH_LOG_INFO("Physics", "Boat, rudder {}: {:.1f} m/s, {:.1f} degrees/s, {:.3f} upright", side, v.speed, turn * kRadToDeg, up);
                    if (v.speed < 3.0f || up < 0.9f || !v.wet || (side != 0.0f ? turn * side < 0.08f : std::abs(turn) > 0.02f)) return std::format("a boat goes {:.1f} m/s and turns {:.2f} rad/s with the rudder at {}, {:.2f} upright", v.speed, turn, side, up);
                }
            }
            {   // Somebody walks into the lake and swims
                Place p;
                lake(p);
                const EntityId e = p.scene.createEntity("Swimmer");
                CharacterControllerComponent& cc = p.scene.registry().emplace<CharacterControllerComponent>(e);
                cc.enablePlayerInput = false;
                p.at(e) = { 0, 1, 0 };
                cc.aiMove = { 4, 0, 0 };
                for (u32 i = 0; i < 480; ++i) { p.scene.tick(kStep); p.physics.step(p.scene, kStep); }
                if (!cc.swimming || std::abs(p.at(e).y + 0.72 * cc.height) > 0.1 || std::abs(cc.velocity.x - 2.0f) > 0.1f) return std::format("a swimmer is at {:.2f} with {:.2f} m/s{}", p.at(e).y, cc.velocity.x, cc.swimming ? "" : " and walks");
            }
            return {};
        }

        std::string flying()
        {
            // A glider of 300 kg with 12 m of wings: it finds its speed and its angle by itself, and the levers do what they say.
            f32 roll[2]{}, pitch[2]{};
            for (u32 test = 0; test < 5; ++test)
            {
                Place p;
                p.at(p.ground).y = -2000;
                const EntityId hull = p.box({ 0, 0, 0 }, { 0.35f, 0.4f, 3.0f }, 300.0f, "Glider");
                VehicleComponent& v = p.scene.registry().emplace<VehicleComponent>(hull);
                v.airDrag = 0.12f;
                p.body(hull).linearDamping = 0.0f;
                p.body(hull).massOffset = { 0, 0, 0.35f };
                p.body(hull).linearVelocity = { 0, 0, 24 };
                const auto wing = [&](const Vec3& at, const Quat& turn, f32 span, f32 chord, f32 camber, Lever lever, f32 degrees) {
                    const EntityId e = p.scene.createEntity("Wing", hull);
                    p.scene.transform(e).position = DVec3(at);
                    p.scene.transform(e).rotation = turn;
                    WingComponent& w = p.scene.registry().emplace<WingComponent>(e);
                    w.span = span; w.chord = chord; w.camber = camber; w.control = lever; w.controlDegrees = degrees; w.drag = 0.008f;
                };
                const Quat up = Quat::fromAxisAngle({ 0, 0, 1 }, kPi * 0.5f);
                wing({ -3, 0.4f, 0 }, Quat::fromAxisAngle({ 0, 0, 1 }, -0.08f), 6, 0.9f, 4.0f, Lever::Roll, 6.0f);
                wing({ 3, 0.4f, 0 }, Quat::fromAxisAngle({ 0, 0, 1 }, 0.08f), 6, 0.9f, 4.0f, Lever::Roll, -6.0f);
                wing({ 0, 0.4f, -3.6f }, {}, 2.4f, 0.6f, -1.5f, Lever::Pitch, -10.0f);
                wing({ 0, 0.8f, -3.6f }, up, 1.4f, 0.8f, 0.0f, Lever::Steer, 20.0f);
                const auto forward = [&] { return p.scene.transform(hull).rotation.rotate({ 0, 0, 1 }); };
                if (test == 0)
                {
                    p.run(20.0f);
                    const DVec3 a = p.at(hull);
                    p.run(40.0f);
                    const DVec3 d = p.at(hull) - a;
                    const f64 far_ = std::hypot(d.x, d.z);
                    const f32 upright = p.scene.transform(hull).rotation.rotate({ 0, 1, 0 }).y;
                    ACH_LOG_INFO("Physics", "Glider: {:.1f} m/s, sinks {:.2f} m/s, 1:{:.0f}, {:.3f} upright", far_ / 40.0, -d.y / 40.0, far_ / (std::max)(-d.y, 1.0), upright);
                    if (upright < 0.95f || -d.y < 10.0 || far_ / -d.y < 10.0 || far_ / -d.y > 45.0) return std::format("a glider goes {:.0f} m far and {:.0f} m down in 40 s, {:.2f} upright", far_, -d.y, upright);
                    continue;
                }
                p.run(8.0f);
                const f32 before = forward().y;
                (test < 3 ? v.roll : v.pitch) = test & 1 ? 0.5f : -0.5f;
                p.run(1.0f);
                if (test < 3) roll[test - 1] = p.scene.transform(hull).rotation.rotate({ 1, 0, 0 }).y;
                else pitch[test - 3] = forward().y - before;
            }
            if (roll[0] > -0.1f || roll[1] < 0.1f || pitch[0] < 0.05f || pitch[1] > -0.05f) return std::format("levers of a glider: roll {:.2f} {:.2f}, pitch {:.2f} {:.2f}", roll[0], roll[1], pitch[0], pitch[1]);
            return {};
        }

        std::string rates()
        {
            // The same fall and the same stack at 30, 60, 144 and 240 frames a second
            for (const f32 fps : { 30.0f, 60.0f, 144.0f, 240.0f })
            {
                Place p;
                EntityId tower[8];
                for (u32 i = 0; i < 8; ++i) tower[i] = p.box({ 0, 0.5 + i, 0 }, { 0.5f, 0.5f, 0.5f }, 10.0f);
                const EntityId ball = p.ball({ 5, 5, 0 }, 0.25f, 1.0f);
                p.body(ball).restitution = 0.6f;
                f64 top = 0.0;
                bool down = false;
                for (u32 i = 0; i < static_cast<u32>(fps * 3.0f); ++i)
                {
                    p.physics.step(p.scene, 1.0f / fps);
                    down |= p.body(ball).linearVelocity.y > 0.5f;
                    if (down) top = (std::max)(top, p.at(ball).y);
                }
                if (std::abs(top - (0.25 + 4.75 * 0.36)) > 0.2) return std::format("at {} fps a ball springs up to {:.2f} m, not {:.2f} m", fps, top, 0.25 + 4.75 * 0.36);
                if (std::abs(p.at(tower[7]).y - 7.5) > 0.03 || std::abs(p.at(tower[7]).x) > 0.02) return std::format("at {} fps the tower ends at {:.3f}, {:.3f}", fps, p.at(tower[7]).x, p.at(tower[7]).y);
            }
            return {};
        }

        std::string walking()
        {
            for (const f32 steep : { 5.0f, 20.0f, 40.0f })  // stands still on a slope, walks down and up without leaving it
            {
                Scene s;
                SimPhysics p;
                const auto f = s.createEntity("Slope"), e = s.createEntity("Walker");
                s.registry().emplace<ColliderComponent>(f).halfExtents = { 10.0f, 1.0f, 60.0f };
                s.transform(f).rotation = Quat::fromEulerDegrees({ steep, 0, 0 });
                s.transform(f).position = { 0, 60, 0 };
                auto& c = s.registry().emplace<CharacterControllerComponent>(e);
                c.enablePlayerInput = false;
                const f32 rise = std::tan(steep * kDegToRad), clear = 1.0f / std::cos(steep * kDegToRad) + c.radius * (1.0f / std::cos(steep * kDegToRad) - 1.0f);
                s.transform(e).position = { 0, 60.0 + clear, 0 };
                for (u32 i = 0; i < 300; ++i) p.step(s, 1.0f / 60.0f);
                if (const f32 away = std::abs(static_cast<f32>(s.transform(e).position.z)); away > 1e-3f || !c.grounded) return std::format("one that stands on {} degrees slides {:.3f} m in 5 s", steep, away);
                f32 off = 0.0f;
                u32 air = 0;
                for (u32 i = 0; i < 360; ++i)
                {
                    c.aiMove = { 0, 0, i < 180 ? 4.0f : -4.0f };
                    p.step(s, 1.0f / 60.0f);
                    const DVec3 at = s.transform(e).position;
                    off = (std::max)(off, std::abs(static_cast<f32>(at.y - (60.0 + clear - rise * at.z))));
                    air += !c.grounded;
                }
                if (off > 0.01f || air > 0) return std::format("walking on {} degrees it is {:.3f} m off the ground, {} frames in the air", steep, off, air);
            }
            // A character on triangles: up a ramp and stairs, not up a wall
            Place p(nullptr, true);
            const u64 stairs = p.mesh({ { -1, 0, 2 }, { 1, 0, 2 }, { -1, 0.3f, 2 }, { 1, 0.3f, 2 }, { -1, 0.3f, 3 }, { 1, 0.3f, 3 }, { -1, 0.6f, 3 }, { 1, 0.6f, 3 }, { -1, 0.6f, 6 }, { 1, 0.6f, 6 }, { -1, 3, 6 }, { 1, 3, 6 } },
                                      { 0, 2, 1, 1, 2, 3, 2, 4, 3, 3, 4, 5, 4, 6, 5, 5, 6, 7, 6, 8, 7, 7, 8, 9, 8, 10, 9, 9, 10, 11 });
            const EntityId s = p.box({}, { 1, 1, 1 }, 0.0f);
            p.collider(s).shape = ColliderShape::Mesh;
            p.collider(s).mesh.id = stairs;
            const EntityId man = p.scene.createEntity("Man");
            auto& cc = p.scene.registry().emplace<CharacterControllerComponent>(man);
            cc.enablePlayerInput = false;
            cc.aiMove = { 0, 0, 3 };
            p.run(1.4f);
            const DVec3 half = p.at(man);
            p.run(2.0f);
            const DVec3 e = p.at(man);
            if (std::abs(e.y - 0.6) > 0.02 || std::abs(e.z - 5.6) > 0.05) return std::format("on stairs of triangles a character gets to {:.2f}, {:.2f} (halfway {:.2f}, {:.2f})", e.y, e.z, half.y, half.z);
            return {};
        }

        // T25.7: a level of tiles seen from the side
        std::string flatWorlds()
        {
            SpriteSheet sheet;
            sheet.frameWidth = sheet.frameHeight = 16;
            sheet.pixelsPerMetre = 16.0f;
            sheet.tiles = { { 0, TileShape::Full, {} }, { 1, TileShape::Platform, {} }, { 2, TileShape::SlopeUp, {} } };
            TileGrid grid;
            for (i32 x = -5; x < 40; ++x) grid.set(x, -1, 1);
            for (i32 x = 0; x < 6; ++x) grid.set(x, 1, 2);  // its top is at 2 m
            grid.set(20, 0, 3);
            for (i32 x = 21; x < 40; ++x) grid.set(x, 0, 1);
            Place p(nullptr, false);
            const u64 id = p.mesh({}, {});
            content::MeshData data = tileCollision(grid, sheet, 1.0f);
            p.meshes[id]->cpuVertices = data.vertices;
            p.meshes[id]->cpuIndices.assign(data.indices.begin(), data.indices.end());
            const EntityId level = p.box({}, { 1, 1, 1 }, 0.0f);
            p.collider(level).shape = ColliderShape::Mesh;
            p.collider(level).mesh.id = id;

            const EntityId man = p.scene.createEntity("Man");
            auto& cc = p.scene.registry().emplace<CharacterControllerComponent>(man);
            cc.enablePlayerInput = false;
            cc.plane = MotionPlane::AcrossX;
            cc.radius = 0.3f; cc.height = 1.6f;
            cc.jumpSpeed = 10.0f; cc.gravity = -20.0f;
            p.at(man) = { -4, 0.01, 0 };
            cc.aiMove = { 4.0f, 0, 1.0f };
            f64 off = 0.0, deep = 0.0, before = p.at(man).x;
            u32 stuck = 0;
            for (i32 i = 0; i < 240; ++i)
            {
                p.run(kStep);
                const DVec3 at = p.at(man);
                if (i > 30) { off = (std::max)(off, std::abs(at.y)); stuck += at.x - before < 0.05; }
                deep = (std::max)(deep, std::abs(at.z));
                before = at.x;
            }
            if (deep > 0.0) return std::format("on tiles a character leaves its plane by {:.4f} m", deep);
            if (off > 0.01 || stuck) return std::format("on flat tiles a character is {:.3f} m off, {} frames held", off, stuck);
            p.run(4.0f);
            if (std::abs(p.at(man).y - 1.0) > 0.02 || p.at(man).x < 22.0) return std::format("a slope of tiles is not climbed: {:.2f}, {:.2f}", p.at(man).x, p.at(man).y);
            // Up through a platform, on it, down through it
            p.at(man) = { 3, 0.0, 0 };
            cc.aiMove = {};
            cc.velocity = {};
            p.run(0.3f);
            cc.aiJump = true;
            f64 high = 0.0;
            for (i32 i = 0; i < 120; ++i) { p.run(kStep); high = (std::max)(high, p.at(man).y); }
            if (std::abs(p.at(man).y - 2.0) > 0.02 || high < 2.2 || !cc.grounded || !cc.onPlatform) return std::format("a jump through a platform reached {:.2f} m and ended at {:.2f}", high, p.at(man).y);
            cc.through = 0.25f;
            p.run(1.0f);
            if (std::abs(p.at(man).y) > 0.02) return std::format("down through a platform it ends at {:.2f}", p.at(man).y);
            // Bodies
            const EntityId ball = p.ball({ 2.3, 3.5, 0 }, 0.3f, 2.0f), thrown = p.ball({ 4.5, 0.4, 0 }, 0.3f, 2.0f), crate = p.box({ 10.02, 3.0, 0 }, { 0.4f, 0.4f, 0.4f }, 5.0f);
            for (const EntityId e : { ball, thrown, crate }) p.body(e).plane = MotionPlane::AcrossX;
            p.body(ball).linearVelocity = { 0, 0, 3 };
            p.body(crate).angularVelocity = { 3, 2, 1 };
            p.body(thrown).linearVelocity = { 0, 9.0f, 0 };
            high = 0.0;
            for (i32 i = 0; i < 240; ++i) { p.run(kStep); high = (std::max)(high, p.at(thrown).y); deep = (std::max)({ deep, std::abs(p.at(ball).z), std::abs(p.at(crate).z) }); }
            if (deep > 1e-6) return std::format("a body leaves its plane by {:.4f} m", deep);
            if (std::abs(p.at(ball).y - 2.3) > 0.03) return std::format("a ball lies on a platform at {:.2f} m, not 2.30", p.at(ball).y);
            if (high < 3.0 || std::abs(p.at(thrown).y - 2.3) > 0.03) return std::format("a ball thrown up through a platform reached {:.2f} m and lies at {:.2f}", high, p.at(thrown).y);
            const Vec3 up = p.scene.transform(crate).rotation.rotate({ 0, 0, 1 });
            if (std::abs(up.z) < 0.9999f) return "a crate that moves in a plane turned out of it";
            // A box that holds only from above
            Place q;
            const EntityId shelf = q.box({ 0, 1.5, 0 }, { 2, 0.1f, 2 }, 0.0f), under = q.ball({ 0, 0.4, 0 }, 0.3f, 1.0f), above = q.ball({ 1.2, 3.0, 0 }, 0.3f, 1.0f);
            q.collider(shelf).fromAbove = true;
            q.body(under).linearVelocity = { 0, 9.0f, 0 };
            q.run(4.0f);
            if (std::abs(q.at(under).y - 1.9) > 0.03 || std::abs(q.at(above).y - 1.9) > 0.03) return std::format("on a shelf that holds from above balls lie at {:.2f} and {:.2f}", q.at(under).y, q.at(above).y);
            return {};
        }
    }

    std::string checkPhysics(JobSystem& jobs)
    {
        const auto run = [&](const char* name, auto&& fn) {
            const auto t = std::chrono::steady_clock::now();
            std::string r = fn();
            const f64 ms = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - t).count();
            if (!r.empty()) ACH_LOG_WARN("Physics", "{} ({:.0f} ms): {}", name, ms, r);
            else ACH_LOG_INFO("Physics", "{}: fine ({:.0f} ms)", name, ms);
            return r;
        };
        std::string wrong;
        const auto add = [&](std::string r) { if (!r.empty()) wrong += (wrong.empty() ? "" : "; ") + r; };
        add(run("Shapes", shapes));
        add(run("Joints", joints));
        add(run("Fast things and meshes", fastAndMesh));
        add(run("A pile on a lift", pushedPile));
        add(run("Layers, materials, zones", rulesAndZones));
        add(run("Rays and shapes", questions));
        add(run("Driving", driving));
        add(run("Water, boats, swimming", swimming));
        add(run("Flying", flying));
        add(run("Frame rates", rates));
        add(run("Walking on triangles", walking));
        add(run("Tiles, platforms, one plane", flatWorlds));
        add(run("Heap", [&] { return pile(jobs); }));
        return wrong;
    }
}
