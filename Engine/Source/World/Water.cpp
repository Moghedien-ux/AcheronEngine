// T25.2: water for the physics. The sea is drawn from about 9,000 waves (Ocean.hlsl); here the largest of them are added up, four at a time,
// longest first in effect: everything above some 5 m of length. What is left out is short chop of up to 10 cm (one sigma), which lifts no boat.

#include <Acheron/World/Water.h>
#include <Acheron/World/LargeTerrain.h>
#include <algorithm>
#include <cmath>
#include <emmintrin.h>
#include <format>

namespace acheron::world
{
    namespace
    {
        constexpr f32 kTau = 6.28318530718f;
        constexpr f32 kLeftOut = 0.012f;  // m, one sigma
        constexpr u32 kMostWaves = 640;

        u32 mix(u32 n) { n ^= n >> 16; n *= 0x7feb352du; n ^= n >> 15; return n * 0x846ca68bu; }  // as the shader does

        // Sine and cosine of four angles given in turns, to 2e-6.
        void sinCos(__m128 turns, __m128& s, __m128& c)
        {
            const __m128 near_ = _mm_cvtepi32_ps(_mm_cvtps_epi32(turns));
            const __m128 x = _mm_sub_ps(turns, near_);  // -0.5 .. 0.5
            const auto sine = [](__m128 t) {
                // 1/4 - |1/4 - |t||: folded into the first quarter, odd in t
                const __m128 sign = _mm_and_ps(t, _mm_set1_ps(-0.0f)), a = _mm_andnot_ps(_mm_set1_ps(-0.0f), t);
                const __m128 f = _mm_min_ps(a, _mm_sub_ps(_mm_set1_ps(0.5f), a));
                const __m128 q = _mm_mul_ps(f, f);
                __m128 p = _mm_add_ps(_mm_set1_ps(81.3719102f), _mm_mul_ps(q, _mm_set1_ps(-71.3151977f)));
                p = _mm_add_ps(_mm_set1_ps(-41.3379823f), _mm_mul_ps(q, p));
                p = _mm_add_ps(_mm_set1_ps(6.2831695f), _mm_mul_ps(q, p));
                return _mm_or_ps(_mm_mul_ps(f, p), sign);
            };
            s = sine(x);
            __m128 y = _mm_add_ps(x, _mm_set1_ps(0.25f));
            y = _mm_sub_ps(y, _mm_and_ps(_mm_cmpgt_ps(y, _mm_set1_ps(0.5f)), _mm_set1_ps(1.0f)));
            c = sine(y);
        }
        f32 sum(__m128 v) { alignas(16) f32 a[4]; _mm_store_ps(a, v); return a[0] + a[1] + a[2] + a[3]; }
    }

    void WaterField::makeWaves(const OceanComponent& o)
    {
        struct One { f32 kx, kz, dx, dz, amp, phase, omega; u32 domain; };
        std::vector<One> all;
        const f32 u = std::cos(o.heading * kTau / 360), v = std::sin(o.heading * kTau / 360), speed = std::clamp(o.wind, 0.0f, 30.0f), chop = std::clamp(o.choppiness, 0.0f, 2.0f);
        f32 rest = 0.0f;
        for (u32 c = 0; c < 3; ++c)
        {
            m_domain[c] = o.domain(static_cast<int>(c));
            const f32 dk = kTau / m_domain[c];
            for (i32 j = -48; j <= 48; ++j)
                for (i32 i = -48; i <= 48; ++i)
                {
                    const f32 a = static_cast<f32>(i), b = static_cast<f32>(j), along = a * u + b * v, r = std::sqrt(a * a + b * b);
                    if (along <= 0 || r > 48 || (c && r <= 7)) continue;
                    const f32 w = r * dk, q = 9.81f / (w * (std::max)(0.01f, speed * speed));
                    const f32 amp = 0.084f * (std::min)(speed / 7, 1.0f) * dk * (along / r) * std::exp(-0.5f * q * q) / (w * w);
                    if (amp < 1e-6f) continue;
                    const f32 rnd = static_cast<f32>(mix(static_cast<u32>((i + 64) + (j + 64) * 128) + c * 16384u) & 65535u) / 65536.0f;
                    all.push_back({ a, b, a / r * chop, b / r * chop, amp, rnd, std::sqrt(9.81f * w) / kTau, c });
                    rest += amp * amp * 0.5f;
                }
        }
        std::sort(all.begin(), all.end(), [](const One& a, const One& b) { return a.amp > b.amp; });
        usize keep = 0;
        while (keep < all.size() && keep < kMostWaves && rest > kLeftOut * kLeftOut) { rest -= all[keep].amp * all[keep].amp * 0.5f; ++keep; }
        all.resize(keep);
        while (all.size() & 3u) all.push_back({ 0, 0, 0, 0, 0, 0, 0, 0 });
        m_waves.assign(all.size() / 4, {});
        f32 height = 0.0f;
        for (usize i = 0; i < all.size(); ++i)
        {
            Wave4& w = m_waves[i / 4];
            const One& one = all[i];
            const usize k = i & 3u;
            w.kx[k] = one.kx; w.kz[k] = one.kz; w.dx[k] = one.dx; w.dz[k] = one.dz; w.amp[k] = one.amp; w.phase[k] = one.phase; w.omega[k] = one.omega; w.domain[k] = one.domain;
            height += one.amp * one.amp * 0.5f;
        }
        m_highest = o.seaLevel + 5.0f * std::sqrt(height) + 0.1f;  // five sigma
    }

