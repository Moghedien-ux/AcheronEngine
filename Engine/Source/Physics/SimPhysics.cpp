#include "World.h"
#include <Acheron/Core/JobSystem.h>
#include <Acheron/World/Breaking.h>
#include <Acheron/Platform/AppWindow.h>
#include <Acheron/Platform/InputMap.h>
#include <Acheron/World/LargeTerrain.h>
#include <Acheron/World/Terrain.h>
#include <algorithm>
#include <chrono>
#include <cmath>

namespace acheron::physics
{
    using namespace world;

    SimPhysics::SimPhysics() : m_world(std::make_shared<World>()) {}
    SimPhysics::~SimPhysics() { m_world->live = false; }  // the scene may still hold it

    void SimPhysics::reset()
    {
        m_events.clear();
        m_overlaps.clear();
        m_inside.clear();
        m_broken.clear();
        m_stats = {};
        m_world->live = false;
        m_world = std::make_shared<World>();
    }

    void SimPhysics::step(Scene& scene, f32 dt, const platform::InputState* input, const Vec3& cameraForward)
    {
        const auto began = std::chrono::steady_clock::now();
        m_events.clear();
        m_broken.clear();
        m_stats = {};
        const f32 all = std::clamp(dt, 0.0f, 0.1f);
        if (scene.physicsWorld() != m_world) scene.physicsWorld() = m_world;
        World& w = *m_world;
        w.sync(scene, all);
        w.water.update(scene, scene.playTime());  // T25.2
        applyZones(scene, all);
        if (input)  // T25.2: the player at the wheel
            scene.registry().each<VehicleComponent>([&](ecs::EntityId e, VehicleComponent& v) {
                if (!v.player) return;
                const platform::InputState* mine = input;
                if (input->players)  // T25.7: of the one who sits in it
                    scene.registry().each<CharacterControllerComponent>([&](ecs::EntityId who, const CharacterControllerComponent& cc) { if (cc.seated && scene.isAncestor(e, who)) mine = input->of(cc.player); });
                if (!mine) return;
                const Vec2 way = mine->actions().value(*mine, "Move");
                v.throttle  = v.flies ? std::clamp(v.throttle + ((mine->named("Sprint", false) ? 0.7f : 0.0f) - (mine->named("Walk", false) ? 0.7f : 0.0f)) * all, 0.0f, 1.0f) : way.y;
                v.pitch     = -way.y;  // the stick pulled back lifts the nose
                v.steer     = v.roll = way.x;
                v.brake     = 0.0f;
                v.handBrake = mine->named("Jump", false) ? 1.0f : 0.0f;
            });

        // T25.1: a step for every frame, two or more when a frame is longer than 1/48 s. In fixed steps bodies stood still in more than half
        // of the frames at 144 fps, as characters did (T16.2). What a frame costs stays the same: the solver takes small steps of 1/240 s.
        const u32 steps = all > 1e-5f ? (std::max)(static_cast<u32>(std::ceil(all * 60.0f - 0.25f)), 1u) : 0;
        for (u32 i = 0; i < steps; ++i) w.step(scene, all / static_cast<f32>(steps), gravity, m_jobs, m_events, m_broken, m_stats);
        if (steps)
        {
            m_stats.activeBodies /= steps;
            const World::PartCounts parts = w.parts();
            m_stats.wheels = parts.wheels; m_stats.wings = parts.wings; m_stats.floating = parts.floating;
            for (const Body& b : w.bodies) if (b.entity && b.rb) { b.rb->forceAccum = {}; b.rb->torqueAccum = {}; }
        }
        m_stats.substeps    = steps;
        m_stats.colliders   = w.colliders;
        m_stats.rigidBodies = static_cast<u32>(std::count_if(w.bodies.begin(), w.bodies.end(), [](const Body& b) { return static_cast<bool>(b.entity); }));
        m_stats.joints      = w.joints();

        // T16.2: characters move every frame, in steps of 1/60 s at most.
        const u32 n = static_cast<u32>(std::ceil(all * 60.0f - 1e-3f));
        for (u32 i = 0; i < n; ++i) stepCharacters(scene, all / static_cast<f32>(n), input, cameraForward);
        separateCharacters(scene);
        findOverlaps(scene);
        m_stats.milliseconds = std::chrono::duration<f32, std::milli>(std::chrono::steady_clock::now() - began).count();
    }

    // T25.1: wind, pull and whirl in trigger volumes.
    void SimPhysics::applyZones(Scene& scene, f32 dt)
    {
        if (dt <= 0.0f) return;
        World& w = *m_world;
        scene.registry().each<ForceZoneComponent, ColliderComponent>([&](ecs::EntityId e, ForceZoneComponent& z, ColliderComponent& col) {
            if (!z.enabled || !col.isTrigger) return;
            const auto at = std::find_if(w.triggers.begin(), w.triggers.end(), [&](u32 t) { return w.slots[t].entity == e; });
            if (at == w.triggers.end()) return;
            const Shape zone = w.slots[*at].shape;
            const u32 layer = w.slots[*at].layer;
            const Vec3 half = (zone.bounds.max - zone.bounds.min) * 0.5f;
            const f32 size = (std::max)({ half.x, half.y, half.z, 1e-3f });
            const Vec3 way = zone.out(z.direction).normalized();
            // m/s2 at a place, or N
            const auto push = [&](const Vec3& p, Vec3& a) {
                const Nearest n = nearest(zone, p);
                if (n.distance > 0.0f) return false;
                const Vec3 to = zone.center - p;
                const f32 l = to.length(), share = 1.0f - z.falloff * (z.kind == ForceZoneKind::Wind ? std::clamp(1.0f + n.distance / (std::max)(zone.thinnest(), 1e-3f), 0.0f, 1.0f) : std::clamp(l / size, 0.0f, 1.0f));
                Vec3 dir = way;
                if (z.kind == ForceZoneKind::Pull) dir = l > 0.05f ? to / l : to / 0.05f;
                else if (z.kind == ForceZoneKind::Whirl) { const Vec3 around = Vec3::cross(way, -to); const f32 r = around.length(); dir = r > 1e-4f ? around / r : Vec3{}; }
                a = dir * (z.strength * share);
                return true;
            };
            static thread_local std::vector<u32> inside;
            inside.clear();
            w.around(zone.bounds, [&](u32 i) { if (const Slot& s = w.slots[i]; s.body != kNone && w.bodies[s.body].dynamic && ((rules().meets[layer] >> s.layer) & 1u)) inside.push_back(s.body); });
            std::sort(inside.begin(), inside.end());
            inside.erase(std::unique(inside.begin(), inside.end()), inside.end());
            for (const u32 i : inside)
            {
                const Body& b = w.bodies[i];
                Vec3 a{};
                if (!push((b.position - w.anchor).toFloat() + b.rotation.rotate(b.middle), a)) continue;
                const Vec3 force = z.everyMass ? a * b.mass : a;
                if (b.rb->sleeping && force.length() * b.invMass > 0.05f) w.wake(i);
                if (b.rb->sleeping) continue;
                b.rb->forceAccum += force;
                if (z.drag > 0.0f) { const f32 keep = 1.0f / (1.0f + z.drag * dt); b.rb->linearVelocity *= keep; b.rb->angularVelocity *= keep; }
            }
            if (!z.characters) return;
            scene.registry().each<CharacterControllerComponent, TransformComponent>([&](ecs::EntityId, CharacterControllerComponent& cc, TransformComponent& tr) {
                Vec3 a{};
                if (cc.down > 0.0f || cc.carried > 0.0f || cc.seated || !push((tr.position - w.anchor).toFloat() + Vec3{ 0, cc.height * 0.5f, 0 }, a)) return;
                cc.velocity += (z.everyMass ? a : a / 75.0f) * dt;
                if (z.drag > 0.0f) cc.velocity *= 1.0f / (1.0f + z.drag * dt);
            });
        });
    }

