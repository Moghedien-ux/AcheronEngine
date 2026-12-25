#include <Acheron/Anim/AnimSystem.h>
#include <Acheron/Anim/Ragdoll.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/JobSystem.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Physics/SimPhysics.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/CreatureGenerator.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>

// T23.4: self-test. Every fall is watched frame by frame: no joint opens or bends too far, nothing goes through the ground, nothing jumps.

namespace acheron::anim
{
    using namespace world;
    using ecs::EntityId;

    namespace
    {
        struct Actor
        {
            EntityId who{ ecs::kNullEntity }, body{ ecs::kNullEntity };
            std::vector<DVec3> last;            // bones in the world
            f32 fastest{ 0.0f };                // of any bone, m per frame
            i32 quick{ -1 };                    // that bone, and when
            u32 quickAt{ 0 };
            f64 lowest{ 1e9 };                  // of a joint
            i32 low{ -1 };
        };

        struct Stage
        {
            content::AssetDatabase& assets;
            Scene scene;
            physics::SimPhysics physics;
            std::vector<Actor> actors;
            JobSystem* jobs{ nullptr };
            f32 dt{ 1.0f / 60.0f };
            u32 rested{ 0 }, stood{ 0 };
            f32 worstMs{ 0.0f }, sumMs{ 0.0f };
            u32 frames{ 0 };

            Actor& add(const DVec3& at, f32 yaw, bool walk)
            {
                Actor a;
                a.who = spawnCreature(scene, assets, {}, yaw, walk);
                scene.transform(a.who).position = at;
                for (const EntityId c : scene.childrenOf(a.who)) if (scene.name(c) == "Creature Body") a.body = c;
                auto& cc = scene.registry().emplace<CharacterControllerComponent>(a.who);
                cc.enablePlayerInput = false;
                cc.radius = 0.3f; cc.height = 1.5f; cc.yaw = yaw * kDegToRad;
                scene.registry().emplace<RagdollComponent>(a.who);
                actors.push_back(std::move(a));
                return actors.back();
            }
            [[nodiscard]] DVec3 bone(const Actor& a, i32 b) { return scene.transform(a.body).worldPosition + DVec3(scene.transform(a.body).world.transformVector(scene.registry().get<SkinnedMeshComponent>(a.body).boneModelPositions[static_cast<usize>(b)])); }
            RagdollComponent& doll(const Actor& a) { return scene.registry().get<RagdollComponent>(a.who); }
            void step(bool physical = true)
            {
                if (physical) physics.step(scene, dt);
                updateSceneAnimations(scene, assets, dt, true, jobs, true, nullptr);
                scene.updateTransforms();
                for (const RagdollEvent& e : ragdollEvents()) (e.stands ? stood : rested) += 1;
                const f32 ms = lastRagdollStats().lastCpuMs;
                worstMs = (std::max)(worstMs, ms); sumMs += ms; ++frames;
                for (Actor& a : actors)
                {
                    const usize n = scene.registry().get<SkinnedMeshComponent>(a.body).boneModelPositions.size();
                    const bool had = a.last.size() == n;
                    a.last.resize(n);
                    for (usize i = 0; i < n; ++i)
                    {
                        const DVec3 p = bone(a, static_cast<i32>(i));
                        if (had) { const f32 v = static_cast<f32>((p - a.last[i]).length()); if (v > a.fastest) { a.fastest = v; a.quick = static_cast<i32>(i); a.quickAt = frames; } }
                        a.last[i] = p;
                        if (p.y < a.lowest) { a.lowest = p.y; a.low = static_cast<i32>(i); }
                    }
                }
            }
        };

        EntityId box(Scene& scene, const DVec3& at, const Vec3& half, f32 mass = 0.0f, const Vec3& turn = {})
        {
            const EntityId e = scene.createEntity("Box");
            scene.transform(e).position = at;
            scene.transform(e).rotation = Quat::fromEulerDegrees(turn);
            scene.registry().emplace<ColliderComponent>(e).halfExtents = half;
            if (mass > 0.0f) scene.registry().emplace<RigidBodyComponent>(e).mass = mass;
            return e;
        }

        struct Noise { u32 s{ 12345u }; f32 operator()() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return static_cast<f32>(s >> 8) / 16777216.0f; } };