    void WaterField::update(Scene& scene, f64 seconds)
    {
        m_seconds = static_cast<f32>(seconds);
        const bool before = m_sea;
        m_sea = false;
        f32 highest = -1e30f;
        scene.registry().each<OceanComponent>([&](EntityId, OceanComponent& o) {
            if (m_sea) return;
            m_sea = true;
            const f32 now[8]{ o.seaLevel, o.wind, o.heading, o.choppiness, o.swell, o.waves, o.ripples, 1.0f };
            if (!before || !std::equal(now, now + 8, m_made)) { std::copy(now, now + 8, m_made); m_seaLevel = o.seaLevel; makeWaves(o); }
            highest = o.seaLevel;
        });
        f32 inland = -1e30f;
        m_lakes.clear();
        scene.registry().each<LakeComponent>([&](EntityId e, LakeComponent& l) {
            const DVec3 p = scene.transform(e).worldPosition;
            m_lakes.push_back({ p, static_cast<f32>(p.y) + l.level, std::clamp(l.radius, 2.0f, 500.0f), l.depth });
            inland = (std::max)(inland, m_lakes.back().level);
        });
        usize count = 0;
        scene.registry().each<RiverComponent>([&](EntityId e, RiverComponent& r) {
            if (m_rivers.size() <= count) m_rivers.emplace_back();
            River& river = m_rivers[count++];
            u64 hash = 1469598103934665603ull;
            const auto eat = [&](const void* p, usize n) { for (usize i = 0; i < n; ++i) hash = (hash ^ static_cast<const u8*>(p)[i]) * 1099511628211ull; };
            eat(&e, sizeof(e));
            eat(&r.width, sizeof(r.width));
            for (const EntityId c : scene.childrenOf(e)) { const TransformComponent& t = scene.transform(c); eat(&t.worldPosition, sizeof(DVec3)); eat(&t.scale.x, sizeof(f32)); }
            river.speed = r.speed;
            river.depth = r.depth;
            if (hash != river.made)
            {
                river.made   = hash;
                river.origin = scene.transform(e).worldPosition;
                waterCurve(scene, e, river.origin, m_knots, river.points);
                river.boxes.clear();
                for (usize i = 0; i + 1 < river.points.size(); i += 32)
                {
                    River::Box b{ 1e30f, 1e30f, -1e30f, -1e30f };
                    for (usize k = i; k <= (std::min)(i + 32, river.points.size() - 1); ++k)
                    {
                        const Vec4& p = river.points[k];
                        b = { (std::min)(b.x0, p.x - p.w), (std::min)(b.z0, p.z - p.w), (std::max)(b.x1, p.x + p.w), (std::max)(b.z1, p.z + p.w) };
                    }
                    river.boxes.push_back(b);
                }
            }
            for (const Vec4& p : river.points) inland = (std::max)(inland, static_cast<f32>(river.origin.y) + p.y);
        });
        m_rivers.resize(count);
        if (m_sea) { f32 height = 0.0f; for (const Wave4& w : m_waves) for (const f32 a : w.amp) height += a * a * 0.5f; highest += 5.0f * std::sqrt(height) + 0.1f; }
        m_highest = (std::max)(highest, inland);
    }

