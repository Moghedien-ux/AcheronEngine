// T26.3: one air for everything. Shaders/World/Air.hlsli is the same, line for line.
#include <Acheron/World/Air.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <cmath>
#include <format>

namespace acheron::world
{
    namespace
    {
        constexpr f32 kGustSpeed = 1.3f;  // gusts come faster than the mean wind near the ground

        f32 hash(i32 x, i32 z, i32 cells) noexcept
        {
            const u32 ux = static_cast<u32>(x & (cells - 1)), uz = static_cast<u32>(z & (cells - 1));
            u32 h = ux * 747796405u + uz * 2891336453u + 277803737u;
            h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
            return static_cast<f32>(((h >> 22u) ^ h) >> 8u) * (1.0f / 16777216.0f);
        }
        f32 mix(f32 a, f32 b, f32 t) noexcept { return a + (b - a) * t; }
        f32 noise(f32 x, f32 z, f32 cell) noexcept
        {
            const f32 qx = x / cell, qz = z / cell, ix = std::floor(qx), iz = std::floor(qz), fx = qx - ix, fz = qz - iz;
            const f32 ux = fx * fx * (3.0f - 2.0f * fx), uz = fz * fz * (3.0f - 2.0f * fz);
            const i32 cx = static_cast<i32>(ix), cz = static_cast<i32>(iz), cells = static_cast<i32>(static_cast<f32>(kAirTile) / cell);
            return mix(mix(hash(cx, cz, cells), hash(cx + 1, cz, cells), ux), mix(hash(cx, cz + 1, cells), hash(cx + 1, cz + 1, cells), ux), uz);
        }
        f32 gustOf(f32 x, f32 z, const Vec2& way) noexcept
        {
            return std::clamp(0.05f + 0.70f * noise(x - way.x, z - way.y, 32.0f) + 0.32f * noise(x - way.x * 1.25f, z - way.y * 1.25f, 8.0f), 0.0f, 1.0f);
        }
        Vec3 pushOf(const AirPush& a, const Vec3& p) noexcept
        {
            const Vec3 to = a.center - p;
            const f32 l = to.length();
            if (l >= a.radius) return {};
            f32 share = 1.0f - a.falloff * l / a.radius;
            if (a.box != 0)
            {
                const f32 x = std::abs(Vec3::dot(to, a.side[0].xyz())), y = std::abs(Vec3::dot(to, a.side[1].xyz())), z = std::abs(Vec3::dot(to, a.side[2].xyz()));
                const f32 most = (std::max)({ x, y, z });
                if (most >= 1.0f) return {};
                share = 1.0f - a.falloff * most;
            }
            Vec3 dir = a.way;
            if (a.kind == AirPushKind::Pull) dir = to / (std::max)(l, 0.05f);
            else if (a.kind == AirPushKind::Whirl) { const Vec3 around = Vec3::cross(a.way, -to); const f32 r = around.length(); dir = r > 1e-4f ? around / r : Vec3{}; }
            else if (a.kind == AirPushKind::Blast)
            {
                dir = -to / (std::max)(l, 0.05f);
                const f32 behind = a.front - l;
                share *= std::clamp(behind / 1.5f, 0.0f, 1.0f) * std::clamp(1.0f - behind / 12.0f, 0.0f, 1.0f);
            }
            return dir * (a.speed * share);
        }
    }

    void AirNow::step(const Vec3& now, f32 dt)
    {
        wind = now;
        constexpr f32 kWrap = static_cast<f32>(kAirTile) * 4.0f;
        way.x = std::fmod(way.x + now.x * kGustSpeed * dt, kWrap);
        way.y = std::fmod(way.y + now.z * kGustSpeed * dt, kWrap);
    }

    void AirNow::limit(const Vec3& eye)
    {
        if (pushes.size() <= kMaxAirPushes) return;
        const auto far1 = [&](const AirPush& a) { return (a.center - eye).length() - a.radius; };
        std::ranges::nth_element(pushes, pushes.begin() + kMaxAirPushes, [&](const AirPush& a, const AirPush& b) { return far1(a) < far1(b); });
        pushes.resize(kMaxAirPushes);
    }

    f32 airGust(const AirNow& air, f32 x, f32 z) noexcept { return gustOf(x, z, air.way); }

