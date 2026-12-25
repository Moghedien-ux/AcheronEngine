// T25.2: wheels, wings, thrusters and water. They are solved with the rest of the physics in its small steps of 1/240 s, so a stiff
// suspension, a locked wheel or a rudder in deep water stays calm at any frame rate. Docs/Gameplay/Phase25.md.
//
// Tyres: a friction row that would stop the contact point, limited by load and slip (peak near 6 degrees, less when it slides), as in
// Jolt's and Bullet's raycast vehicles in idea; torque and brake act on the wheel, which passes on what the tyre holds.
// Wings: thin aerofoil theory up to the stall (Prandtl's lifting line for the finite span), a flat plate beyond.
// Water: a body is cut into cells; each is carried by what it displaces and dragged by faces and flow. Added mass keeps light things calm.

#include "World.h"
#include <Acheron/World/Terrain.h>
#include <Acheron/Core/JobSystem.h>
#include <algorithm>
#include <cmath>

namespace acheron::physics
{
    using namespace world;

    namespace
    {
        constexpr f32 kWater = 1000.0f, kAir = 1.2f;  // kg per m3
        constexpr f32 kPeak = 0.105f;                 // slip where a tyre holds most
        constexpr f32 kPlainGround = 0.55f;           // friction of ground without a material

        f32 volumeOf(const Shape& h)
        {
            switch (h.kind)
            {
            case Shape::Kind::Ball: return 4.18879f * h.radius * h.radius * h.radius;
            case Shape::Kind::Capsule: return kPi * h.radius * h.radius * h.halfHeight * 2.0f + 4.18879f * h.radius * h.radius * h.radius;
            case Shape::Kind::Hull: return h.hull->volume;
            default: return 8.0f * h.half.x * h.half.y * h.half.z;
            }
        }
        // a x = b, a symmetric and positive (Cholesky)
        bool solve6(f32 (&a)[6][6], const f32 (&b)[6], f32 (&x)[6])
        {
            for (int j = 0; j < 6; ++j)
                for (int i = j; i < 6; ++i)
                {
                    f32 s = a[i][j];
                    for (int k = 0; k < j; ++k) s -= a[i][k] * a[j][k];
                    if (i == j) { if (!(s > 1e-20f)) return false; a[j][j] = std::sqrt(s); }
                    else a[i][j] = s / a[j][j];
                }
            for (int i = 0; i < 6; ++i) { f32 s = b[i]; for (int k = 0; k < i; ++k) s -= a[i][k] * x[k]; x[i] = s / a[i][i]; }
            for (int i = 5; i >= 0; --i) { f32 s = x[i]; for (int k = i + 1; k < 6; ++k) s -= a[k][i] * x[k]; x[i] = s / a[i][i]; }
            return true;
        }
        Quat turnedBy(const Quat& q, const Vec3& t)
        {
            const f32 l = t.length();
            return l > 1e-9f ? (Quat::fromAxisAngle(t / l, l) * q).normalized() : q;
        }
        f32 per(f32 v, f32 k) { return std::abs(k) > 1e-6f ? v / k : 0.0f; }
        f32 lever(const VehicleComponent* v, Lever l)
        {
            if (!v) return 0.0f;
            switch (l)
            {
            case Lever::Throttle: return v->throttle;
            case Lever::Brake: return v->brake;
            case Lever::HandBrake: return v->handBrake;
            case Lever::Steer: return v->steerNow;
            case Lever::Pitch: return v->pitch;
            case Lever::Roll: return v->roll;
            default: return 0.0f;
            }
        }
    }

    // =====================================================================================
    // Before the bodies of this step are chosen: levers, and who must not sleep
    // =====================================================================================
    void World::stirParts(Scene& s, f32 dt)
    {
        s.registry().each<VehicleComponent>([&](ecs::EntityId e, VehicleComponent& v) {
            const u32 b = bodyOf(e);
            if (b == kNone || !(bodies[b].entity == e) || !bodies[b].dynamic) return;
            for (f32* x : { &v.throttle, &v.steer, &v.pitch, &v.roll }) *x = std::clamp(*x, -1.0f, 1.0f);
            for (f32* x : { &v.brake, &v.handBrake }) *x = std::clamp(*x, 0.0f, 1.0f);
            const f32 most = dt / (std::max)(v.steerSeconds, 1e-3f);
            v.steerNow += std::clamp(v.steer - v.steerNow, -most, most);
            if (bodies[b].rb->sleeping && (std::abs(v.throttle) > 0.02f || std::abs(v.steer - v.steerNow) > 0.02f)) wake(b);
        });
        s.registry().each<ThrusterComponent>([&](ecs::EntityId e, ThrusterComponent& t) {
            if (t.control != Lever::None && t.output == 0.0f) return;
            if (const u32 b = ownerOf(s, e); b != kNone && bodies[b].rb->sleeping) wake(b);
        });
    }

    u32 World::ownerOf(const Scene& s, ecs::EntityId e) const
    {
        for (ecs::EntityId p = e; p && s.isValid(p); p = s.parentOf(p))
            if (const u32 b = bodyOf(p); b != kNone && bodies[b].entity == p) return bodies[b].dynamic ? b : kNone;
        return kNone;
    }

    // Down along the suspension: how far the wheel stands above its hub when it touches.
    bool World::wheelGround(const Scene& s, Wheel& w, const Body& own, u32 layers) const
    {
        const WheelComponent& c = *w.c;
        const f32 r = c.radius, half = c.travel * 0.5f, above = half + r, length = c.travel + 2.0f * r;
        const Mover& m = m_movers[w.mover];
        const Vec3 hub = m.x + w.hub;
        f32 best = -1e30f;
        for (const f32 x : { 0.0f, 0.62f, -0.62f })
        {
            const f32 round = r * std::sqrt(1.0f - x * x);
            const Vec3 from = hub + w.fwd * (x * r) + w.up * above;
            f32 reach = length;
            Vec3 n = w.up;
            u32 hit = kNone;
            along(from, -w.up, reach, 0.0f, [&](u32 i, f32& far_) {
                const Slot& o = slots[i];
                if (o.trigger || o.controller || (o.body != kNone && &bodies[o.body] == &own) || !((layers >> o.layer) & 1u)) return;
                Vec3 normal{};
                if (cast(o.shape, from, -w.up, 0.0f, far_, normal)) { n = normal; hit = i; }
            });
            bool found = hit != kNone;
            if (m_terrain && w.up.y > 0.3f)
            {
                Vec3 p = from - w.up * reach;
                f32 g = 0.0f;
                Vec3 tn{};
                f32 at = 0.0f;
                bool ok = true;
                p = hub + w.fwd * (x * r);
                for (u32 k = 0; k < 2 && ok; ++k)  // where the ray meets the slope
                {
                    ok = groundFor(s, { anchor.x + p.x, anchor.y + hub.y, anchor.z + p.z }, g, tn);
                    at = (from.y - static_cast<f32>(static_cast<f64>(g) - anchor.y)) / w.up.y;
                    p  = from - w.up * at;
                }
                if (ok && at < reach && at > -2.0f) { reach = (std::max)(at, 0.0f); n = tn; hit = kNone; found = true; }
            }
            if (!found) continue;
            const f32 lift = above - reach + round;  // of the hub, so that this part of the tyre touches
            if (lift - 1e-4f <= best || Vec3::dot(n, w.up) < 0.35f) continue;
            best      = lift;
            w.normal  = n;
            w.at      = from - w.up * reach - m.x;
            w.slot    = hit;
        }
        w.lift = best;
        return best > -half;
    }