    void WaterField::wave(f64 x, f64 z, Vec3& moved, Vec3& speed) const
    {
        f32 px[3], pz[3];
        for (u32 c = 0; c < 3; ++c)
        {
            px[c] = static_cast<f32>(std::remainder(x, static_cast<f64>(m_domain[c])) / m_domain[c]);
            pz[c] = static_cast<f32>(std::remainder(z, static_cast<f64>(m_domain[c])) / m_domain[c]);
        }
        const __m128 t = _mm_set1_ps(m_seconds);
        __m128 mx = _mm_setzero_ps(), my = mx, mz = mx, vx = mx, vy = mx, vz = mx;
        for (const Wave4& w : m_waves)
        {
            const __m128 x4 = _mm_setr_ps(px[w.domain[0]], px[w.domain[1]], px[w.domain[2]], px[w.domain[3]]), z4 = _mm_setr_ps(pz[w.domain[0]], pz[w.domain[1]], pz[w.domain[2]], pz[w.domain[3]]);
            const __m128 omega = _mm_loadu_ps(w.omega), amp = _mm_loadu_ps(w.amp), dx = _mm_loadu_ps(w.dx), dz = _mm_loadu_ps(w.dz);
            // The turns of the time are taken off alone, or the fine part of the place is lost in them.
            const __m128 all = _mm_mul_ps(omega, t);
            const __m128 late = _mm_sub_ps(all, _mm_cvtepi32_ps(_mm_cvtps_epi32(all)));
            const __m128 turns = _mm_sub_ps(_mm_add_ps(_mm_loadu_ps(w.phase), _mm_add_ps(_mm_mul_ps(_mm_loadu_ps(w.kx), x4), _mm_mul_ps(_mm_loadu_ps(w.kz), z4))), late);
            __m128 s, c;
            sinCos(turns, s, c);
            s = _mm_mul_ps(s, amp);
            c = _mm_mul_ps(c, amp);
            mx = _mm_sub_ps(mx, _mm_mul_ps(dx, s));
            my = _mm_add_ps(my, c);
            mz = _mm_sub_ps(mz, _mm_mul_ps(dz, s));
            const __m128 fast = _mm_mul_ps(omega, _mm_set1_ps(kTau));
            vx = _mm_add_ps(vx, _mm_mul_ps(_mm_mul_ps(dx, c), fast));
            vy = _mm_add_ps(vy, _mm_mul_ps(s, fast));
            vz = _mm_add_ps(vz, _mm_mul_ps(_mm_mul_ps(dz, c), fast));
        }
        moved = { sum(mx), sum(my), sum(mz) };
        speed = { sum(vx), sum(vy), sum(vz) };
    }

    void WaterField::sample(std::span<const DVec3> at, WaterPoint* out) const
    {
        for (usize n = 0; n < at.size(); ++n)
        {
            const DVec3& p = at[n];
            WaterPoint& o = out[n];
            o = {};
            for (const Lake& l : m_lakes)
            {
                const f64 dx = p.x - l.at.x, dz = p.z - l.at.z;
                if (dx * dx + dz * dz > static_cast<f64>(l.radius) * l.radius || p.y < l.level - l.depth - 2.0f || (o.wet && o.level > l.level)) continue;
                o = { true, l.level, {}, 1.0f };
            }
            for (const River& r : m_rivers)
            {
                const Vec3 q = (p - r.origin).toFloat();
                f32 nearest = 1.0f;  // of the half width
                for (usize b = 0; b < r.boxes.size(); ++b)
                {
                    const River::Box& box = r.boxes[b];
                    if (q.x < box.x0 || q.x > box.x1 || q.z < box.z0 || q.z > box.z1) continue;
                    for (usize i = b * 32; i < (std::min)(b * 32 + 32, r.points.size() - 1); ++i)
                    {
                        const Vec4 &a = r.points[i], &c = r.points[i + 1];
                        const f32 dx = c.x - a.x, dz = c.z - a.z, l2 = (std::max)(dx * dx + dz * dz, 1e-6f);
                        const f32 t = std::clamp(((q.x - a.x) * dx + (q.z - a.z) * dz) / l2, 0.0f, 1.0f);
                        const f32 x = q.x - a.x - dx * t, z = q.z - a.z - dz * t, half = a.w + (c.w - a.w) * t, off = std::sqrt(x * x + z * z) / (std::max)(half, 0.01f);
                        const f32 level = static_cast<f32>(r.origin.y) + a.y + (c.y - a.y) * t;
                        if (off >= nearest || p.y < level - r.depth - 2.0f || (o.wet && o.level > level + 0.5f)) continue;
                        nearest = off;
                        const f32 l = std::sqrt(l2), fall = (a.y - c.y) / l;
                        const f32 quick = r.speed * (1.0f + (std::min)((std::max)(fall, 0.0f) * 8.0f, 3.0f)) * (1.0f - off * off);  // slower at the banks
                        o = { true, level, Vec3{ dx / l * quick, -fall * quick, dz / l * quick }, 100.0f };
                    }
                }
            }
            if (m_sea && !(o.wet && o.level > m_seaLevel + 0.5f))
            {
                o = { true, m_seaLevel, {}, 1.0f };
                if (p.y > m_highest + 200.0f) continue;
                // The place in the calm sea that a wave has brought here (as in OceanComponent::waveHeight)
                Vec3 moved{}, speed{};
                for (u32 step = 0; step < 3; ++step)
                {
                    const f64 a = p.x - moved.x, b = p.z - moved.z, u = std::remainder(a, 4096.0) * kTau / 4096, v = std::remainder(b, 4096.0) * kTau / 4096;
                    wave(a + 3 * std::sin(v * 13 + std::sin(u * 23)) + 0.6 * std::sin(u * 59 + v * 31), b + 3 * std::sin(u * 17 + std::sin(v * 23)) + 0.6 * std::sin(v * 59 + u * 31), moved, speed);
                }
                o.level  += moved.y;
                o.flow    = speed;
                o.depthOf = 4.0f;
            }
        }
    }