    void SimPhysics::moveCharacter(Scene& scene, ecs::EntityId e, f32 dt, const platform::InputState* input, const Vec3& forward, bool givesWay)
    {
        ecs::Registry& reg = scene.registry();
        if (dt <= 0.0f || !reg.has<CharacterControllerComponent>(e)) return;
        if (scene.physicsWorld() != m_world) scene.physicsWorld() = m_world;
        const u32 n = static_cast<u32>(std::ceil(dt * 60.0f - 1e-3f));
        for (u32 i = 0; i < n; ++i) stepCharacters(scene, dt / static_cast<f32>(n), input, forward, e);
        if (!givesWay || scene.isValid(scene.parentOf(e))) return;
        const auto& mine = reg.get<CharacterControllerComponent>(e);
        TransformComponent& tr = scene.transform(e);
        if (mine.down > 0.0f || mine.carried > 0.0f) return;
        reg.each<CharacterControllerComponent, TransformComponent>([&](ecs::EntityId o, const CharacterControllerComponent& cc, const TransformComponent& other) {
            if (o == e || cc.down > 0.0f || scene.isValid(scene.parentOf(o))) return;
            const Vec3 d = (tr.position - other.position).toFloat();
            const f32 touch = mine.radius + cc.radius, away = std::sqrt(d.x * d.x + d.z * d.z);
            if (away >= touch || away < 1e-4f || d.y > cc.height || -d.y > mine.height || mine.plane != MotionPlane::Free) return;
            tr.position += Vec3{ d.x / away, 0.0f, d.z / away } * ((touch - away) * 0.5f);
        });
    }