        std::string checkModel(const RagdollModel& m, const content::SkeletonAsset& skel)
        {
            if (m.bodies.size() < 14 || m.bodies.size() > kMostRagdollBodies) return std::format("{} bodies", m.bodies.size());
            if (m.bodies[0].bone != m.limbs.hips) return "the hips are not the first body";
            for (usize i = 1; i < m.bodies.size(); ++i) if (m.bodies[i].parent < 0 || m.bodies[i].parent >= static_cast<i32>(i)) return "a body comes before what it hangs on";
            for (i32 k = 0; k < 2; ++k)
                for (const Limbs::Limb& l : { m.limbs.arms[k], m.limbs.legs[k] })
                    for (const i32 b : { l.upper, l.middle, l.end })
                        if (b < 0 || m.bodyOf[static_cast<usize>(b)] < 0 || m.bodies[static_cast<usize>(m.bodyOf[static_cast<usize>(b)])].bone != b) return "a limb has no body of its own";
            if (m.mass < 30.0f || m.mass > 200.0f) return std::format("it weighs {:.0f} kg", m.mass);
            // A knee bends back, not forward: 60 degrees one way are inside its range, the other way they are not.
            for (i32 k = 0; k < 2; ++k)
            {
                const Limbs::Limb& l = m.limbs.legs[k];
                const RagdollBody& b = m.bodies[static_cast<usize>(m.bodyOf[static_cast<usize>(l.middle)])];
                const Quat upper = rotationOf(skel.bones[static_cast<usize>(l.upper)].inverseBindMatrix.inverse()), lower = rotationOf(skel.bones[static_cast<usize>(l.middle)].inverseBindMatrix.inverse());
                const Vec3 side = Vec3::cross({ 0, 1, 0 }, m.limbs.facing).normalized();
                const auto beyond = [&](f32 deg) {
                    Quat q = b.axes.conjugate() * b.middle.conjugate() * (upper.conjugate() * Quat::fromAxisAngle(side, deg * kDegToRad) * lower) * b.axes;
                    if (q.w < 0.0f) q = { -q.x, -q.y, -q.z, -q.w };
                    const Vec3 v{ q.x, q.y, q.z };
                    const Vec3 r = v.length() > 1e-6f ? v * (2.0f * std::atan2(v.length(), q.w) / v.length()) : Vec3{};
                    f32 most = -1e9f;
                    for (i32 a = 0; a < 3; ++a) most = (std::max)(most, std::abs(r[a]) - b.range[a]);
                    return most * kRadToDeg; };
                if (beyond(60.0f) > 1.0f || beyond(-60.0f) < 15.0f) return std::format("a knee bends {:.0f} deg too far back and {:.0f} deg too far forward", beyond(60.0f), beyond(-60.0f));
            }
            return {};
        }

        // A blow against the shoulder of one that runs: the arm and back go, the feet do not, and it is over without a jump.
        std::string checkStruck(content::AssetDatabase& assets, f32 dt, std::string& said)
        {
            Stage hit{ assets }, twin{ assets };
            for (Stage* s : { &hit, &twin }) { s->dt = dt; s->add({ 3000.0, 0.0, -2000.0 }, 40.0f, true); }
            const RagdollModel* m = ragdollModel(hit.scene, assets, hit.actors[0].who);
            const Vec3 ahead = hit.scene.transform(hit.actors[0].who).rotation.rotate({ 0, 0, 1 });
            const auto both = [&] { for (Stage* s : { &hit, &twin }) { s->scene.registry().get<CharacterControllerComponent>(s->actors[0].who).aiMove = ahead * 2.5f; s->step(); } };
            for (f32 t = 0; t < 0.6f; t += dt) both();
            const auto apart = [&](i32 b) { return (hit.bone(hit.actors[0], b) - twin.bone(twin.actors[0], b)).toFloat(); };
            const i32 shoulder = m->limbs.arms[0].upper, other = m->limbs.arms[1].upper;
            if (apart(shoulder).length() > 1e-4f) return "two of the same do not run alike";
            if (!pushBody(hit.scene, hit.actors[0].who, ahead * -45.0f, hit.bone(hit.actors[0], shoulder) + DVec3(ahead * 0.05f))) return "nobody can be pushed";
            f32 most = 0, across = 0, feet = 0, when = 0, over = -1.0f, jump = 0, before = 0, t = 0;
            for (; t < 3.0f; t += dt)
            {
                both();
                const Vec3 d = apart(shoulder);
                if (-Vec3::dot(d, ahead) > most) { most = -Vec3::dot(d, ahead); when = t; }
                across = (std::max)(across, apart(other).length());
                for (i32 k = 0; k < 2; ++k) feet = (std::max)(feet, apart(m->limbs.legs[k].end).length());
                const bool on = lastRagdollStats().struck > 0;  // of the twin's scene: always 0
                (void)on;
                if (d.length() == 0.0f && t > 0.2f && over < 0.0f) { over = t; jump = before; }
                before = 0;
                for (i32 b = 0; b < static_cast<i32>(hit.actors[0].last.size()); ++b) before = (std::max)(before, apart(b).length());
            }
            said += std::format(" struck at {:.0f} fps: shoulder {:.1f} cm back after {:.2f} s, other {:.1f} cm, over after {:.2f} s;", 1.0f / dt, most * 100.0f, when, across * 100.0f, over);
            if (most < 0.05f || most > 0.45f || when > 0.45f) return std::format("a blow moves the shoulder {:.1f} cm after {:.2f} s", most * 100.0f, when);
            if (feet > 1e-3f) return std::format("a blow against the shoulder moves a foot {:.1f} mm", feet * 1000.0f);
            if (over < 0.0f || jump > 0.012f) return std::format("a blow is over after {:.2f} s with a jump of {:.1f} mm", over, jump * 1000.0f);
            return {};
        }

