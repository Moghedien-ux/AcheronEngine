#include <Acheron/VFX/PrecipitationSystem.h>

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

    void PrecipitationSystem::reset(u32 count, const Vec3& volumeCenter, const Vec3& volumeExtents, u32 seed) noexcept
    {
        m_center = volumeCenter;
        m_extents = volumeExtents;
        m_seed = seed ? seed : 1u;
        m_particles.clear();
        m_particles.reserve(count);
        m_active = 0;

        for (u32 i = 0; i < count; ++i)
        {
            PrecipParticle p;
            p.pos = Vec3(m_center.x + (nextRand(m_seed) * 2.0f - 1.0f) * m_extents.x,
                         m_center.y + (nextRand(m_seed) * 2.0f - 1.0f) * m_extents.y,
                         m_center.z + (nextRand(m_seed) * 2.0f - 1.0f) * m_extents.z);
            p.speed = 0.8f + nextRand(m_seed) * 0.4f;
            m_particles.push_back(p);
        }
    }

    void PrecipitationSystem::update(f32 dt, f32 intensity, const Vec3& wind, f32 fallSpeed) noexcept
    {
        if (m_particles.empty() || dt <= 0.0f) return;

        intensity = std::clamp(intensity, 0.0f, 1.0f);
        m_active = static_cast<u32>(static_cast<f32>(m_particles.size()) * intensity);

        const f32 minY = m_center.y - m_extents.y;
        const f32 maxY = m_center.y + m_extents.y;

        for (u32 i = 0; i < m_active; ++i)
        {
            PrecipParticle& p = m_particles[i];
            p.pos += (wind + Vec3(0.0f, -fallSpeed * p.speed, 0.0f)) * dt;

            if (p.pos.y < minY)
            {
                p.pos.y = maxY;
                p.pos.x = m_center.x + (nextRand(m_seed) * 2.0f - 1.0f) * m_extents.x;
                p.pos.z = m_center.z + (nextRand(m_seed) * 2.0f - 1.0f) * m_extents.z;
            }
        }
    }
}