    void SimPhysics::stepCharacters(Scene& scene, f32 fixedDt, const platform::InputState* everybody, const Vec3& firstForward, ecs::EntityId only)
    {
        ecs::Registry& reg = scene.registry();
        World& w = *m_world;
        const DVec3 anchor = w.anchor;
        const PhysicsRules& rule = rules();
        static thread_local std::vector<u32> close;

        if (!only) m_stats.characterControllers = 0;
        const auto stepOne = [&](ecs::EntityId e, CharacterControllerComponent& cc, TransformComponent& tr) {
            if (!only && scene.localPlayer() >= 0 && reg.has<NetworkComponent>(e)) return;  // T25.8: moveCharacter() or the network moves it
            ++m_stats.characterControllers;
            if (cc.down > 0.0f || cc.carried > 0.0f)  // T23.4: its body falls or lies; T26.4: a bent move. Asked for anew every frame
            {
                cc.down    -= fixedDt;
                cc.carried -= fixedDt;
                cc.velocity = {}; cc.rootMotionMove = {}; cc.rootMotionYaw = 0.0f; cc.dashLeft = 0.0f; cc.aiJump = false; cc.grounded = false;
                cc.ground = ecs::kNullEntity;
                return;
            }

            if (cc.seated)  // T25.2
            {
                cc.velocity = cc.aiMove = {}; cc.rootMotionMove = {}; cc.rootMotionYaw = 0.0f; cc.dashLeft = 0.0f; cc.aiJump = cc.grounded = cc.swimming = false;
                cc.ground = ecs::kNullEntity;
                return;
            }

            const platform::InputState* input = everybody ? everybody->of(cc.player) : nullptr;  // T25.7
            const Vec3 cameraForward = everybody ? everybody->forwardOf(cc.player, firstForward) : firstForward;
            const DVec3 began = tr.position;
            cc.through = (std::max)(cc.through - fixedDt, 0.0f);

            // T21.5: what it stands on takes it along: platforms, lifts, turntables.
            if (scene.isValid(cc.ground) && cc.ground != e && reg.has<ColliderComponent>(cc.ground))
            {
                DVec3 at{}; Quat turned{}; Vec3 scale{};
                worldPlace(scene, cc.ground, at, turned, scale);
                const Vec3 way = (at + DVec3(turned.rotate(cc.groundOffset)) - tr.position).toFloat();
                if (way.lengthSq() < 4.0f) tr.position += way;  // farther: it was put somewhere else
                const Vec3 ahead = (turned * cc.groundRotation.conjugate()).rotate({ 0, 0, 1 });
                if (const f32 turn = std::atan2(ahead.x, ahead.z); std::abs(turn) > 1e-5f)
                {
                    tr.rotation = (Quat::fromAxisAngle({ 0, 1, 0 }, turn) * tr.rotation).normalized();
                    cc.yaw += turn;
                }
            }
            cc.ground = ecs::kNullEntity;
            const f32 minGroundY = std::cos(std::clamp(cc.slopeLimitDegrees, 5.0f, 85.0f) * kDegToRad);

            // Player WASD + Sprint + Space jump input
            if (cc.hold > 0.0f) { cc.hold -= fixedDt; return; }  // T21.6: hit stop
            Vec3 wishDir{ 0, 0, 0 };
            f32 speed = cc.moveSpeed;
            if (cc.enablePlayerInput && input && !cc.rooted)
            {
                Vec3 fwd{ cameraForward.x, 0.0f, cameraForward.z };
                if (fwd.lengthSq() < 1e-4f) fwd = { 0, 0, 1 };
                fwd = fwd.normalized();
                const Vec3 right = Vec3::cross({ 0, 1, 0 }, fwd).normalized();
                const Vec2 way = input->actions().value(*input, "Move");  // T21.7: keys, or the stick as far as it is pushed
                wishDir = fwd * way.y + right * way.x;
                if (cc.plane == MotionPlane::AcrossX) wishDir.z = 0.0f;  // T25.7
                if (cc.plane == MotionPlane::AcrossZ) wishDir.x = 0.0f;
                speed  *= (std::min)(wishDir.length(), 1.0f);
                if (input->named("Sprint", false)) speed *= cc.sprintMultiplier;
                else if (cc.walkSpeed > 0.0f && input->named("Walk", false)) speed = cc.walkSpeed;
                if (wishDir.lengthSq() > 1e-4f)
                {
                    wishDir = wishDir.normalized();
                    cc.yaw = std::atan2(wishDir.x, wishDir.z);
                    if (cc.turnSpeedDegrees <= 0.0f && !cc.facing && cc.led <= 0.0f) tr.rotation = Quat::fromAxisAngle({ 0, 1, 0 }, cc.yaw);
                }
                const bool jumps = (cc.grounded || cc.coyoteTimer > 0.0f) && input->named("Jump", true);
                if (jumps && cc.onPlatform && way.y < -0.5f) { cc.through = 0.25f; cc.grounded = false; }  // T25.7: down through it
                else if (jumps)
                {
                    cc.velocity.y  = cc.jumpSpeed;
                    cc.grounded    = false;
                    cc.coyoteTimer = 0.0f;
                }
            }

            // T16.2: movement asked for by code
            if (wishDir.lengthSq() < 1e-4f && cc.aiMove.lengthSq() > 1e-4f && !cc.rooted)
            {
                speed   = cc.aiMove.length();
                wishDir = cc.aiMove / speed;
                cc.yaw  = std::atan2(wishDir.x, wishDir.z);
                if (cc.turnSpeedDegrees <= 0.0f && !cc.facing && cc.led <= 0.0f) tr.rotation = Quat::fromAxisAngle({ 0, 1, 0 }, cc.yaw);
            }
            if (cc.aiJump && cc.grounded && !cc.rooted)
            {
                cc.velocity.y = cc.jumpSpeed;
                cc.grounded   = false;
            }
            cc.aiJump = false;

            // T25.2: swimming: carried with its chest at the surface, and along with the current.
            WaterPoint sea{};
            if (w.water.any() && tr.position.y < w.water.highest() + 0.5) sea = w.water.sample(tr.position + DVec3{ 0, cc.height * 0.7, 0 });
            cc.inWater  = sea.wet ? std::clamp(sea.level - static_cast<f32>(tr.position.y), 0.0f, cc.height) : 0.0f;
            cc.swimming = cc.swims && cc.inWater > cc.height * (cc.swimming ? 0.62f : 0.75f) && (!cc.grounded || cc.inWater > cc.height * 0.75f);
            if (cc.swimming) speed *= cc.swimSpeed;

            // T26.11: clips that follow or lead it ask for this
            {
                const Vec3 ahead = tr.rotation.rotate({ 0, 0, 1 });
                const f32 now = std::atan2(ahead.x, ahead.z);
                cc.wish     = wishDir * (wishDir.lengthSq() > 1e-4f ? speed : 0.0f);
                cc.wishTurn = cc.facing ? std::remainder(cc.faceYaw - now, kTwoPi) : wishDir.lengthSq() > 1e-4f ? std::remainder(std::atan2(wishDir.x, wishDir.z) - now, kTwoPi) : 0.0f;
                cc.wishLeft = 1.0f;
            }
            const bool led = cc.led > 0.0f && !cc.swimming && cc.dashLeft <= 0.0f;
            cc.led -= fixedDt;

            // T16.2: a body that has to turn first runs the way it faces, and slower while it faces away. Fast ones turn slower.
            if (led) {}
            else if (cc.facing)  // T21.6: it keeps looking at something and walks where it likes
            {
                const Vec3 ahead = tr.rotation.rotate({ 0, 0, 1 });
                const f32 now = std::atan2(ahead.x, ahead.z), most = (cc.turnSpeedDegrees > 0.0f ? cc.turnSpeedDegrees : 720.0f) * kDegToRad * fixedDt;
                tr.rotation = Quat::fromAxisAngle({ 0, 1, 0 }, now + std::clamp(std::remainder(cc.faceYaw - now, kTwoPi) * std::clamp(16.0f * fixedDt, 0.0f, 1.0f), -most, most));
            }
            else if (cc.turnSpeedDegrees > 0.0f && wishDir.lengthSq() > 1e-4f)
            {
                const Vec3 facing = tr.rotation.rotate({ 0, 0, 1 });
                const f32 now = std::atan2(facing.x, facing.z), quick = std::sqrt(cc.velocity.x * cc.velocity.x + cc.velocity.z * cc.velocity.z) / (std::max)(cc.moveSpeed, 0.1f);
                const f32 most = cc.turnSpeedDegrees * kDegToRad * fixedDt / (1.0f + 0.7f * quick) * (cc.grounded ? 1.0f : 0.4f);
                const f32 left = std::remainder(cc.yaw - now, kTwoPi);
                const f32 yaw  = now + std::clamp(left * std::clamp(14.0f * fixedDt, 0.0f, 1.0f), -most, most);
                tr.rotation = Quat::fromAxisAngle({ 0, 1, 0 }, yaw);
                const Vec3 ahead{ std::sin(yaw), 0.0f, std::cos(yaw) };
                speed  *= std::clamp(0.35f + 0.65f * Vec3::dot(ahead, wishDir), 0.12f, 1.0f);
                wishDir = ahead;
            }

            const bool stood = cc.grounded;
            const f32 accel = cc.acceleration * (cc.grounded ? 1.0f : 1.0f / 3.0f);
            if (!led)
            {
                cc.velocity.x += (wishDir.x * speed - cc.velocity.x) * std::clamp(accel * fixedDt, 0.0f, 1.0f);
                cc.velocity.z += (wishDir.z * speed - cc.velocity.z) * std::clamp(accel * fixedDt, 0.0f, 1.0f);
            }
            if (cc.swimming)
            {
                const f32 up = std::clamp((cc.inWater - cc.height * 0.72f) * 4.0f, -1.5f, 1.8f) + sea.flow.y;
                cc.velocity.y += (up - cc.velocity.y) * std::clamp(5.0f * fixedDt, 0.0f, 1.0f);
                tr.position += DVec3(Vec3{ sea.flow.x, 0.0f, sea.flow.z } * fixedDt);
            }
            else cc.velocity.y += cc.gravity * fixedDt;
            if (cc.dashLeft > 0.0f)  // T21.6: twice the average speed at first, none at the end
            {
                const f32 share = (std::min)(cc.dashLeft, fixedDt), mean = (cc.dashLeft - 0.5f * share) / (std::max)(cc.dashSeconds, 1e-3f);
                const Vec3 pace = cc.dash * (2.0f * mean * share / ((std::max)(cc.dashSeconds, 1e-3f) * fixedDt));
                cc.velocity.x = pace.x;
                cc.velocity.z = pace.z;
                cc.dashLeft -= fixedDt;
            }

            // Integrate + collide-and-slide capsule against terrain & static/dynamic world colliders
            if (std::abs(cc.rootMotionYaw) > 1e-7f)
            {
                tr.rotation = (Quat::fromAxisAngle({ 0, 1, 0 }, cc.rootMotionYaw) * tr.rotation).normalized();
                if (!led) cc.yaw += cc.rootMotionYaw;
                cc.rootMotionYaw = 0.0f;
            }
            tr.position += (led ? Vec3{ 0.0f, cc.velocity.y, 0.0f } : cc.velocity) * fixedDt + cc.rootMotionMove;
            cc.rootMotionMove = { 0, 0, 0 };
            const f32 capHalfH = (std::max)(0.05f, cc.height * 0.5f - cc.radius);
            cc.grounded = cc.onPlatform = false;
            cc.groundNormal = { 0, 1, 0 };
            if (cc.plane != MotionPlane::Free)  // T25.7
            {
                const bool x = cc.plane == MotionPlane::AcrossX;
                (x ? tr.position.z : tr.position.x) = x ? began.z : began.x;
                (x ? cc.velocity.z : cc.velocity.x) = 0.0f;
            }
            const f32 sink = cc.through > 0.0f || cc.velocity.y > 0.01f ? -1.0f : kSink - cc.velocity.y * fixedDt * 1.5f;

            // Terrain grounding
            f32 th = 0.0f;
            Vec3 tn{ 0, 1, 0 };
            if (groundFor(scene, { tr.position.x, (std::max)(began.y, tr.position.y), tr.position.z }, th, tn))
            {
                if (tr.position.y < th)
                {
                    tr.position.y = th;
                    if (tn.y >= minGroundY && cc.velocity.y <= 0.0f)
                    {
                        cc.velocity.y   = 0.0f;
                        cc.grounded     = true;
                        cc.groundNormal = tn;
                    }
                }
            }
            else if (tr.position.y <= 0.0f && !sea.wet && cc.plane == MotionPlane::Free)
            {
                // Default flat ground plane at y = 0 when no terrain is present (and no water)
                tr.position.y = 0.0f;
                if (cc.velocity.y <= 0.0f) { cc.velocity.y = 0.0f; cc.grounded = true; }
            }

            // World colliders (with automatic step-up on low obstacles & dynamic body pushing)
            {
                Shape body;
                body.kind       = Shape::Kind::Capsule;
                body.radius     = cc.radius;
                body.halfHeight = capHalfH;
                const auto stand = [&] { body.center = (tr.position - anchor).toFloat() + Vec3{ 0, cc.height * 0.5f, 0 }; body.measure(); };
                stand();
                const ColliderComponent* own = reg.tryGet<ColliderComponent>(e);
                const u32 layer = own ? (std::min)(own->layer, kLayers - 1) : 1u;  // "Character"
                close.clear();
                const Vec3 room(cc.stepOffset + 0.1f);
                w.around({ body.bounds.min - room, body.bounds.max + room }, [&](u32 i) {
                    const Slot& s = w.slots[i];
                    if (!s.controller && s.entity != e && ((rule.meets[layer] >> s.layer) & 1u) && !scene.isAncestor(e, s.entity)) close.push_back(i);
                });
                std::sort(close.begin(), close.end());
                for (const u32 i : close)
                {
                    const Slot& col = w.slots[i];
                    RigidBodyComponent* rb = col.body != kNone && w.bodies[col.body].dynamic ? w.bodies[col.body].rb : nullptr;
                    for (u32 round = 0; round < 4; ++round)  // a mesh can hold it from several sides
                    {
                        stand();
                        Manifold m[kMostManifolds];
                        const u32 count = collide(body, col.shape, 0.0f, m, sink);
                        f32 gap = -1e-5f;
                        Vec3 n{}, pt{};
                        bool above = false;
                        for (u32 k = 0; k < count; ++k) for (u32 q = 0; q < m[k].count; ++q) if (m[k].gaps[q] < gap) { gap = m[k].gaps[q]; n = m[k].normal; pt = m[k].points[q]; above = m[k].fromAbove; }
                        if (gap >= -1e-5f) break;

                        // Automatic step-up for stairs/ledges below stepOffset
                        if (n.y < minGroundY)
                        {
                            f32 top = col.shape.bounds.max.y;
                            const f32 feet = static_cast<f32>(tr.position.y);
                            if (col.shape.kind == Shape::Kind::Mesh || col.shape.kind == Shape::Kind::Hull)  // not all of it, only what is in front
                            {
                                const Vec3 flat = Vec3{ n.x, 0.0f, n.z }.normalized();
                                const Vec3 from{ pt.x - flat.x * 0.06f, feet + cc.stepOffset + 0.05f, pt.z - flat.z * 0.06f };
                                f32 reach = cc.stepOffset + 0.05f;
                                Vec3 on{};
                                top = cast(col.shape, from, { 0, -1, 0 }, 0.0f, reach, on) && on.y >= minGroundY ? from.y - reach : feet + 1e6f;
                            }
                            if (top > feet && top - feet <= cc.stepOffset)
                            {
                                tr.position.y = top;
                                cc.velocity.y = (std::max)(cc.velocity.y, 0.0f);
                                cc.grounded   = true;
                                if (!rb) cc.ground = col.entity;
                                continue;
                            }
                        }

                        const f32 vn = Vec3::dot(cc.velocity, n);
                        if (n.y >= minGroundY)  // straight up: out along the normal it would creep downhill while it stands
                        {
                            tr.position.y += -gap / n.y;
                            if (vn < 0.0f) cc.velocity.y = 0.0f;
                        }
                        else
                        {
                            tr.position += n * -gap;
                            if (vn < 0.0f) cc.velocity -= n * vn;
                        }
                        if (n.y >= minGroundY) { cc.grounded = true; cc.onPlatform = above; cc.groundNormal = n; if (!rb) cc.ground = col.entity; }

                        // Push dynamic rigid bodies on character contact
                        if (rb && round == 0)
                        {
                            w.wake(col.body);
                            rb->linearVelocity -= n * (2.5f * w.bodies[col.body].invMass * fixedDt * 60.0f);
                        }
                    }
                }
            }

            for (const world::Scene::Trunk& k : scene.trunks())  // T16.2: trees
            {
                const Vec3 d = (tr.position - k.base).toFloat();
                const f32 away = std::sqrt(d.x * d.x + d.z * d.z), touch = k.radius + cc.radius;
                if (away >= touch || d.y > k.height || d.y < -cc.height) continue;
                const Vec3 n = away > 1e-4f ? Vec3{ d.x / away, 0.0f, d.z / away } : Vec3{ 1, 0, 0 };
                tr.position += n * (touch - away);
                if (const f32 vn = Vec3::dot(cc.velocity, n); vn < 0.0f) cc.velocity -= n * vn;
            }

            if (cc.plane != MotionPlane::Free) (cc.plane == MotionPlane::AcrossX ? tr.position.z : tr.position.x) = cc.plane == MotionPlane::AcrossX ? began.z : began.x;

            // T16.2: downhill and down steps the feet stay on the ground instead of falling from edge to edge.
            if (stood && !cc.grounded && cc.velocity.y <= 0.0f && cc.through <= 0.0f)
            {
                f32 below = -1e9f;
                Vec3 hn{ 0, 1, 0 };
                ecs::EntityId on = ecs::kNullEntity;
                if (f32 h = 0.0f; groundFor(scene, tr.position, h, tn)) { below = h; hn = tn; }
                else if (cc.plane == MotionPlane::Free) below = 0.0f;
                RayHit hit{};
                if (raycast(scene, (tr.position + DVec3(Vec3{ 0, 0.3f, 0 })).toFloat(), { 0, -1, 0 }, 0.3f + cc.stepOffset, hit, e))
                {
                    if (const f32 top = static_cast<f32>(tr.position.y) + 0.3f - hit.distance + cc.radius * (1.0f / (std::max)(hit.normal.y, 0.2f) - 1.0f); top > below) { below = top; hn = hit.normal; on = hit.entity; }
                }
                const f32 gap = static_cast<f32>(tr.position.y) - below;
                if (gap >= -1e-3f && gap <= cc.stepOffset && hn.y >= minGroundY)
                {
                    tr.position.y   = below;
                    cc.velocity.y   = 0.0f;
                    cc.grounded     = true;
                    cc.groundNormal = hn;
                    if (const auto* rb = scene.isValid(on) ? reg.tryGet<RigidBodyComponent>(on) : nullptr; !rb || rb->bodyType != RigidBodyType::Dynamic) cc.ground = on;
                }
            }
            if (scene.isValid(cc.ground))
            {
                DVec3 at{}; Vec3 scale{};
                worldPlace(scene, cc.ground, at, cc.groundRotation, scale);
                cc.groundOffset = cc.groundRotation.conjugate().rotate((tr.position - at).toFloat());
            }

            if (cc.grounded) cc.coyoteTimer = 0.12f;
            else cc.coyoteTimer = (std::max)(0.0f, cc.coyoteTimer - fixedDt);

            // Drive SkinnedMeshComponent locomotion blend space automatically from horizontal speed!
            if (auto* sk = reg.tryGet<SkinnedMeshComponent>(e))
            {
                const f32 horizSpeed = std::sqrt(cc.velocity.x * cc.velocity.x + cc.velocity.z * cc.velocity.z);
                sk->speedParam = std::clamp(horizSpeed / (std::max)(cc.moveSpeed * cc.sprintMultiplier, 0.1f), 0.0f, 1.2f);
            }
        };
        if (only) stepOne(only, reg.get<CharacterControllerComponent>(only), reg.get<TransformComponent>(only));
        else reg.each<CharacterControllerComponent, TransformComponent>(stepOne);
    }

