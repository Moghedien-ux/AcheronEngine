#include <Acheron/AI/FlockSystem.h>

#include <algorithm>
#include <cmath>
#include <random>

namespace acheron
{
    namespace
    {
        Vec3 limit(const Vec3& v, f32 maxLen) noexcept
        {
            const f32 l = v.length();
            return (l > maxLen && l > 1e-6f) ? v * (maxLen / l) : v;
        }
    }

    void FlockSystem::spawn(u32 count, const Vec3& center, f32 spread, u32 seed) noexcept
    {
        m_boids.clear();
        m_boids.reserve(count);
        std::mt19937 rng(seed);
        std::uniform_real_distribution<f32> dist(-spread, spread);

        for (u32 i = 0; i < count; ++i)
        {
            Boid b;
            b.pos = Vec3(center.x + dist(rng), center.y + dist(rng), center.z + dist(rng));
            b.vel = Vec3(dist(rng), dist(rng), dist(rng));
            m_boids.push_back(b);
        }
    }

    void FlockSystem::update(f32 dt, const Vec3& attractor, f32 perception,
                             f32 maxSpeed, f32 maxForce) noexcept
    {
        if (m_boids.empty() || dt <= 0.0f) return;
        const f32 perceptionSq = perception * perception;

        std::vector<Vec3> accel(m_boids.size(), Vec3::zero());

        for (size_t i = 0; i < m_boids.size(); ++i)
        {
            Vec3 separation, alignment, cohesion;
            f32 sepCount = 0.0f, aliCount = 0.0f, cohCount = 0.0f;

            for (size_t j = 0; j < m_boids.size(); ++j)
            {
                if (i == j) continue;
                const Vec3 diff = m_boids[i].pos - m_boids[j].pos;
                const f32 dSq = diff.lengthSq();
                if (dSq > perceptionSq || dSq < 1e-6f) continue;

                separation += diff / dSq; // stronger push when very close
                sepCount += 1.0f;
                alignment += m_boids[j].vel;
                aliCount += 1.0f;
                cohesion += m_boids[j].pos;
                cohCount += 1.0f;
            }

            Vec3 steer = Vec3::zero();
            if (sepCount > 0.0f) steer += limit(separation / sepCount, maxForce) * 1.5f;
            if (aliCount > 0.0f)
            {
                const Vec3 desired = limit(alignment / aliCount, maxSpeed);
                steer += limit(desired - m_boids[i].vel, maxForce);
            }
            if (cohCount > 0.0f)
            {
                const Vec3 desired = limit((cohesion / cohCount) - m_boids[i].pos, maxSpeed);
                steer += limit(desired - m_boids[i].vel, maxForce);
            }

            // Seek the moving attractor (flock center / waypoint).
            const Vec3 toAttractor = attractor - m_boids[i].pos;
            if (toAttractor.lengthSq() > 1e-4f)
            {
                const Vec3 desired = limit(toAttractor, maxSpeed);
                steer += limit(desired - m_boids[i].vel, maxForce) * 0.5f;
            }

            accel[i] = limit(steer, maxForce);
        }

        for (size_t i = 0; i < m_boids.size(); ++i)
        {
            m_boids[i].vel = limit(m_boids[i].vel + accel[i] * dt, maxSpeed);
            m_boids[i].pos += m_boids[i].vel * dt;
        }
    }
}