    void World::prepareParts(Scene& s, f32 dt, const Vec3& gravity, JobSystem* jobs)
    {
        m_wheels.clear();
        m_wings.clear();
        m_pushers.clear();
        m_cells.clear();
        m_cellShapes.clear();
        m_floating.clear();
        m_drives.clear();
        m_restless.clear();
        ecs::Registry& reg = s.registry();
        const f32 g = (std::max)(gravity.length(), 0.1f);
        const auto moverOf = [&](u32 b) { return b != kNone && !bodies[b].rb->sleeping && bodies[b].mover && m_movers[bodies[b].mover].body == b ? bodies[b].mover : 0u; };
        const auto vehicleOf = [&](u32 b) { return reg.tryGet<VehicleComponent>(bodies[b].entity); };

        // ---- vehicles ----
        reg.each<VehicleComponent>([&](ecs::EntityId e, VehicleComponent& v) {
            const u32 b = bodyOf(e);
            v.wheelsDown = 0;
            v.slip = 0.0f;
            if (b == kNone || !(bodies[b].entity == e) || !moverOf(b)) return;
            const Body& body = bodies[b];
            v.speed = Vec3::dot(body.rb->linearVelocity, body.rotation.rotate({ 0, 0, 1 }));
            v.wet   = false;
            m_drives.push_back({ &v, moverOf(b), 0, 0 });
            if (std::abs(v.throttle) > 0.02f) m_restless.push_back(moverOf(b));
        });

        // ---- wheels ----
        reg.each<WheelComponent, TransformComponent>([&](ecs::EntityId e, WheelComponent& c, TransformComponent& tr) {
            if (!c.held) { c.hub = tr.position; c.hubTurn = tr.rotation; c.held = true; }
            const u32 b = ownerOf(s, e);
            const u32 m = moverOf(b);
            if (b == kNone || bodies[b].entity == e) { c.grounded = false; return; }  // on its own it is no wheel of anything
            if (!m) return;  // asleep
            const Body& body = bodies[b];
            Wheel w{};
            w.c = &c; w.tr = &tr; w.mover = m; w.entity = e; w.body = b;
            DVec3 at{}; Quat turn{}; Vec3 scale{};
            worldPlace(s, s.parentOf(e), at, turn, scale);
            w.parentTurn  = turn;
            w.parentScale = scale;
            const Vec3 local = c.hub.toFloat();
            w.hub = (at - body.position).toFloat() + turn.rotate({ local.x * scale.x, local.y * scale.y, local.z * scale.z }) - body.rotation.rotate(body.middle);
            m_wheels.push_back(w);
        });
        std::sort(m_wheels.begin(), m_wheels.end(), [](const Wheel& a, const Wheel& b) { return a.body != b.body ? a.body < b.body : a.entity.index < b.entity.index; });
        for (usize i = 0; i < m_wheels.size();)
        {
            usize end = i;
            while (end < m_wheels.size() && m_wheels[end].body == m_wheels[i].body) ++end;
            const Body& body = bodies[m_wheels[i].body];
            VehicleComponent* v = vehicleOf(m_wheels[i].body);
            const Vec3 right = body.rotation.rotate({ 1, 0, 0 }), up = body.rotation.rotate({ 0, 1, 0 }), fwd = body.rotation.rotate({ 0, 0, 1 });
            const f32 count = static_cast<f32>(end - i);

            // What each carries at rest: weight * (a + b x + c z), so that the body stands level.
            f64 xx = 0, zz = 0, xz = 0, x1 = 0, z1 = 0, still = 0, steered = 0, stillZ = 0;
            for (usize k = i; k < end; ++k)
            {
                Wheel& w = m_wheels[k];
                w.x = Vec3::dot(w.hub, right);
                w.z = Vec3::dot(w.hub, fwd);
                xx += w.x * w.x; zz += w.z * w.z; xz += w.x * w.z; x1 += w.x; z1 += w.z;
                if (std::abs(w.c->steerDegrees) > 0.1f) steered += 1; else { still += 1; stillZ += w.z; }
            }
            const f64 n = count;
            // | n  x1 z1 | a   1
            // | x1 xx xz | b = 0
            // | z1 xz zz | c   0
            const f64 c0 = xx * zz - xz * xz, c1 = x1 * zz - xz * z1, c2 = x1 * xz - xx * z1, det = n * c0 - x1 * c1 + z1 * c2;
            const f32 weight = body.mass * g;
            const bool level = std::abs(det) > 1e-4;
            const f32 stands = still > 0 ? static_cast<f32>(stillZ / still) : static_cast<f32>(z1 / n);
            const f32 calm = v ? 1.0f / (1.0f + (v->speed / (std::max)(v->calmSpeed, 1.0f)) * (v->speed / (std::max)(v->calmSpeed, 1.0f))) : 1.0f;
            u32 layers = 0xFFFF;
            if (body.first != kNone) layers = rules().meets[slots[body.first].layer];
            for (usize k = i; k < end; ++k)
            {
                Wheel& w = m_wheels[k];
                WheelComponent& c = *w.c;
                const f32 share = level ? static_cast<f32>((c0 - c1 * w.x + c2 * w.z) / det) : 1.0f / count;
                w.weight  = weight * std::clamp(share, 0.15f / count, 4.0f / count);
                const f32 omega = kTwoPi * std::clamp(c.springHertz, 0.2f, 12.0f);
                w.stiff   = w.weight / g * omega * omega;
                w.damp    = 2.0f * c.springDamping * omega * w.weight / g;
                w.up      = up;
                // Inner wheels steer farther than outer ones (Ackermann), around a point beside the wheels that do not steer.
                f32 angle = (v ? v->steerNow : 0.0f) * c.steerDegrees * kDegToRad * calm;
                if (const f32 l = w.z - stands; std::abs(angle) > 1e-3f && std::abs(l) > 0.2f)
                {
                    const f32 turn = l / std::tan(angle);  // from the middle to that point
                    if (std::abs(turn - w.x) > 0.3f) angle = std::atan(l / (turn - w.x));
                }
                c.angle = angle;
                w.fwd  = (fwd * std::cos(angle) + right * std::sin(angle)).normalized();
                w.axle = Vec3::cross(up, w.fwd).normalized();
                w.inertia = (std::max)(0.7f * c.mass * c.radius * c.radius, 0.01f);
                w.touches = wheelGround(s, w, body, layers);
                c.grounded = w.touches;
                c.slip = 0.0f;
                w.before = c.load;
                c.load = 0.0f;
                c.ground = ecs::kNullEntity;
                f32 friction = kPlainGround;
                if (w.touches && w.slot != kNone)
                {
                    const Slot& o = slots[w.slot];
                    c.ground = o.entity;
                    friction = o.friction;
                    if (o.body != kNone && bodies[o.body].dynamic) { w.other = moverOf(o.body); if (w.other) w.otherAt = m_movers[w.mover].x + w.at - m_movers[w.other].x; else wake(o.body); }
                    else w.belt = o.velocity + Vec3::cross(o.turning, (anchor + DVec3(m_movers[w.mover].x + w.at) - o.position).toFloat());
                }
                w.grip = c.grip * std::clamp(friction / kPlainGround, 0.03f, 1.8f);
                if (v && w.touches) ++v->wheelsDown;
            }
            // The other wheel of an axle
            for (usize k = i; k < end; ++k)
                for (usize o = k + 1; o < end; ++o)
                    if (std::abs(m_wheels[k].z - m_wheels[o].z) < 0.25f && m_wheels[k].x * m_wheels[o].x < 0.0f) { m_wheels[k].pair = static_cast<u32>(o); m_wheels[o].pair = static_cast<u32>(k); }
            if (v) engine(*v, i, end, dt);
            else for (usize k = i; k < end; ++k) { m_wheels[k].brake = 0.0f; m_wheels[k].torque = 0.0f; }
            for (Drive& d : m_drives) if (d.v == v && v)
            {
                d.first = static_cast<u32>(i);
                d.last  = static_cast<u32>(end);
                d.up    = up;
                f32 bends = 0.0f;
                for (usize k = i; k < end; ++k) if (const f32 l = m_wheels[k].z - stands; std::abs(l) > 0.2f && std::abs(m_wheels[k].c->steerDegrees) > 0.1f) { d.curve += std::tan(m_wheels[k].c->angle) / l; ++bends; }
                if (bends > 0.0f) d.curve /= bends;
                d.steady = bends > 0.0f && v->gripControl && v->handBrake < 0.1f && v->wheelsDown * 2 > end - i;
            }
            i = end;
        }

        // ---- wings and thrusters ----
        const auto stand = [&](ecs::EntityId e, TransformComponent& tr, bool& held, Quat& hubTurn, u32 b, Vec3& at, Quat& turn, Quat& parentTurn) {
            if (!held) { hubTurn = tr.rotation; held = true; }
            DVec3 p{}; Vec3 scale{};
            worldPlace(s, e, p, turn, scale);
            parentTurn = (turn * tr.rotation.conjugate()).normalized();
            if (!(bodies[b].entity == e)) turn = (parentTurn * hubTurn).normalized();
            at = (p - bodies[b].position).toFloat() - bodies[b].rotation.rotate(bodies[b].middle);
        };
        const bool wet = water.any();
        const auto depth = [&](const Vec3& at, u32 m, f32 half) {  // share under water
            if (!wet) return 0.0f;
            const DVec3 p = anchor + DVec3(m_movers[m].x + at);
            if (p.y - half > water.highest()) return 0.0f;
            const WaterPoint o = water.sample(p);
            return o.wet ? std::clamp((o.level - static_cast<f32>(p.y)) / (std::max)(2.0f * half, 0.05f) + 0.5f, 0.0f, 1.0f) : 0.0f;
        };
        reg.each<WingComponent, TransformComponent>([&](ecs::EntityId e, WingComponent& c, TransformComponent& tr) {
            const u32 b = ownerOf(s, e), m = moverOf(b);
            if (!m) { c.force = {}; return; }
            Wing w{};
            Quat turn{}, parent{};
            stand(e, tr, c.held, c.hubTurn, b, w.at, turn, parent);
            const f32 pull = lever(vehicleOf(b), c.control);
            w.c = &c; w.mover = m;
            w.up   = turn.rotate({ 0, 1, 0 });
            w.fwd  = turn.rotate({ 0, 0, 1 });
            w.at  += w.fwd * (0.25f * c.chord);
            w.more = (c.camber + pull * c.controlDegrees) * kDegToRad;
            w.area = (std::max)(c.span * c.chord, 1e-4f);
            const Vec3 side = turn.rotate({ 1, 0, 0 });
            const f32 under = depth(w.at, m, 0.5f * (std::abs(side.y) * c.span + std::abs(w.fwd.y) * c.chord));
            w.density = kAir + (kWater - kAir) * under;
            const f32 slim = (std::max)(c.span / (std::max)(c.chord, 1e-3f), 0.2f);
            w.slope = kTwoPi * slim / (slim + 2.0f);
            w.induced = 1.0f / (kPi * slim * 0.8f);
            if (c.turnsMesh && !(bodies[b].entity == e)) tr.rotation = (c.hubTurn * Quat::fromAxisAngle({ 1, 0, 0 }, -pull * c.controlDegrees * kDegToRad)).normalized();
            m_wings.push_back(w);
        });
        std::stable_sort(m_wings.begin(), m_wings.end(), [](const Wing& a, const Wing& b) { return a.mover < b.mover; });
        reg.each<ThrusterComponent, TransformComponent>([&](ecs::EntityId e, ThrusterComponent& c, TransformComponent& tr) {
            const u32 b = ownerOf(s, e), m = moverOf(b);
            if (b == kNone) return;
            const VehicleComponent* v = vehicleOf(b);
            const f32 want = c.control == Lever::None ? 1.0f : lever(v, c.control), most = dt / (std::max)(c.seconds, 1e-3f);
            c.output += std::clamp(want - c.output, -most, most);
            if (std::abs(c.output) < 1e-4f) c.output = 0.0f;
            Pusher p{};
            Quat turn{}, parent{};
            stand(e, tr, c.held, c.hubTurn, b, p.at, turn, parent);
            if (c.meshTurns != 0.0f && !(bodies[b].entity == e))
            {
                c.meshAngle = std::remainder(c.meshAngle + kTwoPi * c.meshTurns * c.output * dt, kTwoPi);
                tr.rotation = (c.hubTurn * Quat::fromAxisAngle(c.direction.normalized(), c.meshAngle)).normalized();
            }
            if (!m || c.output == 0.0f) return;
            m_restless.push_back(m);
            const f32 under = c.medium ? depth(p.at, m, 0.15f) : 0.0f;
            f32 force = c.force * c.output * (c.output < 0.0f ? c.backwards : 1.0f) * (c.medium == 1 ? 1.0f - under : c.medium == 2 ? under : 1.0f);
            p.dir = turn.rotate(c.direction.normalized());
            if (c.steerDegrees != 0.0f && v)
                p.dir = Quat::fromAxisAngle(bodies[b].rotation.rotate({ 0, 1, 0 }), -v->steerNow * c.steerDegrees * kDegToRad).rotate(p.dir);
            p.force = force;
            p.top   = c.topSpeed;
            p.mover = m;
            if (force != 0.0f) m_pushers.push_back(p);
        });

        if (wet) prepareWater(g, jobs);
    }