    // T21.6: characters do not walk through each other. Each gives way by half; who hangs on something (a rider) does not count.
    void SimPhysics::separateCharacters(Scene& scene)
    {
        struct Body { CharacterControllerComponent* cc; TransformComponent* tr; bool stays; };
        const bool network = scene.localPlayer() > 0;  // T25.8: somebody else says where these are
        static thread_local std::vector<Body> bodies;
        bodies.clear();
        scene.registry().each<CharacterControllerComponent, TransformComponent>([&](ecs::EntityId e, CharacterControllerComponent& cc, TransformComponent& tr) {
            if (!scene.isValid(scene.parentOf(e)) && cc.down <= 0.0f) bodies.push_back({ &cc, &tr, network && scene.registry().has<NetworkComponent>(e) });
        });
        std::sort(bodies.begin(), bodies.end(), [](const Body& a, const Body& b) { return a.tr->position.x < b.tr->position.x; });
        f32 widest = 0.0f;
        for (const Body& b : bodies) widest = (std::max)(widest, b.cc->radius);
        for (usize i = 0; i < bodies.size(); ++i)
            for (usize j = i + 1; j < bodies.size() && bodies[j].tr->position.x - bodies[i].tr->position.x < bodies[i].cc->radius + widest; ++j)
            {
                const Body &a = bodies[i], &b = bodies[j];
                const Vec3 d = (b.tr->position - a.tr->position).toFloat();
                const f32 touch = a.cc->radius + b.cc->radius, away = std::sqrt(d.x * d.x + d.z * d.z);
                if (away >= touch || d.y > a.cc->height || -d.y > b.cc->height) continue;
                const Vec3 n = away > 1e-4f ? Vec3{ d.x / away, 0.0f, d.z / away } : Vec3{ 1, 0, 0 };
                const Vec3 half = n * ((touch - away) * 0.5f);
                const auto kept = [&](MotionPlane p) { return DVec3(p == MotionPlane::AcrossX ? Vec3{ half.x, 0, 0 } : p == MotionPlane::AcrossZ ? Vec3{ 0, 0, half.z } : half); };  // T25.7
                if (!a.stays) a.tr->position -= kept(a.cc->plane);
                if (!b.stays) b.tr->position += kept(b.cc->plane);
            }
    }