        std::string watch(Stage& s, f32 joints, f32 bends, f32 deep, f32 fast, const char* what)
        {
            if (joints > 0.03f) return std::format("{}: a joint opens {:.1f} cm", what, joints * 100.0f);
            if (bends > 28.0f * kDegToRad) return std::format("{}: a joint bends {:.0f} degrees too far", what, bends * kRadToDeg);
            if (deep > 0.06f) return std::format("{}: a body is {:.1f} cm inside something", what, deep * 100.0f);
            if (fast > 26.0f) return std::format("{}: a bone moves at {:.0f} m/s", what, fast);
            (void)s;
            return {};
        }

        // One stays on a slope it could only slide down without friction; one loses the block it lies on.
        std::string checkGround(content::AssetDatabase& assets, JobSystem& jobs, ColliderShape made, std::string& said)
        {
            Stage s{ assets };
            s.scene.setMeshes([&assets](u64 id) { return assets.mesh(id); });
            s.jobs = &jobs;
            const f32 steep = 20.0f * kDegToRad;
            (void)box(s.scene, { 0, 0, 0 }, { 10.0f, 1.0f, 12.0f }, 0.0f, { 20.0f, 0, 0 });
            const EntityId block = box(s.scene, { 40, 0.75, 0 }, { 3.0f, 0.75f, 3.0f });
            if (made != ColliderShape::Box)  // T25.1: the same as a hull and as triangles
                s.scene.registry().each<ColliderComponent, TransformComponent>([&](EntityId, ColliderComponent& c, TransformComponent& t) { c.shape = made; c.mesh.id = assets.cube; t.scale = c.halfExtents * 2.0f; });
            s.actors.reserve(2);
            s.add({ 0, 1.0 / std::cos(steep), 0 }, 90.0f, false);
            s.add({ 40, 1.5, 0 }, 0.0f, false);
            for (i32 f = 0; f < 5; ++f) s.step();
            for (const Actor& a : s.actors) if (!fallDown(s.scene, a.who, { 20, 0, 0 })) return "nobody falls on a slope";
            const i32 hips = ragdollModel(s.scene, assets, s.actors[0].who)->limbs.hips;
            DVec3 early{};
            for (i32 f = 0; f < 600; ++f)
            {
                s.step();
                if (f == 150) early = s.bone(s.actors[0], hips);
            }
            const f64 slid = (s.bone(s.actors[0], hips) - early).length(), high = s.bone(s.actors[1], hips).y;
            if (s.rested < 2) return std::format("only {} of 2 come to rest on a slope and a block", s.rested);
            if (slid > 0.5) return std::format("one slides {:.2f} m down a slope of 20 degrees", slid);
            s.scene.destroyEntity(block);
            for (i32 f = 0; f < 90; ++f) s.step();
            const f64 fell = high - s.bone(s.actors[1], hips).y;
            said += std::format(" slope of 20 deg: slides {:.0f} cm; its block taken away: falls {:.2f} m;", slid * 100.0, fell);
            if (fell < 1.3) return std::format("one stays in the air when its block is gone: {:.2f} m", fell);
            return {};
        }