    // =====================================================================================
    // Engine, gears and brakes: torque for every wheel of this step
    // =====================================================================================
    void World::engine(VehicleComponent& v, usize first, usize last, f32 dt)
    {
        f32 power = 0.0f, spin = 0.0f;
        for (usize i = first; i < last; ++i) { const f32 p = (std::max)(m_wheels[i].c->power, 0.0f); power += p; spin += p * m_wheels[i].c->spin; }
        const i32 gears = std::clamp(v.gears, 1, 12);
        const auto ratioOf = [&](i32 gear) {
            const f32 low = (std::max)(v.firstGear, 0.01f), high = (std::max)(v.topGear, 0.01f);
            const i32 g = std::clamp(std::abs(gear), 1, gears);
            return low * std::pow(high / low, gears > 1 ? static_cast<f32>(g - 1) / static_cast<f32>(gears - 1) : 0.0f) * v.finalDrive * (gear < 0 ? -1.0f : 1.0f);
        };
        f32 drive = 0.0f, brake = v.brake;
        if (v.throttle > 0.02f)
        {
            if (v.gear < 0 && v.speed < -1.0f) brake = (std::max)(brake, v.throttle);
            else { if (v.gear < 1) v.gear = 1; drive = v.throttle; }
        }
        else if (v.throttle < -0.02f)
        {
            if (v.gear > 0 && v.speed > 1.0f) brake = (std::max)(brake, -v.throttle);
            else { v.gear = -1; drive = -v.throttle; }
        }
        else if (std::abs(v.speed) < 0.4f && v.wheelsDown > 0) brake = (std::max)(brake, 0.25f);  // it does not roll away

        if (power > 0.0f)
        {
            spin /= power;
            const f32 idle = (std::max)(v.idleRpm, 1.0f), most = (std::max)(v.maxRpm, idle * 1.2f);
            constexpr f32 kRpm = 60.0f / kTwoPi;
            v.sinceShift += dt;
            const auto rpmIn = [&](i32 gear) { return spin * ratioOf(gear) * kRpm; };
            // Shifts by the speed over ground, or wheels that spin on ice would shift up.
            const f32 radius = m_wheels[first].c->radius, over = std::abs(v.speed) / (std::max)(radius, 0.05f);
            const auto honest = [&](i32 gear) { return over * std::abs(ratioOf(gear)) * kRpm; };
            if (v.gear > 0 && v.shiftLeft <= 0.0f && v.sinceShift > 0.35f)
            {
                const f32 up = most * (0.5f + 0.42f * drive);
                i32 next = v.gear;
                if (v.gear < gears && honest(v.gear) > up) ++next;
                else if (v.gear > 1 && honest(v.gear - 1) < up * 0.82f && honest(v.gear) < most * (0.3f + 0.28f * drive)) --next;
                if (next != v.gear) { v.gear = next; v.shiftLeft = v.shiftSeconds; v.sinceShift = 0.0f; }
            }
            const f32 ratio = ratioOf(v.gear), wheel = (std::max)(rpmIn(v.gear), 0.0f);
            f32 rpm = (std::max)(wheel, idle + drive * 0.3f * most * (std::abs(v.gear) == 1 ? 1.0f : 0.0f));  // the clutch slips when it starts
            if (v.shiftLeft > 0.0f) { v.shiftLeft -= dt; drive = 0.0f; }
            const f32 x = rpm / most, curve = std::clamp(1.0f - 1.3f * (x - 0.62f) * (x - 0.62f), 0.3f, 1.0f) * std::clamp((1.02f - wheel / most) * 25.0f, 0.0f, 1.0f);
            f32 torque = v.torque * curve * drive * ratio;
            const f32 hold = v.shiftLeft > 0.0f ? 0.0f : v.engineBrake * v.torque * (1.0f - drive) * std::clamp(wheel / most * 1.5f, 0.0f, 1.0f) * std::abs(ratio);
            v.rpm += ((std::min)(rpm, most * 1.02f) - v.rpm) * std::clamp(dt * 14.0f, 0.0f, 1.0f);
            for (usize i = first; i < last; ++i)
            {
                Wheel& w = m_wheels[i];
                const f32 share = (std::max)(w.c->power, 0.0f) / power;
                w.torque = torque * share;
                w.hold   = hold * share;
                w.limit  = most / kRpm / (std::max)(std::abs(ratio), 0.01f) * 1.03f;
                if (share > 0.0f) w.inertia += 0.12f * ratio * ratio * share * (v.torque / 320.0f) * (v.shiftLeft > 0.0f ? 0.0f : 1.0f);  // the engine turns with them
            }
        }
        else v.rpm = 0.0f;
        for (usize i = first; i < last; ++i)
        {
            Wheel& w = m_wheels[i];
            w.brake   = brake * w.c->brakeTorque;
            w.lock    = v.handBrake * w.c->handBrakeTorque;
            w.control = v.gripControl;
            if (brake > 0.25f) w.torque = 0.0f;
        }
        // Brakes by load: wheels that do not steer never work harder than those that do, or the tail comes round.
        f32 most = 0.0f;
        if (v.gripControl) for (usize i = first; i < last; ++i) if (const Wheel& w = m_wheels[i]; std::abs(w.c->steerDegrees) > 0.1f && w.before > 1.0f) most = (std::max)(most, w.brake / w.before);
        if (most > 0.0f) for (usize i = first; i < last; ++i) if (Wheel& w = m_wheels[i]; std::abs(w.c->steerDegrees) <= 0.1f) w.brake = (std::min)(w.brake, (std::max)(0.65f * most * w.before - w.hold, 0.0f));
    }