    // =====================================================================================
    // Questions to the scene
    // =====================================================================================
    namespace
    {
        Shape shapeOf(const QueryShape& q, const Vec3& at)
        {
            Shape s;
            const Quat r = q.rotation.normalized();
            s.axes[0] = r.rotate({ 1, 0, 0 });
            s.axes[1] = r.rotate({ 0, 1, 0 });
            s.axes[2] = r.rotate({ 0, 0, 1 });
            s.center = at;
            s.half   = q.halfExtents;
            s.radius = q.radius;
            s.halfHeight = (std::max)(0.0f, q.height * 0.5f - q.radius);
            s.kind = q.shape == ColliderShape::Sphere ? Shape::Kind::Ball : q.shape == ColliderShape::Capsule ? Shape::Kind::Capsule : Shape::Kind::Box;
            s.measure();
            return s;
        }

        // The colliders near a box or a ray: from the trees, or one by one when there are few or no physics has run yet.
        class Look
        {
        public:
            Look(const Scene& scene, const DVec3& near_, const QueryFilter& filter) : m_scene(scene), m_filter(filter)
            {
                const World* w = scene.physicsWorld().get();
                if (w && w->live && w->scene == &scene && w->colliders > 64) m_world = w;
                anchor = m_world ? m_world->anchor : snapAnchor(near_);
            }

            template <typename Fn> void near_(const AABB& box, Fn&& fn) const  // fn(entity, shape)
            {
                if (!m_world) { each([&](ecs::EntityId e, const Shape& s) { if (meets(box, s.bounds)) fn(e, s); }, [](const Vec3&, f32) { return true; }); return; }
                m_world->around(box, [&](u32 i) { const Slot& s = m_world->slots[i]; if (meets(box, s.shape.bounds) && wanted(s.entity, s.layer, false)) fn(s.entity, s.shape); });
                if (m_filter.triggers) for (const u32 i : m_world->triggers) if (const Slot& s = m_world->slots[i]; meets(box, s.shape.bounds) && wanted(s.entity, s.layer, true)) fn(s.entity, s.shape);
            }

            template <typename Fn> void along(const Vec3& from, const Vec3& way, f32& reach, f32 fat, Fn&& fn) const  // fn(entity, shape, reach)
            {
                if (!m_world)
                {
                    each([&](ecs::EntityId e, const Shape& s) { fn(e, s, reach); }, [&](const Vec3& c, f32 ball) {
                        const Vec3 to = c - from;
                        const f32 l = Vec3::dot(to, way), r = ball + fat;
                        return !(l < -r || l - r > reach || to.lengthSq() - l * l > r * r * 1.0001f + 1e-4f);
                    });
                    return;
                }
                m_world->along(from, way, reach, fat, [&](u32 i, f32& r) { const Slot& s = m_world->slots[i]; if (wanted(s.entity, s.layer, false)) fn(s.entity, s.shape, r); });
                if (m_filter.triggers) for (const u32 i : m_world->triggers) if (const Slot& s = m_world->slots[i]; wanted(s.entity, s.layer, true)) fn(s.entity, s.shape, reach);
            }