    Vec3 airAt(const AirNow& air, const Vec3& p, const Vec3& origin) noexcept
    {
        Vec3 out = air.wind;
        if (const f32 speed = std::sqrt(air.wind.x * air.wind.x + air.wind.z * air.wind.z); speed >= 1e-3f)
        {
            const f32 dx = air.wind.x / speed, dz = air.wind.z / speed, x = p.x + origin.x, z = p.z + origin.z;
            const f32 gust = gustOf(x, z, air.way), swirl = airSwirl(air, x, z), on = 0.35f + 1.15f * gust;
            out = { (dx * on - dz * swirl) * speed, air.wind.y, (dz * on + dx * swirl) * speed };
        }
        return out + airPushes(air, p);
    }

    f32 airSwirl(const AirNow& air, f32 x, f32 z) noexcept { return 0.6f * (noise(x - air.way.x * 0.75f, z - air.way.y * 0.75f, 16.0f) - 0.5f); }

    Vec3 airPushes(const AirNow& air, const Vec3& p) noexcept
    {
        Vec3 out{};
        for (const AirPush& a : air.pushes) out += pushOf(a, p);
        return out;
    }

    void updateAir(Scene& scene, const Vec3& wind, const DVec3& eye, f32 dt)
    {
        AirNow& air = scene.air();
        air.shared = true;
        air.step(wind, dt);
        air.pushes.clear();
        ecs::Registry& reg = scene.registry();
        const Vec3 at = eye.toFloat();
        const auto near1 = [&](const Vec3& p, f32 radius) { return (p - at).lengthSq() < (120.0f + radius) * (120.0f + radius); };
        reg.each<ForceZoneComponent, ColliderComponent, TransformComponent>([&](ecs::EntityId, const ForceZoneComponent& z, const ColliderComponent& c, const TransformComponent& t) {
            if (!z.enabled || !c.isTrigger || z.airSpeed == 0.0f) return;
            AirPush p;
            p.center = t.world.transformPoint(c.offset);
            const Vec3 x = t.world.transformVector({ 1, 0, 0 }), y = t.world.transformVector({ 0, 1, 0 }), w = t.world.transformVector({ 0, 0, 1 });
            const f32 scale = (std::max)({ x.length(), y.length(), w.length(), 1e-4f });
            if (c.shape == ColliderShape::Sphere) p.radius = c.radius * scale;
            else  // a capsule is a box here, and so are hull and mesh, with the size of the collider
            {
                const Vec3 h = c.shape == ColliderShape::Capsule ? Vec3{ c.radius, c.height * 0.5f, c.radius } : c.halfExtents;
                p.box = 1;
                const auto side = [](const Vec3& a, f32 half) { const f32 l = (std::max)(a.length() * half, 1e-3f); return Vec4(a.normalized() / l, 0.0f); };
                p.side[0] = side(x, h.x); p.side[1] = side(y, h.y); p.side[2] = side(w, h.z);
                p.radius = Vec3{ h.x * x.length(), h.y * y.length(), h.z * w.length() }.length() + 0.01f;
            }
            p.way     = t.world.transformVector(z.direction).normalized();
            p.speed   = (z.strength < 0.0f ? -1.0f : 1.0f) * (z.airSpeed > 0.0f ? z.airSpeed : std::abs(z.strength) * 0.6f);
            p.falloff = std::clamp(z.falloff, 0.0f, 1.0f);
            p.kind    = z.kind == ForceZoneKind::Pull ? AirPushKind::Pull : z.kind == ForceZoneKind::Whirl ? AirPushKind::Whirl : AirPushKind::Wind;
            if (near1(p.center, p.radius)) air.pushes.push_back(p);
        });
        for (AirBlast& b : air.blasts)
        {
            b.front += 45.0f * dt;
            AirPush p;
            p.center = b.at.toFloat(); p.radius = b.radius; p.speed = b.speed; p.front = b.front; p.kind = AirPushKind::Blast;
            if (near1(p.center, p.radius)) air.pushes.push_back(p);
        }
        std::erase_if(air.blasts, [](const AirBlast& b) { return b.front > b.radius + 12.0f; });
        // What is fast drags the air along behind it.
        const auto wake = [&](const DVec3& where, const Vec3& v, f32 size, f32 share) {
            const f32 speed = v.length();
            if (speed < 5.0f || !near1(where.toFloat(), size)) return;
            AirPush p;
            p.way = v / speed; p.center = where.toFloat() - p.way * size; p.radius = 1.0f + 2.0f * size; p.speed = (std::min)(speed * share, 25.0f);
            air.pushes.push_back(p);
        };
        reg.each<RigidBodyComponent, TransformComponent>([&](ecs::EntityId e, const RigidBodyComponent& b, const TransformComponent& t) {
            if (b.bodyType == RigidBodyType::Static || b.sleeping) return;
            const auto* c = reg.tryGet<ColliderComponent>(e);
            const f32 size = !c ? 0.5f : c->shape == ColliderShape::Box ? (std::max)({ c->halfExtents.x, c->halfExtents.y, c->halfExtents.z }) : (std::max)(c->radius, 0.1f);
            wake(t.worldPosition, b.linearVelocity, std::clamp(size, 0.2f, 6.0f), 0.5f);
        });
        // Not characters: their capes and hair hang exactly where the wake would be, and they already feel how fast they go.
        air.limit(at);
    }