    // =====================================================================================
    // Water: cells of everything that floats or swims
    // =====================================================================================
    void World::prepareWater(f32 g, JobSystem* jobs)
    {
        const f32 high = water.highest();
        m_floats.clear();
        m_waterAt.clear();
        for (u32 i = 1; i < m_movers.size(); ++i)
        {
            const Mover& m = m_movers[i];
            if (m.body == kNone || m.invMass == 0.0f) continue;
            const Body& b = bodies[m.body];
            if (!b.rb->floats || b.first == kNone) continue;
            AABB box{ Vec3(1e30f), Vec3(-1e30f) };
            for (u32 k = b.first; k != kNone; k = slots[k].next) if (!slots[k].trigger) { box.min = Vec3::min(box.min, slots[k].shape.bounds.min); box.max = Vec3::max(box.max, slots[k].shape.bounds.max); }
            if (box.min.x > box.max.x || anchor.y + box.min.y > high) continue;

            // Height and flow of the water on a grid over the body
            const f32 sx = box.max.x - box.min.x, sz = box.max.z - box.min.z;
            const u32 nx = sx > 2.0f ? 3u : 2u, nz = sz > 2.0f ? 3u : 2u;
            m_floats.push_back({ i, static_cast<u32>(m_waterAt.size()), nx, nz, box });
            for (u32 z = 0; z < nz; ++z) for (u32 x = 0; x < nx; ++x)
                m_waterAt.push_back(anchor + DVec3(Vec3{ box.min.x + sx * static_cast<f32>(x) / static_cast<f32>(nx - 1), box.min.y, box.min.z + sz * static_cast<f32>(z) / static_cast<f32>(nz - 1) }));
        }
        m_waterIs.resize(m_waterAt.size());
        const auto look = [&](usize first, usize last) { water.sample({ m_waterAt.data() + first, last - first }, m_waterIs.data() + first); };
        if (jobs && water.sea() && m_waterAt.size() > 24) jobs->parallelFor(m_waterAt.size(), 12, look);  // a point of the sea costs some 5 us
        else look(0, m_waterAt.size());

        for (const Afloat& one : m_floats)
        {
            const u32 i = one.mover, nx = one.nx, nz = one.nz;
            const Mover& m = m_movers[i];
            const Body& b = bodies[m.body];
            const AABB& box = one.box;
            const f32 sx = box.max.x - box.min.x, sz = box.max.z - box.min.z;
            const WaterPoint* w = m_waterIs.data() + one.first;
            f32 level = -1e30f;
            bool any = false;
            for (u32 k = 0; k < nx * nz; ++k) if (w[k].wet) { any = true; level = (std::max)(level, w[k].level); }
            if (!any || anchor.y + box.min.y > level + 0.3f) continue;

            Floating f{};
            f.mover = i;
            f.first = static_cast<u32>(m_cells.size());
            f.mass  = b.mass;
            f.g     = g;
            bool flows = water.sea();
            for (u32 k = b.first; k != kNone; k = slots[k].next)
            {
                const Slot& c = slots[k];
                if (c.trigger) continue;
                const Shape& h = c.shape;
                Vec3 half = h.half, centre = h.center;
                if (h.kind == Shape::Kind::Ball) half = Vec3(h.radius);
                else if (h.kind == Shape::Kind::Capsule) half = { h.radius, h.halfHeight + h.radius, h.radius };
                else if (h.kind == Shape::Kind::Hull && h.hull)
                {
                    Vec3 lo(1e30f), hi(-1e30f);
                    for (const Vec3& p : h.hull->points) { lo = Vec3::min(lo, p); hi = Vec3::max(hi, p); }
                    half   = (hi - lo) * 0.5f;
                    centre = h.origin + h.out((hi + lo) * 0.5f);
                }
                const f32 volume = (std::max)(volumeOf(h), 1e-6f), longest = (std::max)({ half.x, half.y, half.z, 1e-3f });
                u32 n[3];
                for (int a = 0; a < 3; ++a) n[a] = std::clamp(static_cast<u32>(std::lround(4.0f * half[a] / longest)), 2u, 4u);
                const f32 parts = static_cast<f32>(n[0] * n[1] * n[2]);
                const f32 fill = (std::min)(volume / (8.0f * half.x * half.y * half.z + 1e-9f), 1.0f), wide = std::cbrt(fill * fill);
                const Vec3 cell{ half.x / static_cast<f32>(n[0]), half.y / static_cast<f32>(n[1]), half.z / static_cast<f32>(n[2]) };
                const f32 tall = std::abs(h.axes[0].y) * cell.x + std::abs(h.axes[1].y) * cell.y + std::abs(h.axes[2].y) * cell.z;
                const Vec3 faces = Vec3{ half.y * half.z, half.x * half.z, half.x * half.y } * (4.0f * wide / parts);  // each cell has its share of the whole face
                const u32 shape = static_cast<u32>(m_cellShapes.size());
                m_cellShapes.push_back({ { h.axes[0], h.axes[1], h.axes[2] }, faces, tall });
                for (u32 z = 0; z < n[2]; ++z) for (u32 y = 0; y < n[1]; ++y) for (u32 x = 0; x < n[0]; ++x)
                {
                    const auto away = [&](u32 q, int a) { return (2.0f * static_cast<f32>(q) + 1.0f) * cell[a] - half[a]; };
                    const Vec3 p = centre + h.out({ away(x, 0), away(y, 1), away(z, 2) });
                    const f32 u = std::clamp((p.x - box.min.x) / (std::max)(sx, 1e-3f), 0.0f, 1.0f) * static_cast<f32>(nx - 1), v = std::clamp((p.z - box.min.z) / (std::max)(sz, 1e-3f), 0.0f, 1.0f) * static_cast<f32>(nz - 1);
                    const u32 iu = (std::min)(static_cast<u32>(u), nx - 2), iv = (std::min)(static_cast<u32>(v), nz - 2);
                    const f32 fu = u - static_cast<f32>(iu), fv = v - static_cast<f32>(iv);
                    f32 sum = 0.0f, l = 0.0f, last = 0.0f;
                    Vec3 flow{};
                    const auto add = [&](u32 q, f32 f0) { if (w[q].wet) { sum += f0; l += w[q].level * f0; flow += w[q].flow * f0; last = (std::max)(last, w[q].depthOf); } };
                    add(iv * nx + iu, (1 - fu) * (1 - fv));
                    add(iv * nx + iu + 1, fu * (1 - fv));
                    add((iv + 1) * nx + iu, (1 - fu) * fv);
                    add((iv + 1) * nx + iu + 1, fu * fv);
                    if (sum < 1e-3f) continue;
                    Cell o{};
                    o.at     = p - m.x;
                    o.volume = volume / parts;
                    o.level  = static_cast<f32>(static_cast<f64>(l / sum) - anchor.y);
                    flow     = flow * (1.0f / sum);
                    const f32 deep = (std::max)(o.level - p.y, 0.0f);
                    o.rise   = flow.y;
                    o.flow   = flow * std::exp(-deep / (std::max)(last, 0.1f));
                    o.shape  = shape;
                    flows   |= flow.lengthSq() > 0.02f;
                    m_cells.push_back(o);
                }
            }
            f.last = static_cast<u32>(m_cells.size());
            f.drag = b.rb->waterDrag;
            if (f.last == f.first) continue;
            m_floating.push_back(f);
            if (flows) m_restless.push_back(i);
        }
    }