            DVec3 anchor{};

        private:
            static bool meets(const AABB& a, const AABB& b)
            {
                return a.min.x <= b.max.x && a.max.x >= b.min.x && a.min.y <= b.max.y && a.max.y >= b.min.y && a.min.z <= b.max.z && a.max.z >= b.min.z;
            }
            bool wanted(ecs::EntityId e, u32 layer, bool trigger) const
            {
                return !(e == m_filter.ignore) && (!trigger || m_filter.triggers) && ((m_filter.layers >> (layer & 15u)) & 1u) && m_scene.isValid(e) && !(m_filter.ignoreParts && m_scene.isAncestor(m_filter.ignore, e));
            }
            template <typename Fn, typename Ball> void each(Fn&& fn, Ball&& ball) const
            {
                m_scene.registry().each<ColliderComponent, TransformComponent>([&](ecs::EntityId e, const ColliderComponent& c, const TransformComponent& tr) {
                    if (!wanted(e, c.layer, c.isTrigger)) return;
                    if (const auto* b = m_scene.registry().tryGet<BreakableComponent>(e); b && b->opened) return;  // T25.9
                    const bool plain = c.shape != ColliderShape::Hull && c.shape != ColliderShape::Mesh, child = static_cast<bool>(m_scene.parentOf(e));
                    if (!child && plain)  // T24.2: a ball around the whole of a root collider, before its shape is worked out
                    {
                        const Vec3 s{ (std::max)(std::abs(tr.scale.x), 0.01f), (std::max)(std::abs(tr.scale.y), 0.01f), (std::max)(std::abs(tr.scale.z), 0.01f) };
                        const f32 round = c.radius * (std::max)({ s.x, s.y, s.z });
                        if (!ball((tr.position - anchor).toFloat(), (c.offset * s).length() + (c.shape == ColliderShape::Box ? (c.halfExtents * s).length() : c.shape == ColliderShape::Sphere ? round : 1.8f * round + (std::max)(c.height * s.y * 0.5f, round)))) return;
                    }
                    DVec3 p = tr.position;
                    Quat q = tr.rotation;
                    Vec3 s = tr.scale;
                    if (child) worldPlace(m_scene, e, p, q, s);
                    bool moves = c.isTrigger;
                    if (!plain) for (ecs::EntityId o = e; o && m_scene.isValid(o); o = m_scene.parentOf(o)) if (const auto* rb = m_scene.registry().tryGet<RigidBodyComponent>(o)) { moves |= rb->bodyType == RigidBodyType::Dynamic; break; }
                    Shape shape;
                    ShapeHold hold;
                    makeShape(m_scene, e, c, p, q, s, anchor, moves, shape, hold);
                    fn(e, shape);
                });
            }

            const Scene& m_scene;
            const QueryFilter& m_filter;
            const World* m_world{ nullptr };
        };
    }

    void SimPhysics::sweepCapsule(const Scene& scene, const DVec3& a0, const DVec3& b0, const DVec3& a1, const DVec3& b1, f32 radius, ecs::EntityId ignore, std::vector<RayHit>& out)
    {
        QueryFilter filter;
        filter.ignore      = ignore;
        filter.ignoreParts = scene.isValid(ignore);
        const Look look(scene, a1, filter);
        const Vec3 from[2]{ (a0 - look.anchor).toFloat(), (b0 - look.anchor).toFloat() }, to[2]{ (a1 - look.anchor).toFloat(), (b1 - look.anchor).toFloat() };
        AABB swept{ from[0], from[0] };
        f32 way = 0.0f;
        for (i32 k = 0; k < 2; ++k)
        {
            way = (std::max)(way, (to[k] - from[k]).length());
            for (const Vec3& p : { from[k], to[k] }) { swept.min = Vec3::min(swept.min, p - Vec3(radius)); swept.max = Vec3::max(swept.max, p + Vec3(radius)); }
        }
        const u32 steps = std::clamp(static_cast<u32>(std::ceil(way / (std::max)(radius, 0.01f))), 1u, 32u);
        const usize first = out.size();
        look.near_(swept, [&](ecs::EntityId e, const Shape& shape) {
            if (scene.registry().has<CharacterControllerComponent>(e)) return;
            for (u32 s = 0; s <= steps; ++s)
            {
                const f32 t = static_cast<f32>(s) / static_cast<f32>(steps);
                const Vec3 a = Vec3::lerp(from[0], to[0], t), b = Vec3::lerp(from[1], to[1], t), d = b - a;
                const f32 l = d.length();
                Shape blade;
                blade.kind       = Shape::Kind::Capsule;
                blade.radius     = radius;
                blade.center     = (a + b) * 0.5f;
                blade.halfHeight = l * 0.5f;
                if (l > 1e-5f) blade.axes[1] = d / l;
                blade.measure();
                Manifold m[kMostManifolds];
                const u32 n = collide(blade, shape, 0.0f, m);
                if (!n || !m[0].count) continue;
                out.push_back({ true, e, t, (look.anchor + DVec3(m[0].points[0])).toFloat(), m[0].normal });
                return;
            }
        });
        std::sort(out.begin() + static_cast<std::ptrdiff_t>(first), out.end(), [](const RayHit& a, const RayHit& b) { return a.entity.index < b.entity.index; });
    }

