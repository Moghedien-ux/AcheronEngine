#include <Acheron/Anim/Crowd.h>
#include <algorithm>
#include <cmath>
#include <utility>

namespace acheron::anim
{
    namespace
    {
        constexpr f32 kSwing = 25.0f;    // m/s^2: how strongly hands and feet of a walker change their way
        constexpr f32 kGoing = 1.4f;     // m/s: how fast a standing foot is left behind by a body whose pose stays
        constexpr f32 kUnseen = 0.2f;    // outside every view only the shadow may be seen
        constexpr f32 kLongest = 0.25f;  // s between poses
    }

    CrowdSettings& crowdSettings() noexcept { static CrowdSettings s; return s; }
    CrowdStats& crowdStats() noexcept { static CrowdStats s; return s; }

    CrowdView crowdView(const DVec3& position, const Vec3& forward, f32 fovDegrees, f32 width, f32 height) noexcept
    {
        const f32 t = std::tan(std::clamp(fovDegrees, 1.0f, 170.0f) * 0.5f * kDegToRad), aspect = height > 0.0f ? width / height : 1.0f;
        return { position, forward, 1.0f / std::sqrt(1.0f + t * t * (1.0f + aspect * aspect)), 0.5f * height / t };
    }

    void measureCrowd(CrowdMember& m, std::span<const CrowdView> views) noexcept
    {
        m.scale = m.pixels = 0.0f;
        for (const CrowdView& v : views)
        {
            const Vec3 d = (m.position - v.position).toFloat();
            const f32 away = d.length(), nearest = (std::max)(away - m.radius, 0.1f);
            // A sphere against a cone: how far its middle lies outside the rim
            const f32 along = Vec3::dot(d, v.forward), side = std::sqrt((std::max)(away * away - along * along, 0.0f));
            const bool seen = v.cosine <= -1.0f || side * v.cosine - along * std::sqrt((std::max)(1.0f - v.cosine * v.cosine, 0.0f)) < m.radius;
            m.scale = (std::max)(m.scale, v.pixels / nearest * (seen ? 1.0f : kUnseen));
        }
        m.pixels = m.scale * 2.0f * m.radius;
    }

    f32 planCrowd(std::span<CrowdMember> members, f32 dt, const CrowdSettings& settings)
    {
        const bool on = settings.enabled && dt > 0.0f;
        // Who follows whom: the first of those that are alike leads, so it stays the same one from frame to frame.
        static thread_local std::vector<std::pair<u64, u32>> table;
        u32 size = 16;
        while (size < members.size() * 2) size *= 2;
        table.assign(size, { 0ull, 0u });
        f32 whole = 0.0f;
        for (u32 i = 0; i < members.size(); ++i)
        {
            CrowdMember& m = members[i];
            m.pose = m.show = m.rays = 0.0f;
            m.follows = -1;
            m.nearer = 1.0f;
            if (m.whole || !on || m.scale <= 0.0f) { m.whole = true; whole += 1.0f; continue; }
            const f32 allowed = settings.error / m.scale;  // m
            m.pose = (std::min)(std::sqrt(8.0f * allowed / kSwing), kLongest);
            m.show = (std::min)(1.5f * allowed / kGoing, 0.1f);
            m.rays = (std::min)(4.0f * allowed / kGoing, 0.2f);  // light and shade of limbs a few pixels off
            if (m.alike == 0 || m.pixels > settings.shared) continue;
            u32 at = static_cast<u32>((m.alike * 0x9E3779B97F4A7C15ull) >> 32) & (size - 1);
            while (table[at].first != 0 && table[at].first != m.alike) at = (at + 1) & (size - 1);
            if (table[at].first == 0) { table[at] = { m.alike, i }; continue; }
            CrowdMember& leader = members[table[at].second];
            m.follows     = static_cast<i32>(table[at].second);
            leader.pose   = (std::min)(leader.pose, m.pose);
            leader.show   = (std::min)(leader.show, m.show);
            leader.rays   = (std::min)(leader.rays, m.rays);
            leader.nearer = (std::max)(leader.nearer, m.scale / leader.scale);
        }
        const auto due = [&](f32 stretch) {
            f32 sum = 0.0f;
            for (const CrowdMember& m : members) if (!m.whole && m.follows < 0) sum += (std::min)(dt / (std::max)(m.pose * stretch, dt), 1.0f);
            return sum;
        };
        f32 stretch = 1.0f;
        const f32 most = (std::max)(static_cast<f32>(settings.poses) - whole, 1.0f);
        if (on && due(1.0f) > most)
        {
            f32 low = 1.0f, high = 64.0f;
            for (i32 i = 0; i < 12; ++i) { const f32 mid = std::sqrt(low * high); (due(mid) > most ? low : high) = mid; }
            stretch = high;
        }
        for (CrowdMember& m : members)
        {
            if (m.whole || m.follows >= 0) continue;
            m.pose *= stretch;
            if (m.pose < dt * 1.5f) { m.pose = m.show = 0.0f; continue; }
            if (m.show < dt * 1.9f) m.show = 0.0f;  // every frame
            m.show = (std::min)(m.show, m.pose);
        }
        return stretch;
    }
}