    std::string checkWater()
    {
        for (const f32 wind : { 4.0f, 10.0f, 20.0f })
        {
            Scene s;
            OceanComponent& o = s.registry().emplace<OceanComponent>(s.createEntity("Sea"));
            o.wind     = wind;
            o.seaLevel = 3.0f;
            WaterField f;
            f64 square = 0.0, all = 0.0;
            f32 worst = 0.0f, rise = 0.0f;
            constexpr u32 kPoints = 24;
            for (u32 i = 0; i < kPoints; ++i)
            {
                const DVec3 p{ 137.3 * i - 900.0, 3.0, 61.7 * i * (i & 1 ? -1 : 1) + 5000.0 };
                const f32 t = 11.0f * static_cast<f32>(i);
                f.update(s, t);
                const WaterPoint w = f.sample(p);
                const f32 right = o.waveHeight(p.x, p.z, t), d = w.level - right;
                square += static_cast<f64>(d) * d;
                all += static_cast<f64>(right - 3.0f) * (right - 3.0f);
                worst = (std::max)(worst, std::abs(d));
                if (!w.wet || right > f.highest()) return "the sea is higher than it can be";
                f.update(s, t + 0.02f);
                const f32 up = (f.sample(p + DVec3(w.flow * 0.02f)).level - w.level) / 0.02f;  // a cork that goes with the water
                rise = (std::max)(rise, std::abs(up - w.flow.y));
            }
            if (std::sqrt(square / kPoints) > 0.12 || worst > 0.35f || rise > 0.6f) return std::format("wind {}: waves of {:.2f} m differ by {:.3f} m, {:.3f} at most, and rise by {:.2f} m/s otherwise ({} waves)", wind, std::sqrt(all / kPoints), std::sqrt(square / kPoints), worst, rise, f.waves());
        }
        Scene s;
        const EntityId river = s.createEntity("River");
        RiverComponent& r = s.registry().emplace<RiverComponent>(river);
        r.width = 8.0f;
        r.speed = 2.0f;
        for (u32 i = 0; i < 5; ++i) s.transform(s.createEntity("Knot", river)).position = { 10.0 * i, 5.0 - 0.2 * i, i & 1 ? 3.0 : 0.0 };
        const EntityId lake = s.createEntity("Lake");
        s.registry().emplace<LakeComponent>(lake).level = 1.0f;
        s.transform(lake).position = { 100, 7, 0 };
        s.updateTransforms();
        WaterField f;
        f.update(s, 0.0);
        const WaterPoint mid = f.sample({ 20, 4, 0 }), dry = f.sample({ 20, 4, 9 }), pool = f.sample({ 110, 7, 5 }), far_ = f.sample({ 125, 7, 0 }), under = f.sample({ 20, -4, 0 });
        if (!mid.wet || std::abs(mid.level - 4.6f) > 0.05f || mid.flow.x < 1.7f) return std::format("the river stands at {:.2f} and flows with {:.2f} m/s", mid.level, mid.flow.x);
        if (dry.wet || far_.wet || under.wet || !pool.wet || std::abs(pool.level - 8.0f) > 1e-3f) return "a lake or a river ends at the wrong place";
        return {};
    }
}