    // T21.5: who is inside which trigger volume; differences to the last step become events.
    void SimPhysics::findOverlaps(Scene& scene)
    {
        m_overlaps.clear();
        World& w = *m_world;
        std::vector<std::pair<u64, u64>> now;
        if (!w.triggers.empty())
        {
            const PhysicsRules& rule = rules();
            struct Walker { ecs::EntityId e; Shape shape; u32 layer; };
            static thread_local std::vector<Walker> walkers;
            walkers.clear();
            scene.registry().each<CharacterControllerComponent, TransformComponent>([&](ecs::EntityId e, CharacterControllerComponent& cc, TransformComponent&) {
                DVec3 p{}; Quat q{}; Vec3 v{};
                worldPlace(scene, e, p, q, v);
                QueryShape s;
                s.shape = ColliderShape::Capsule;
                s.radius = cc.radius;
                s.height = cc.height;
                const auto* own = scene.registry().tryGet<ColliderComponent>(e);
                walkers.push_back({ e, shapeOf(s, (p - w.anchor).toFloat() + Vec3{ 0, cc.height * 0.5f, 0 }), own ? (std::min)(own->layer, kLayers - 1) : 1u });
            });
            const auto rootOf = [&](ecs::EntityId e) { for (ecs::EntityId p = scene.parentOf(e); p && scene.isValid(p); p = scene.parentOf(p)) e = p; return e; };
            for (const u32 i : w.triggers)
            {
                const Slot& t = w.slots[i];
                Shape shape = t.shape;
                ShapeHold hold;
                if (scene.parentOf(t.entity))  // it may hang on something that has moved since
                {
                    DVec3 p{}; Quat q{}; Vec3 v{};
                    worldPlace(scene, t.entity, p, q, v);
                    makeShape(scene, t.entity, t.made, p, q, v, w.anchor, true, shape, hold);
                }
                Manifold m[kMostManifolds];
                const auto test = [&](ecs::EntityId e, const Shape& other, u32 layer) {
                    if (!((rule.meets[t.layer] >> layer) & 1u) || !collide(shape, other, 0.0f, m)) return;
                    if (rootOf(t.entity) != rootOf(e)) now.emplace_back(t.entity.pack(), e.pack());
                };
                w.around(shape.bounds, [&](u32 k) { const Slot& s = w.slots[k]; if (s.body != kNone) test(w.bodies[s.body].entity, s.shape, s.layer); });
                for (const Walker& c : walkers) test(c.e, c.shape, c.layer);
            }
            std::sort(now.begin(), now.end());
            now.erase(std::unique(now.begin(), now.end()), now.end());
        }
        for (const auto& p : now) if (!std::binary_search(m_inside.begin(), m_inside.end(), p)) m_overlaps.push_back({ ecs::EntityId::unpack(p.first), ecs::EntityId::unpack(p.second), true });
        for (const auto& p : m_inside) if (!std::binary_search(now.begin(), now.end(), p)) m_overlaps.push_back({ ecs::EntityId::unpack(p.first), ecs::EntityId::unpack(p.second), false });
        m_inside = std::move(now);
    }

    bool SimPhysics::raycast(const Scene& scene, const Vec3& origin, const Vec3& dir, f32 maxDistance, RayHit& outHit, ecs::EntityId ignore, bool ignoreParts)
    {
        QueryFilter filter;
        filter.ignore      = ignore;
        filter.ignoreParts = ignoreParts;
        return raycast(scene, origin, dir, maxDistance, outHit, filter);
    }

    bool SimPhysics::raycast(const Scene& scene, const Vec3& origin, const Vec3& dir, f32 maxDistance, RayHit& outHit, const QueryFilter& filter)
    {
        outHit = {};
        outHit.distance = maxDistance;
        const Vec3 rd = dir.normalized();
        const Look look(scene, DVec3(origin), filter);
        const Vec3 o = (DVec3(origin) - look.anchor).toFloat();  // T10.1: shapes relative to the anchor
        look.along(o, rd, outHit.distance, 0.0f, [&](ecs::EntityId e, const Shape& s, f32& reach) {
            Vec3 n{};
            if (!cast(s, o, rd, 0.0f, reach, n)) return;
            outHit.hit    = true;
            outHit.entity = e;
            outHit.normal = n;
        });
        if (outHit.hit) outHit.point = (look.anchor + DVec3(o + rd * outHit.distance)).toFloat();

        // T16.2: trunks of the biome's trees
        const f32 flat2 = rd.x * rd.x + rd.z * rd.z;
        for (const world::Scene::Trunk& k : scene.trunks())
        {
            if (flat2 < 1e-8f) break;
            const Vec3 c = (DVec3(origin) - k.base).toFloat();
            const f32 b = c.x * rd.x + c.z * rd.z, q = c.x * c.x + c.z * c.z - k.radius * k.radius, disc = b * b - flat2 * q;
            if (q <= 0.0f || b >= 0.0f || disc < 0.0f) continue;
            const f32 t = (-b - std::sqrt(disc)) / flat2, y = c.y + rd.y * t;
            if (t >= outHit.distance || y < -1.0f || y > k.height) continue;
            outHit.hit      = true;
            outHit.entity   = ecs::kNullEntity;
            outHit.distance = t;
            outHit.point    = origin + rd * t;
            outHit.normal   = Vec3{ c.x + rd.x * t, 0.0f, c.z + rd.z * t } / k.radius;
        }

        // Also test against TerrainComponent
        scene.registry().each<TerrainComponent, TransformComponent>([&](ecs::EntityId e, const TerrainComponent& tc, const TransformComponent& tr) {
            if (e == filter.ignore) return;
            Vec3 hitPt{};
            if (raycastTerrain(tc, tr.world, origin, rd, hitPt))
            {
                const f32 dist = (hitPt - origin).length();
                if (dist < outHit.distance)
                {
                    outHit.hit      = true;
                    outHit.entity   = e;
                    outHit.distance = dist;
                    outHit.point    = hitPt;
                    outHit.normal   = sampleTerrainNormal(tc, tr.world, hitPt.x, hitPt.z);
                }
            }
        });
        scene.registry().each<LargeTerrainComponent, TransformComponent>([&](ecs::EntityId e, const LargeTerrainComponent& tc, const TransformComponent& tr) {
            f32 dist = 0.0f;
            if (e == filter.ignore || !raycastLargeTerrain(tc, tr, DVec3(origin), rd, outHit.distance, dist)) return;
            const DVec3 p = DVec3(origin) + DVec3(rd * dist);
            f32 ground = 0.0f;
            Vec3 n{ 0, 1, 0 };
            (void)sampleLargeTerrain(tc, tr, p.x, p.z, ground, n);
            outHit.hit      = true;
            outHit.entity   = e;
            outHit.distance = dist;
            outHit.point    = p.toFloat();
            outHit.normal   = n;
        });

        return outHit.hit;
    }

    bool SimPhysics::shapecast(const Scene& scene, const QueryShape& shape, const DVec3& from, const Vec3& dir, f32 maxDistance, RayHit& outHit, const QueryFilter& filter)
    {
        outHit = {};
        outHit.distance = maxDistance;
        const Vec3 way = dir.normalized();
        const Look look(scene, from, filter);
        const Vec3 o = (from - look.anchor).toFloat();
        const Shape moving = shapeOf(shape, o);
        if (moving.kind == Shape::Kind::Ball)
        {
            look.along(o, way, outHit.distance, moving.radius, [&](ecs::EntityId e, const Shape& s, f32& reach) {
                Vec3 n{};
                if (!cast(s, o, way, moving.radius, reach, n)) return;
                outHit.hit    = true;
                outHit.entity = e;
                outHit.normal = n;
                outHit.point  = (look.anchor + DVec3(o + way * reach - n * moving.radius)).toFloat();
            });
            return outHit.hit;
        }
        const Vec3 end = way * maxDistance;
        const AABB swept{ Vec3::min(moving.bounds.min, moving.bounds.min + end), Vec3::max(moving.bounds.max, moving.bounds.max + end) };
        f32 share = 1.0f;
        look.near_(swept, [&](ecs::EntityId e, const Shape& s) {
            Manifold m[kMostManifolds];
            if (collide(moving, s, 0.0f, m)) return;  // it starts in there
            f32 mine = share;
            Vec3 at{}, n{};
            if (!castShape(moving, end, s, mine, at, n) || (mine >= share && outHit.hit)) return;
            share = mine;
            outHit = { true, e, maxDistance * mine, (look.anchor + DVec3(at)).toFloat(), n };
        });
        return outHit.hit;
    }

