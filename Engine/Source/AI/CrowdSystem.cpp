#include <Acheron/AI/CrowdSystem.h>

#include <algorithm>
#include <cmath>

namespace acheron
{
    namespace
    {
        f32 nextRand(u32& s) noexcept
        {
            s = s * 1664525u + 1013904223u;
            return static_cast<f32>(s >> 8) * (1.0f / 16777216.0f);
        }
    }

    void CrowdSystem::assignTarget(CrowdAgent& a) noexcept
    {
        a.target = Vec3(m_center.x + (nextRand(m_seed) * 2.0f - 1.0f) * m_spread,
                        m_center.y,
                        m_center.z + (nextRand(m_seed) * 2.0f - 1.0f) * m_spread);
    }

    void CrowdSystem::spawn(u32 count, const Vec3& center, f32 spread, u32 seed) noexcept
    {
        m_agents.clear();
        m_agents.reserve(count);
        m_center = center;
        m_spread = spread;
        m_seed = seed ? seed : 1u;

        for (u32 i = 0; i < count; ++i)
        {
            CrowdAgent a;
            a.pos = Vec3(center.x + (nextRand(m_seed) * 2.0f - 1.0f) * spread,
                         center.y,
                         center.z + (nextRand(m_seed) * 2.0f - 1.0f) * spread);
            assignTarget(a);
            m_agents.push_back(a);
        }
    }

    void CrowdSystem::update(f32 dt, f32 maxSpeed, f32 separationRadius) noexcept
    {
        if (m_agents.empty() || dt <= 0.0f) return;
        const f32 sepSq = separationRadius * separationRadius;

        for (size_t i = 0; i < m_agents.size(); ++i)
        {
            CrowdAgent& a = m_agents[i];
            Vec3 toT = a.target - a.pos;
            if (toT.lengthSq() < 0.25f) assignTarget(a);
            toT = a.target - a.pos;

            Vec3 desired = Vec3::zero();
            const f32 d = toT.length();
            if (d > 1e-4f) desired = toT * (maxSpeed / d);
            Vec3 steer = (desired - a.vel) * 2.0f;

            Vec3 sep = Vec3::zero();
            for (size_t j = 0; j < m_agents.size(); ++j)
            {
                if (i == j) continue;
                const Vec3 diff = a.pos - m_agents[j].pos;
                const f32 dSq = diff.lengthSq();
                if (dSq > sepSq || dSq < 1e-6f) continue;
                sep += diff / dSq;
            }
            steer += sep * 0.6f;

            const f32 sl = steer.length();
            const f32 maxForce = maxSpeed * 4.0f;
            if (sl > maxForce && sl > 1e-5f) steer = steer * (maxForce / sl);

            a.vel += steer * dt;
            const f32 vl = a.vel.length();
            if (vl > maxSpeed && vl > 1e-5f) a.vel = a.vel * (maxSpeed / vl);
            a.pos += a.vel * dt;
        }
    }
}