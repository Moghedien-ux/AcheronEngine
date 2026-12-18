#include <Acheron/Gameplay/StealthSystem.h>

#include <algorithm>
#include <cmath>

namespace acheron
{
    StealthState StealthSystem::update(f32 dt, f32 distance, f32 angleToPlayerRad, f32 coverFactor,
                                       f32 noise, f32 detectRadius, f32 fovRad,
                                       f32 riseSpeed, f32 decaySpeed) noexcept
    {
        StealthState s;
        coverFactor = std::clamp(coverFactor, 0.0f, 1.0f);
        noise = std::clamp(noise, 0.0f, 1.0f);

        const bool inRange = distance <= detectRadius && detectRadius > 0.0f;
        const bool inCone = std::fabs(angleToPlayerRad) <= fovRad * 0.5f;

        f32 vis = 0.0f;
        if (inRange && (inCone || noise > 0.5f))
        {
            const f32 prox = 1.0f - std::clamp(distance / detectRadius, 0.0f, 1.0f);
            vis = std::clamp((1.0f - coverFactor) * (0.4f + 0.6f * prox) + noise * 0.3f, 0.0f, 1.0f);
        }

        if (vis > 0.0f) m_detection += riseSpeed * vis * dt;
        else            m_detection -= decaySpeed * dt;
        m_detection = std::clamp(m_detection, 0.0f, 1.0f);

        s.detection = m_detection;
        s.visibility = vis;
        s.detected = m_detection >= 1.0f;
        return s;
    }
}