    void SimPhysics::overlap(const Scene& scene, const QueryShape& shape, const DVec3& at, std::vector<ecs::EntityId>& out, const QueryFilter& filter)
    {
        const usize first = out.size();
        const Look look(scene, at, filter);
        const Shape own = shapeOf(shape, (at - look.anchor).toFloat());
        Manifold m[kMostManifolds];
        look.near_(own.bounds, [&](ecs::EntityId e, const Shape& s) { if (collide(own, s, 0.0f, m)) out.push_back(e); });
        if (filter.characters)
            scene.registry().each<CharacterControllerComponent, TransformComponent>([&](ecs::EntityId e, const CharacterControllerComponent& cc, const TransformComponent&) {
                if (e == filter.ignore || scene.registry().has<ColliderComponent>(e) || !((filter.layers >> 1) & 1u) || (filter.ignoreParts && scene.isAncestor(filter.ignore, e))) return;
                DVec3 p{}; Quat q{}; Vec3 v{};
                worldPlace(scene, e, p, q, v);
                QueryShape s;
                s.shape = ColliderShape::Capsule;
                s.radius = cc.radius;
                s.height = cc.height;
                if (collide(own, shapeOf(s, (p - look.anchor).toFloat() + Vec3{ 0, cc.height * 0.5f, 0 }), 0.0f, m)) out.push_back(e);
            });
        std::sort(out.begin() + static_cast<std::ptrdiff_t>(first), out.end(), [](ecs::EntityId a, ecs::EntityId b) { return a.pack() < b.pack(); });
        out.erase(std::unique(out.begin() + static_cast<std::ptrdiff_t>(first), out.end()), out.end());
    }

    f32 SimPhysics::mass(const Scene& scene, ecs::EntityId body)
    {
        const auto* rb = scene.isValid(body) ? scene.registry().tryGet<RigidBodyComponent>(body) : nullptr;
        if (!rb) return 1.0f;
        if (rb->mass > 1e-4f) return rb->mass;
        const World* w = scene.physicsWorld().get();
        const Body* b = w && w->live && w->scene == &scene ? w->body(body) : nullptr;
        return b ? b->mass : 10.0f;
    }

    bool SimPhysics::push(Scene& scene, ecs::EntityId body, const Vec3& impulse, const DVec3* at)
    {
        auto* rb = scene.isValid(body) ? scene.registry().tryGet<RigidBodyComponent>(body) : nullptr;
        if (!rb || rb->bodyType != RigidBodyType::Dynamic) return false;
        rb->linearVelocity += impulse / mass(scene, body);
        const World* w = scene.physicsWorld().get();
        const Body* b = w && w->live && w->scene == &scene ? w->body(body) : nullptr;
        if (at && b && !rb->freezeRotation)
        {
            const Vec3 arm = (*at - b->position).toFloat() - b->rotation.rotate(b->middle);
            rb->angularVelocity += b->rotation.rotate(b->invInertia * b->rotation.conjugate().rotate(Vec3::cross(arm, impulse)));
        }
        rb->sleeping   = false;
        rb->sleepTimer = 0.0f;
        return true;
    }

    u32 SimPhysics::explode(Scene& scene, const DVec3& centre, f32 radius, f32 impulse, f32 upward, ecs::EntityId ignore)
    {
        QueryShape ball;
        ball.radius = radius;
        QueryFilter filter;
        filter.ignore      = ignore;
        filter.ignoreParts = static_cast<bool>(ignore);
        std::vector<ecs::EntityId> hit;
        overlap(scene, ball, centre, hit, filter);
        ecs::Registry& reg = scene.registry();
        // Colliders below a body push that body, once.
        for (ecs::EntityId& e : hit)
            for (ecs::EntityId p = e; p && scene.isValid(p); p = scene.parentOf(p)) if (reg.has<RigidBodyComponent>(p) || reg.has<CharacterControllerComponent>(p)) { e = p; break; }
        std::sort(hit.begin(), hit.end(), [](ecs::EntityId a, ecs::EntityId b) { return a.pack() < b.pack(); });
        hit.erase(std::unique(hit.begin(), hit.end()), hit.end());
        u32 count = 0;
        for (const ecs::EntityId e : hit)
        {
            auto* rb = reg.tryGet<RigidBodyComponent>(e);
            auto* cc = reg.tryGet<CharacterControllerComponent>(e);
            if ((!rb || rb->bodyType != RigidBodyType::Dynamic) && !cc) continue;
            DVec3 p{}; Quat q{}; Vec3 v{};
            worldPlace(scene, e, p, q, v);
            if (cc) p.y += cc->height * 0.5f;
            Vec3 way = (p - centre).toFloat();
            const f32 l = way.length();
            if (l > 0.1f)  // a wall in between holds it off; other things that fly do not
            {
                RayHit wall;
                QueryFilter f = filter;
                Vec3 from = centre.toFloat();
                bool behind = false;
                if (raycast(scene, from, way / l, l - 0.05f, wall, f) && !(wall.entity == e) && !scene.isAncestor(e, wall.entity))
                {
                    const auto* other = scene.isValid(wall.entity) ? reg.tryGet<RigidBodyComponent>(wall.entity) : nullptr;
                    behind = !other || other->bodyType != RigidBodyType::Dynamic;
                }
                if (behind) continue;
            }
            way = l > 1e-3f ? way / l : Vec3{ 0, 1, 0 };
            way = (way + Vec3{ 0, upward, 0 }).normalized();
            const f32 share = std::clamp(1.0f - l / (std::max)(radius, 1e-3f), 0.05f, 1.0f);
            if (cc) { cc->velocity += way * (impulse * share / 75.0f); cc->grounded = false; }
            else
            {
                const f32 mass = SimPhysics::mass(scene, e);
                rb->linearVelocity += way * (impulse * share / mass);
                rb->angularVelocity += Vec3::cross({ 0, 1, 0 }, way) * (std::min)(impulse * share / mass, 8.0f);
                rb->sleeping = false;
                rb->sleepTimer = 0.0f;
            }
            ++count;
        }
        // T26.3: the wave of air goes farther than the blow.
        if (AirNow& air = scene.air(); air.shared && air.blasts.size() < 16)
            air.blasts.push_back({ centre, radius * 2.5f, std::clamp(6.0f + 1.5f * std::sqrt((std::max)(impulse, 0.0f)), 8.0f, 35.0f) });
        reg.each<BreakableComponent>([&](ecs::EntityId e, const BreakableComponent& b) {  // T25.9
            if (e != ignore && b.fromImpact > 0.0f) (void)breakAt(scene, { centre, impulse * b.fromImpact, radius, { 0, upward * 2.0f, 0 }, impulse * 0.5f }, e); });
        return count;
    }
}
