#include <Acheron/World/WeatherSystem.h>

#include <algorithm>

namespace acheron
{
    WeatherState WeatherSystem::preset(WeatherType type) noexcept
    {
        switch (type)
        {
        case WeatherType::Clear:  return { 0.00f, 0.20f, 0.02f, 0.10f, 0.00f };
        case WeatherType::Cloudy: return { 0.05f, 0.35f, 0.05f, 0.70f, 0.00f };
        case WeatherType::Rain:   return { 0.80f, 0.50f, 0.12f, 0.90f, 0.60f };
        case WeatherType::Storm:  return { 1.00f, 0.90f, 0.20f, 1.00f, 1.00f };
        case WeatherType::Snow:   return { 0.40f, 0.40f, 0.18f, 0.85f, 0.50f };
        case WeatherType::Fog:    return { 0.20f, 0.15f, 0.60f, 0.60f, 0.00f };
        }
        return {};
    }

    void WeatherSystem::setTarget(WeatherType type, f32 transitionSeconds)
    {
        if (type == m_target) return;
        m_from = m_state;
        m_target = type;
        m_duration = std::max(0.0001f, transitionSeconds);
        m_remaining = m_duration;
    }

    void WeatherSystem::update(f32 dt) noexcept
    {
        if (m_remaining <= 0.0f)
        {
            m_current = m_target;
            return;
        }

        m_remaining = std::max(0.0f, m_remaining - dt);
        const f32 t = 1.0f - (m_remaining / m_duration); // 0..1 eased
        const f32 s = t * t * (3.0f - 2.0f * t);         // smoothstep
        const WeatherState to = preset(m_target);

        m_state.wetness       = m_from.wetness       + (to.wetness       - m_from.wetness)       * s;
        m_state.windStrength  = m_from.windStrength  + (to.windStrength  - m_from.windStrength)  * s;
        m_state.fogDensity    = m_from.fogDensity    + (to.fogDensity    - m_from.fogDensity)    * s;
        m_state.cloudCoverage = m_from.cloudCoverage + (to.cloudCoverage - m_from.cloudCoverage) * s;
        m_state.precipitation = m_from.precipitation + (to.precipitation - m_from.precipitation) * s;

        if (m_remaining <= 0.0f) m_current = m_target;
    }
}