        // Twenty fall at a time: on flat ground, from a ledge, over boxes and steps; then they stand up.
        std::string checkFalls(content::AssetDatabase& assets, JobSystem& jobs, f32 dt, u32 seed, std::string& said)
        {
            Stage s{ assets };
            s.jobs = &jobs;
            s.dt   = dt;
            Noise r;
            r.s = seed;
            const DVec3 home{ -1500.0, 0.0, 700.0 };
            (void)box(s.scene, home + DVec3{ 0, 1.0, 30 }, { 40.0f, 1.0f, 6.0f });  // a ledge of 2 m
            for (i32 i = 0; i < 6; ++i) (void)box(s.scene, home + DVec3{ 0.0, 0.1 * (i + 1), 60.0 + 0.3 * i }, { 40.0f, 0.1f * (i + 1), 0.15f });
            std::vector<EntityId> crates;
            for (i32 i = 0; i < 5; ++i) crates.push_back(box(s.scene, home + DVec3{ i * 5.0, 0.3, -30.9 }, { 0.3f, 0.3f, 0.3f }, 12.0f));
            s.actors.reserve(20);
            for (i32 i = 0; i < 20; ++i)
            {
                const DVec3 at = i < 5 ? DVec3{ i * 5.0, 0, 0 } : i < 10 ? DVec3{ (i - 5) * 5.0, 2.0, 24.6 } : i < 15 ? DVec3{ (i - 10) * 5.0, 0, 59.2 } : DVec3{ (i - 15) * 5.0, 0, -30.0 };
                s.add(home + at, r() * 360.0f, r() < 0.5f);
            }
            for (i32 f = 0; f < 10; ++f) s.step();
            for (i32 i = 0; i < 20; ++i)
            {
                const Vec3 out = i < 5 ? Quat::fromAxisAngle({ 0, 1, 0 }, r() * 6.28f).rotate({ 0, 0, 1 }) : i < 10 ? Vec3{ 0, 0, -1 } : i < 15 ? Vec3{ 0, 0, 1 } : Vec3{ 0, 0, -1 };
                if (!fallDown(s.scene, s.actors[static_cast<usize>(i)].who, out * (40.0f + 110.0f * r()))) return "nobody falls";
            }
            for (Actor& a : s.actors) a.fastest = 0.0f;
            f32 joints = 0, bends = 0, all = 0, allMs = 0;
            u32 busy = 0;
            s.worstMs = 0;
            f32 t = 0;
            for (; t < 14.0f && s.rested < 20; t += dt)
            {
                s.step();
                if (t < 1.0f) { allMs += lastRagdollStats().lastCpuMs; ++busy; }
                for (const Actor& a : s.actors) if (const auto& rt = s.doll(a).runtime.ptr; rt) { const RagdollSim& sim = ragdollSim(*rt); if (sim.count()) { joints = (std::max)(joints, sim.widestJoint()); bends = (std::max)(bends, sim.overbent()); } }
            }
            all = t;
            f32 fast = 0;
            f64 low = 1e9;
            for (const Actor& a : s.actors) { fast = (std::max)(fast, a.fastest / dt); low = (std::min)(low, a.lowest); }
            said += std::format(" 20 fall at {:.0f} fps: all rest after {:.1f} s, joints {:.1f} mm, {:.1f} deg over, fastest bone {:.1f} m/s, {:.3f} ms a frame, worst {:.3f};", 1.0f / dt, all, joints * 1000.0f, bends * kRadToDeg, fast, allMs / static_cast<f32>((std::max)(busy, 1u)), s.worstMs);
            if (s.rested < 20) return std::format("only {} of 20 come to rest", s.rested);
            if (std::string e = watch(s, joints, bends, 0.0f, fast, "falling"); !e.empty()) return e;
            if (low < -0.06) return std::format("a bone is {:.1f} cm below the ground", low * -100.0);
            const RagdollModel* m = ragdollModel(s.scene, assets, s.actors[0].who);
            u32 lies = 0, pushed = 0;
            for (i32 i = 0; i < 5; ++i) lies += s.bone(s.actors[static_cast<usize>(i)], m->limbs.hips).y < 0.35;
            if (lies < 5) return std::format("{} of 5 do not lie down", 5 - lies);
            for (i32 i = 5; i < 10; ++i) if (s.bone(s.actors[static_cast<usize>(i)], m->limbs.hips).y > 1.9) return "one stays in the air beside the ledge";
            for (usize i = 0; i < crates.size(); ++i) pushed += (s.scene.transform(crates[i]).position - (home + DVec3{ static_cast<f64>(i) * 5.0, 0.3, -30.9 })).length() > 0.05;
            if (pushed < 3) return std::format("only {} of 5 crates were pushed", pushed);
            for (const Actor& a : s.actors)
            {
                const DVec3 h = s.bone(a, m->limbs.hips), e = s.scene.transform(a.who).position;
                if (std::abs(h.x - e.x) > 0.25 || std::abs(h.z - e.z) > 0.25 || h.y - e.y < -0.02 || h.y - e.y > 0.9) return std::format("an entity is not where its body lies: {:.2f} {:.2f} {:.2f}", h.x - e.x, h.y - e.y, h.z - e.z);
            }
            // Nothing moves any more, and the poses stay where they are.
            const std::vector<Actor> still = s.actors;
            for (i32 f = 0; f < 30; ++f) s.step();
            for (usize i = 0; i < still.size(); ++i) for (usize b = 0; b < still[i].last.size(); ++b) if ((still[i].last[b] - s.actors[i].last[b]).length() > 2e-3) return std::format("one that rests moves {:.1f} mm", (still[i].last[b] - s.actors[i].last[b]).length() * 1000.0);

            // ---- a saved game: the same body in another scene ----
            {
                Stage again{ assets };
                Actor& a = again.add(s.scene.transform(s.actors[2].who).position, 0.0f, false);
                again.scene.transform(a.who).rotation = s.scene.transform(s.actors[2].who).rotation;
                again.scene.registry().get<RagdollComponent>(a.who).lying = s.doll(s.actors[2]).lying;
                for (i32 f = 0; f < 120; ++f) again.step();
                const f64 off = (again.bone(again.actors[0], m->limbs.head) - s.bone(s.actors[2], m->limbs.head)).length();
                if (!isDown(again.scene, a.who) || off > 0.12) return std::format("one that lay in a saved game is {:.0f} cm away", off * 100.0);
                again.scene.registry().get<RagdollComponent>(a.who).lying = "20 1 nan";
                again.scene.registry().get<RagdollComponent>(a.who).runtime = RagdollRuntimeHandle{};
                again.step();
                if (isDown(again.scene, a.who) || !again.scene.registry().get<RagdollComponent>(a.who).lying.empty()) return "a damaged saved pose was taken";
            }

            // ---- up again ----
            for (Actor& a : s.actors) { a.fastest = 0.0f; a.lowest = 1e9; if (!standUp(s.scene, a.who)) return "one that lies does not stand up"; }
            for (t = 0; t < 4.0f && s.stood < 20; t += dt) s.step();
            if (s.stood < 20) return std::format("only {} of 20 stand up", s.stood);
            f32 quick = 0;
            low = 1e9;
            for (const Actor& a : s.actors) { quick = (std::max)(quick, a.fastest / dt); low = (std::min)(low, a.lowest); }
            for (i32 f = 0; f < 30; ++f) s.step();
            for (const Actor& a : s.actors)
            {
                const DVec3 h = s.bone(a, m->limbs.hips), e = s.scene.transform(a.who).position;
                if (isDown(s.scene, a.who) || h.y - e.y < 0.5) return "one says it stands and does not";
                if (!s.doll(a).lying.empty()) return "one that stands is saved as lying";
            }
            said += std::format(" up again: fastest bone {:.1f} m/s, lowest {:.1f} cm;", quick, low * 100.0);
            if (quick > 9.0f) return std::format("standing up jumps: {:.1f} m/s", quick);
            if (low < -0.06) return std::format("standing up goes {:.1f} cm through the ground", low * -100.0);
            return {};
        }
    }

    std::string checkRagdolls(content::AssetDatabase& assets, JobSystem& jobs)
    {
        const bool was = ragdollsEnabled();
        setRagdollsEnabled(true);
        std::string said, wrong;
        {
            Stage s{ assets };
            const Actor& a = s.add({ 0, 0, 0 }, 0.0f, false);
            const RagdollModel* m = ragdollModel(s.scene, assets, a.who);
            if (!m || m->bodies.empty()) return "the creature has no bodies";
            const content::SkeletonAsset& skel = *assets.skeleton(s.scene.registry().get<SkinnedMeshComponent>(a.body).skeleton.id);
            wrong = checkModel(*m, skel);
            std::string list;
            for (const RagdollBody& b : m->bodies) list += std::format(" {} {:.1f}kg {:.0f}/{:.0f}/{:.0f}", skel.bones[static_cast<usize>(b.bone)].name, b.mass, b.range.x * kRadToDeg, b.range.y * kRadToDeg, b.range.z * kRadToDeg);
            ACH_LOG_INFO("Ragdoll", "T23.4 body: {} parts, {:.0f} kg, {} pairs apart:{}", m->bodies.size(), m->mass, m->apart.size(), list);

            // The rig file keeps joints, and they win.
            content::RigAsset rig;
            rig.name = "check"; rig.skeleton = "selftest://none";
            rig.joints.push_back({ skel.bones[static_cast<usize>(m->limbs.head)].name, { 5.0f, -1.0f, 3.0f } });
            const auto back = content::readRig(content::writeRig(rig));
            if (wrong.empty() && (!back || back->joints.size() != 1 || back->joints[0].range.x != 5.0f || back->joints[0].range.y >= 0.0f)) wrong = "joints do not come back from the rig file";
            if (wrong.empty())
            {
                const content::MeshAsset* mesh = assets.mesh(s.scene.registry().get<MeshRendererComponent>(a.body).mesh.id);
                const RagdollModel own = makeRagdoll(skel, content::bodiesOf(assets, *mesh, s.scene.registry().get<SkinnedMeshComponent>(a.body).skeleton.id, 0.80f), {}, &*back, 50.0f);
                const RagdollBody& head = own.bodies[static_cast<usize>(own.bodyOf[static_cast<usize>(own.limbs.head)])];
                if (std::abs(head.range.x * kRadToDeg - 5.0f) > 0.1f || head.range.y * kRadToDeg < 10.0f || std::abs(own.mass - 50.0f) > 0.1f) wrong = "a joint or the mass set by hand does nothing";
            }
            if (wrong.empty())
            {
                setRagdollsEnabled(false);
                if (pushBody(s.scene, a.who, { 0, 0, 50 }, {}) || fallDown(s.scene, a.who)) wrong = "switched off, bodies still fall";
                setRagdollsEnabled(true);
                s.doll(a).enabled = false;
                if (wrong.empty() && fallDown(s.scene, a.who)) wrong = "a component that is switched off lets it fall";
            }
        }
        for (const f32 fps : { 60.0f, 30.0f, 144.0f }) if (wrong.empty()) wrong = checkStruck(assets, 1.0f / fps, said);
        for (const ColliderShape made : { ColliderShape::Box, ColliderShape::Hull, ColliderShape::Mesh })
            if (wrong.empty()) { wrong = checkGround(assets, jobs, made, said); if (!wrong.empty() && made != ColliderShape::Box) wrong += made == ColliderShape::Hull ? " (a hull)" : " (triangles)"; }
        if (wrong.empty()) wrong = checkFalls(assets, jobs, 1.0f / 60.0f, 77u, said);
        if (wrong.empty()) wrong = checkFalls(assets, jobs, 1.0f / 30.0f, 4242u, said);
        if (wrong.empty()) wrong = checkFalls(assets, jobs, 1.0f / 144.0f, 991u, said);
        std::string more;  // other falls, where getting up once made limbs flip
        if (wrong.empty()) wrong = checkFalls(assets, jobs, 1.0f / 60.0f, 1000u, more);
        if (wrong.empty()) wrong = checkFalls(assets, jobs, 1.0f / 144.0f, 2954u, more);
        if (wrong.empty()) wrong = checkFalls(assets, jobs, 1.0f / 30.0f, 1977u, more);
        ACH_LOG_INFO("Ragdoll", "T23.4:{}", said);
        setRagdollsEnabled(was);
        return wrong;
    }
}