    // =====================================================================================
    // One small step
    // =====================================================================================
    void World::solveParts(f32 h, f32 past)
    {
        const auto speedAt = [&](const Mover& m, const Vec3& r) { return m.v + Vec3::cross(m.w, r); };
        const auto give = [&](Mover& m, const Vec3& r, const Vec3& p) { m.v += p * m.invMass; m.w += m.inv * Vec3::cross(r, p); };
        const auto softness = [&](const Mover& m, const Vec3& r, const Vec3& n) { return m.invMass + Vec3::dot(Vec3::cross(m.inv * Vec3::cross(r, n), r), n); };

        for (const Drive& d : m_drives)
        {
            Mover& m = m_movers[d.mover];
            const f32 v = m.v.length();
            const f32 drag = 0.5f * kAir * d.v->airDrag * v * m.invMass;
            m.v *= 1.0f / (1.0f + drag * h);
            // Stability control, as the brakes of one side do it: it turns no faster than it is steered.
            if (d.steady)
            {
                const f32 fast = d.v->speed, yaw = Vec3::dot(m.w, d.up), limit = 9.0f / (std::max)(std::abs(fast), 1.0f);
                const f32 wanted = std::clamp(fast * d.curve / (1.0f + fast * fast * 0.0011f), -limit, limit), over = yaw - wanted;
                if (over * yaw > 0.0f) m.w -= d.up * std::clamp(over * 6.0f * h, -2.0f * h, 2.0f * h);
            }
            // A differential that locks a little
            f32 power = 0.0f, spin = 0.0f;
            for (u32 i = d.first; i < d.last; ++i) { const f32 p = (std::max)(m_wheels[i].c->power, 0.0f); power += p; spin += p * m_wheels[i].c->spin; }
            if (power > 0.0f) for (u32 i = d.first; i < d.last; ++i) if (WheelComponent& c = *m_wheels[i].c; c.power > 0.0f) c.spin += (spin / power - c.spin) * std::clamp(d.v->differentialLock, 0.0f, 1.0f) * 0.5f;
        }

        for (Wheel& w : m_wheels)
        {
            const Mover& m = m_movers[w.mover];
            const Vec3 moved = m.d + Vec3::cross(m.t, w.at) - (w.other ? m_movers[w.other].d + Vec3::cross(m_movers[w.other].t, w.otherAt) : w.belt * past);
            w.now = w.touches ? w.lift - Vec3::dot(moved, w.normal) / (std::max)(Vec3::dot(w.normal, w.up), 0.35f) : -1e30f;
        }
        m_backwards = !m_backwards;  // or the wheels that are first would always win a little
        for (usize n = 0; n < m_wheels.size(); ++n)
        {
            Wheel& w = m_wheels[m_backwards ? m_wheels.size() - 1 - n : n];
            WheelComponent& c = *w.c;
            Mover& m = m_movers[w.mover];
            const f32 half = c.travel * 0.5f;
            f32 load = 0.0f;  // N s
            Vec3 v{};
            const auto speed = [&] { return speedAt(m, w.at) - (w.other ? speedAt(m_movers[w.other], w.otherAt) : w.belt); };
            const auto push = [&](const Vec3& p) { give(m, w.at, p); if (w.other) give(m_movers[w.other], w.otherAt, p * -1.0f); };
            const auto soft = [&](const Vec3& n) { return softness(m, w.at, n) + (w.other ? softness(m_movers[w.other], w.otherAt, n) : 0.0f); };
            if (w.now > -half)
            {
                v = speed();
                f32 stiff = w.stiff, force = w.weight + w.stiff * w.now;
                if (w.pair != kNone)
                    if (const VehicleComponent* d = bodies[w.body].rb ? vehicleAt(w.body) : nullptr) force += d->antiRoll * w.stiff * (w.now - (std::max)(m_wheels[w.pair].now, -half));
                if (w.now > half) { force += 14.0f * w.stiff * (w.now - half); stiff *= 15.0f; }  // the end of the travel
                const f32 damp = w.damp + h * stiff, vn = Vec3::dot(v, w.normal);
                load = (std::max)(h * (force - damp * vn) / (1.0f + h * damp * soft(w.normal)), 0.0f);
                push(w.normal * load);
            }
            const f32 limit = load * w.grip;
            // Torque and brakes; neither more than the tyre holds, if somebody watches over it
            const f32 room = (std::max)(limit * limit - w.side * w.side, 0.04f * limit * limit), holds = std::sqrt(room) * c.radius * 0.97f;
            f32 turn = w.torque * h, brake = (w.brake + w.hold) * h;
            if (std::abs(c.spin) > w.limit && c.spin * w.torque > 0.0f) turn = 0.0f;
            const f32 body = Vec3::dot(m.v, w.fwd);
            if (w.control)
            {
                const f32 slide = std::abs(c.spin * c.radius) - std::abs(body);
                if (slide > 0.05f * (std::max)(std::abs(body), 4.0f)) turn = std::clamp(turn, -holds, holds);
                // The rear ones keep a reserve: a car whose tail slides first turns round.
                if (std::abs(body) > 2.0f) brake = (std::min)(brake, holds * (std::abs(c.steerDegrees) > 0.1f ? 1.0f : 0.85f));
            }
            brake += w.lock * h + 0.012f * load * c.radius;
            c.spin += turn / w.inertia;
            w.side = 0.0f;
            if (limit <= 0.0f)
            {
                const f32 most = (w.brake * h + w.lock * h + w.hold * h) / w.inertia;
                c.spin -= std::clamp(c.spin, -most, most);
                continue;
            }
            const Vec3 fwd = Vec3::cross(w.axle, w.normal).normalized(), side = Vec3::cross(w.normal, fwd);
            v = speed();
            const f32 vf = Vec3::dot(v, fwd), vs = Vec3::dot(v, side), kf = soft(fwd), ks = soft(side), rr = c.radius * c.radius / w.inertia;
            f32 js = -vs / ks, jf = -vf / kf;
            // How much a tyre holds at this slip. A loaded one slips farther before it holds most: its stiffness grows slower than its load.
            const f32 peak = kPeak * std::sqrt(std::clamp(load / (h * w.weight), 0.25f, 4.0f));
            const auto hold = [&](f32 along) {
                const f32 fast = (std::max)(std::abs(vf), std::abs(c.spin * c.radius)), ratio = std::sqrt(along * along + vs * vs) / (std::max)(fast, 0.1f);
                const f32 curve = ratio < peak ? (std::max)(ratio / peak * (2.0f - ratio / peak), 0.02f) : 1.0f - (1.0f - c.slideGrip) * std::clamp((ratio - peak) / (4.0f * peak), 0.0f, 1.0f);
                return limit * (1.0f + (curve - 1.0f) * std::clamp((fast - 0.8f) * 0.25f, 0.0f, 1.0f));
            };
            // Does the brake hold the wheel still?
            const f32 most = hold(vf), stop = std::clamp(jf, -most, most);
            if (std::abs(w.inertia * c.spin - stop * c.radius) <= brake) { c.spin = 0.0f; w.locked = true; }
            else
            {
                c.spin -= std::copysign(brake / w.inertia, w.inertia * c.spin - stop * c.radius);  // all of it, against the way it will turn
                jf = (c.spin * c.radius - vf) / (kf + rr);
                w.locked = false;
            }
            const f32 all = std::sqrt(jf * jf + js * js), may = hold(c.spin * c.radius - vf);
            if (all > may)
            {
                // More than it holds: it pushes against the way it slips, and never further than to where nothing slips.
                const f32 sf = c.spin * c.radius - vf, slip = std::sqrt(sf * sf + vs * vs) + 1e-6f;
                jf = std::clamp(jf, -may * std::abs(sf) / slip, may * std::abs(sf) / slip);
                js = std::clamp(js, -may * std::abs(vs) / slip, may * std::abs(vs) / slip);
            }
            if (!w.locked) c.spin -= jf * c.radius / w.inertia;
            push(fwd * jf + side * js);
            w.side = js;
            w.carried += load;
            w.slid = (std::max)(w.slid, all > may ? std::sqrt((c.spin * c.radius - vf) * (c.spin * c.radius - vf) + vs * vs) : 0.0f);
        }

        // All wings of a body at once, (M + h K) dv = h F: one after the other, the first would always win a little, and the body would roll.
        for (usize first = 0; first < m_wings.size();)
        {
            usize last = first;
            while (last < m_wings.size() && m_wings[last].mover == m_wings[first].mover) ++last;
            Mover& m = m_movers[m_wings[first].mover];
            f32 k[6][6]{}, f[6]{};
            const f32 mass = 1.0f / m.invMass;
            const bool turns = m.inv.xx + m.inv.yy + m.inv.zz > 0.0f;
            const Sym3 heavy = turns ? m.inv.inverse() : Sym3{ mass * 1e6f, mass * 1e6f, mass * 1e6f };
            for (int i = 0; i < 3; ++i) k[i][i] = mass;
            k[3][3] = heavy.xx; k[4][4] = heavy.yy; k[5][5] = heavy.zz;
            k[3][4] = k[4][3] = heavy.xy; k[3][5] = k[5][3] = heavy.xz; k[4][5] = k[5][4] = heavy.yz;
            for (usize i = first; i < last; ++i)
            {
                Wing& w = m_wings[i];
                w.sum = {};
                w.stiff = 0.0f;
                const Vec3 v = speedAt(m, w.at);
                const f32 z = Vec3::dot(v, w.fwd), y = Vec3::dot(v, w.up), v2 = z * z + y * y;
                if (v2 < 1e-4f) continue;
                const f32 fast = std::sqrt(v2), attack = std::remainder(std::atan2(-y, z) + w.more, kTwoPi), stall = (std::max)(w.c->stallDegrees, 1.0f) * kDegToRad;
                const f32 beyond = std::clamp((std::abs(attack) - stall) / 0.14f, 0.0f, 1.0f), sn = std::sin(attack);
                const f32 thin = w.slope * std::clamp(attack, -stall, stall), plate = std::sin(2.0f * attack);
                const f32 lift = thin + (plate - thin) * beyond, drag = w.c->drag + (w.induced * thin * thin) * (1.0f - beyond) + 2.0f * sn * sn * beyond;
                const f32 q = 0.5f * w.density * v2 * w.area;
                const Vec3 up = (w.up * z - w.fwd * y) * (1.0f / fast), back = (w.up * y + w.fwd * z) * (-1.0f / fast);
                w.stiff     = 0.5f * w.density * fast * w.area * (w.slope + 2.0f);
                w.sum       = (up * lift + back * drag) * q;
                w.c->attack = attack * kRadToDeg;
                const Vec3 arm = Vec3::cross(w.at, w.up), turn = Vec3::cross(w.at, w.sum);
                const f32 row[6]{ w.up.x, w.up.y, w.up.z, arm.x, arm.y, arm.z };
                for (int a = 0; a < 3; ++a) { f[a] += h * w.sum[a]; f[a + 3] += h * turn[a]; }
                for (int a = 0; a < 6; ++a) for (int b = 0; b < 6; ++b) k[a][b] += h * w.stiff * row[a] * row[b];
            }
            f32 dv[6];
            if (solve6(k, f, dv))
            {
                const Vec3 a{ dv[0], dv[1], dv[2] }, b{ dv[3], dv[4], dv[5] };
                m.v += a;
                if (turns) m.w += b;
                for (usize i = first; i < last; ++i) { Wing& w = m_wings[i]; w.sum -= w.up * (w.stiff * Vec3::dot(a + Vec3::cross(b, w.at), w.up)); }
            }
            first = last;
        }

        for (const Pusher& p : m_pushers)
        {
            Mover& m = m_movers[p.mover];
            f32 force = p.force;
            if (p.top > 0.0f) force *= std::clamp(1.0f - Vec3::dot(speedAt(m, p.at), p.dir) * (force < 0.0f ? -1.0f : 1.0f) / p.top, 0.0f, 1.5f);
            give(m, p.at, p.dir * (force * h));
        }

        for (Floating& f : m_floating)
        {
            Mover& m = m_movers[f.mover];
            const f32 count = static_cast<f32>(f.last - f.first);
            f32 under = 0.0f, spring = 0.0f;
            for (u32 i = f.first; i < f.last; ++i)
            {
                Cell& c = m_cells[i];
                const f32 y = m.x.y + m.d.y + c.at.y + (m.t.z * c.at.x - m.t.x * c.at.z);
                c.wet  = std::clamp((c.level + c.rise * past - y) / (2.0f * (std::max)(m_cellShapes[c.shape].tall, 1e-3f)) + 0.5f, 0.0f, 1.0f);
                c.stiff = c.wet > 0.0f && c.wet < 1.0f ? kWater * f.g * c.volume / (2.0f * (std::max)(m_cellShapes[c.shape].tall, 1e-3f)) : 0.0f;  // N per m deeper
                under  += c.wet * c.volume;
                spring += c.stiff;
            }
            if (under <= 0.0f) { f.under = 0.0f; continue; }
            f.under = under;
            // The water around it has to move too. Without that a light box shoots out of it like a bullet.
            const f32 total = f.mass + 0.5f * kWater * under, heavy = f.mass / total;
            // What bobs makes waves, and they take its energy away: a quarter of the damping that would stop it at once.
            const f32 calm = spring > 0.0f ? 0.5f * std::sqrt(total / spring) + h : 0.0f, less = 1.0f / (1.0f + h * calm * spring / total);
            const Vec3 v0 = m.v, w0 = m.w;
            Vec3 push{}, twist{};
            for (u32 i = f.first; i < f.last; ++i)
            {
                const Cell& c = m_cells[i];
                if (c.wet <= 0.0f) continue;
                const CellShape& shape = m_cellShapes[c.shape];
                const Vec3 v = v0 + Vec3::cross(w0, c.at) - c.flow;
                Vec3 p{ 0, (kWater * f.g * c.volume * c.wet - c.stiff * calm * (v.y + c.flow.y - c.rise) * less) * heavy * h, 0 };
                for (int a = 0; a < 3; ++a)
                {
                    const f32 along = Vec3::dot(v, shape.axes[a]);
                    const f32 stiff = f.drag * shape.faces[a] * c.wet * (0.55f * kWater * std::abs(along) + 60.0f);
                    p -= shape.axes[a] * (h * stiff * along / (1.0f + h * stiff * count * m.invMass));
                }
                push  += p;
                twist += Vec3::cross(c.at, p);
            }
            push.y += f.mass * f.g * (1.0f - heavy) * h;
            m.v += push * m.invMass;
            // Turning in water is slow work, whatever shape it has
            m.w += (m.inv * twist) * heavy;
        }
    }