    std::string checkAir()
    {
        AirNow air;
        const Vec3 wind{ 6.0f, 0.0f, 8.0f };  // 10 m/s
        air.step(wind, 1.0f / 60.0f);
        // ---- its strength on average, and that it is not the same everywhere ----
        Vec3 sum{};
        f32 least = 1e9f, most = 0.0f;
        for (i32 i = 0; i < 4096; ++i)
        {
            const Vec3 v = airAt(air, { static_cast<f32>(i % 64) * 9.7f, 1.0f, static_cast<f32>(i / 64) * 9.7f });
            sum += v; least = (std::min)(least, v.length()); most = (std::max)(most, v.length());
        }
        const f32 mean = (sum / 4096.0f).length();
        if (mean < 8.5f || mean > 11.5f || least > 7.0f || most < 13.0f) return std::format("a wind of 10 m/s is {} on average, {} to {}", mean, least, most);
        // ---- a gust travels downwind: what is here is 13 m/s x 2 s further then ----
        f32 here = 0.0f, still = 0.0f;
        AirNow later = air;
        for (i32 i = 0; i < 120; ++i) later.step(wind, 1.0f / 60.0f);
        for (i32 i = 0; i < 400; ++i)
        {
            const f32 x = static_cast<f32>(i % 20) * 31.0f, z = static_cast<f32>(i / 20) * 31.0f, now = airGust(air, x, z);
            here += std::abs(airGust(later, x + 0.6f * 26.0f, z + 0.8f * 26.0f) - now);
            still += std::abs(airGust(later, x, z) - now);
        }
        if (here > still * 0.6f) return std::format("gusts do not travel with the wind: {} against {}", here / 400.0f, still / 400.0f);
        // ---- no jump: where the tile ends, when the way wraps, when the wind changes ----
        for (i32 i = 0; i < 50; ++i)
            if (const f32 z = static_cast<f32>(i) * 81.3f; std::abs(airGust(air, 4095.99f, z) - airGust(air, 0.0f, z)) > 0.01f) return "the gusts do not fit together where they repeat";
        AirNow wrap;
        wrap.way = { 16383.9f, 5.0f };
        const f32 before = airGust(wrap, 100.0f, 50.0f);
        wrap.step({ 9.0f, 0.0f, 0.0f }, 1.0f / 60.0f);
        if (wrap.way.x > 1.0f || std::abs(airGust(wrap, 100.0f, 50.0f) - before) > 0.05f) return "the gusts jump when their way wraps";
        const Vec3 a = airAt(air, { 5, 1, 5 });
        AirNow turned = air;
        turned.step(wind * 1.01f, 0.0f);
        if ((airAt(turned, { 5, 1, 5 }) - a).length() > 0.3f) return "the air jumps when the wind changes a little";
        // ---- pushes ----
        AirNow calm;
        const auto one = [&](AirPush p, const Vec3& at) { calm.pushes = { p }; return airAt(calm, at); };
        const auto near1 = [](const Vec3& x, const Vec3& y) { return (x - y).length() < 1e-3f; };
        if (!near1(one({ { 0, 0, 0 }, 10, { 1, 0, 0 }, 8, 0 }, { 0, 0, 9 }), { 8, 0, 0 }) || !near1(one({ { 0, 0, 0 }, 10, { 1, 0, 0 }, 8, 0 }, { 0, 0, 11 }), {}) ||
            !near1(one({ { 0, 0, 0 }, 10, { 1, 0, 0 }, 8, 1 }, { 0, 0, 5 }), { 4, 0, 0 })) return "a wind zone does not blow as it says";
        AirPush box{ { 0, 0, 0 }, 10, { 0, 1, 0 }, 8, 0.5f };
        box.box = 1; box.side[0] = Vec4(0, 0, 1.0f / 4, 0); box.side[1] = Vec4(0, 1.0f / 2, 0, 0); box.side[2] = Vec4(1.0f, 0, 0, 0);  // turned: 4 m along z, 1 m along x
        if (!near1(one(box, { 0, 0, 3.9f }), { 0, 8 * (1 - 0.5f * 0.975f), 0 }) || !near1(one(box, { 1.1f, 0, 0 }), {}) || !near1(one(box, { 0, 2.1f, 0 }), {})) return "a zone that is a box does not blow in its box";
        if (!near1(one({ { 0, 0, 0 }, 10, {}, 8, 0, 0, AirPushKind::Pull }, { 5, 0, 0 }), { -8, 0, 0 })) return "a pull does not pull";
        if (const Vec3 v = one({ { 0, 0, 0 }, 10, { 0, 1, 0 }, 8, 0, 0, AirPushKind::Whirl }, { 5, 0, 0 }); std::abs(v.x) > 1e-3f || std::abs(std::abs(v.z) - 8.0f) > 1e-3f) return "a whirl does not turn";
        const auto blast = [&](f32 front) { return one({ { 0, 0, 0 }, 20, {}, 30, 0, front, AirPushKind::Blast }, { 10, 0, 0 }).x; };
        if (blast(9.0f) != 0.0f || !(blast(11.5f) > 25.0f) || !(blast(16.0f) > 5.0f && blast(16.0f) < 20.0f) || blast(22.1f) != 0.0f) return "a blast does not pass by like a wave";
        for (u32 i = 0; i < 100; ++i) calm.pushes.push_back({ { static_cast<f32>(i) * 10.0f, 0, 0 }, 1 });
        calm.limit({ 500, 0, 0 });
        if (calm.pushes.size() != kMaxAirPushes || std::ranges::any_of(calm.pushes, [](const AirPush& p) { return std::abs(p.center.x - 500.0f) > 170.0f; })) return "too many pushes: the nearest ones do not stay";
        // ---- what the scene makes of it: a turned zone, one only for bodies, a blast that ends, something fast ----
        Scene scene;
        const auto zone = [&](const DVec3& at, f32 airSpeed) {
            const ecs::EntityId e = scene.createEntity("Zone");
            auto& t = scene.registry().get<TransformComponent>(e);
            t.position = at.toFloat();
            t.rotation = Quat::fromAxisAngle({ 0, 0, 1 }, 1.57079633f);
            auto& c = scene.registry().emplace<ColliderComponent>(e);
            c.isTrigger = true; c.halfExtents = { 3, 1, 2 };  // turned: 1 m along x, 3 m up
            auto& z = scene.registry().emplace<ForceZoneComponent>(e);
            z.strength = 20.0f; z.airSpeed = airSpeed;  // up in its own space: to -x
        };
        zone({ 0, 0, 0 }, -1.0f);
        zone({ 10, 0, 0 }, 0.0f);
        const ecs::EntityId ball = scene.createEntity("Ball");
        scene.registry().get<TransformComponent>(ball).position = { 0, 0, 30 };
        scene.registry().emplace<ColliderComponent>(ball).shape = ColliderShape::Sphere;
        scene.registry().emplace<RigidBodyComponent>(ball).linearVelocity = { 20, 0, 0 };
        scene.updateTransforms();
        scene.air().blasts.push_back({ { 0, 0, -40 }, 10.0f, 20.0f });
        updateAir(scene, {}, {}, 0.1f);  // its wave is 4.5 m from its middle
        const AirNow& in = scene.air();
        if (!near1(airAt(in, { 0, 2.5f, 0 }), { -12, 0, 0 }) || !near1(airAt(in, { 2.5f, 0, 0 }), {}) || !near1(airAt(in, { 10, 0, 0 }), {})) return "force zones do not reach the air as they stand";
        if (airAt(in, { -0.6f, 0, 30 }).x < 5.0f) return "what is fast does not drag the air along";
        if (airAt(in, { 2, 0, -40 }).x < 5.0f) return "a blast of the scene does not blow";
        for (i32 i = 0; i < 6; ++i) updateAir(scene, {}, {}, 0.1f);
        if (!in.blasts.empty() || in.pushes.size() != 2) return "a blast does not end";
        return {};
    }
}