    // =====================================================================================
    // What can be seen and read afterwards
    // =====================================================================================
    const VehicleComponent* World::vehicleAt(u32 body) const
    {
        for (const Drive& d : m_drives) if (m_movers[d.mover].body == body) return d.v;
        return nullptr;
    }

    void World::showParts(f32 dt)
    {
        for (Wheel& w : m_wheels)
        {
            WheelComponent& c = *w.c;
            const Mover& m = m_movers[w.mover];
            const f32 half = c.travel * 0.5f;
            const f32 want = w.touches ? std::clamp(w.now, -half, half * 1.15f) : -half;
            c.lift += want < c.lift ? (std::max)(want - c.lift, -4.0f * dt) : want - c.lift;  // it falls no faster than a wheel does
            c.turn = std::remainder(c.turn + c.spin * dt, kTwoPi);
            c.load = w.carried / dt;
            c.slip = w.slid;
            c.contact = (anchor + DVec3(m.x + w.at)).toFloat();
            for (const Drive& d : m_drives) if (d.mover == w.mover) d.v->slip = (std::max)(d.v->slip, w.slid);
            const Quat body = bodies[w.body].rotation;                       // after the step; the parent turned with it
            const Quat base = bodies[w.body].rb->freezeRotation ? w.parentTurn : turnedBy(w.parentTurn, m.t);
            const Quat between = (base.conjugate() * body).normalized();     // from the body into the space of the parent
            const Quat roll = Quat::fromAxisAngle({ 0, 1, 0 }, c.angle) * Quat::fromAxisAngle({ 1, 0, 0 }, c.turn);
            w.tr->rotation = (between * roll * between.conjugate() * c.hubTurn).normalized();
            const Vec3 up = between.rotate({ 0, c.lift, 0 });
            w.tr->position = c.hub + DVec3(Vec3{ per(up.x, w.parentScale.x), per(up.y, w.parentScale.y), per(up.z, w.parentScale.z) });
        }
        for (Wing& w : m_wings) w.c->force = w.sum;
        for (const Floating& f : m_floating)
            for (const Drive& d : m_drives) if (d.mover == f.mover) d.v->wet = f.under > 0.0f;
    }

}
