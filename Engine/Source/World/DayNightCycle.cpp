#include <Acheron/World/DayNightCycle.h>

#include <algorithm>
#include <cmath>

namespace acheron
{
    namespace
    {
        constexpr f32 kDayPi = 3.14159265358979323846f;

        f32 clamp01(f32 v) noexcept { return std::clamp(v, 0.0f, 1.0f); }
        Vec3 lerp3(const Vec3& a, const Vec3& b, f32 t) noexcept { return a + (b - a) * t; }
    }

    void DayNightCycle::setTimeOfDay(f32 hours) noexcept
    {
        m_hours = hours - std::floor(hours / 24.0f) * 24.0f;
        refresh();
    }

    void DayNightCycle::update(f32 dt, f32 dayLengthSeconds) noexcept
    {
        if (dayLengthSeconds <= 0.0f) return;
        m_hours += (dt / dayLengthSeconds) * 24.0f;
        if (m_hours >= 24.0f) m_hours -= 24.0f;
        refresh();
    }

    void DayNightCycle::refresh() noexcept
    {
        // theta = 0 at 06:00 (sunrise, east), pi/2 at noon, pi at 18:00 (sunset).
        const f32 theta = ((m_hours - 6.0f) / 24.0f) * 2.0f * kDayPi;
        const f32 elev = std::sin(theta); // -1 (midnight) .. 1 (noon)

        // Forward-tilted scenic arc so sun (day) & moon (night) glide cleanly across the courtyard sky
        Vec3 dir(std::cos(theta) * 0.46f, elev * 0.66f, 0.82f);
        const f32 len = dir.length();
        m_state.sunDirection = (len > 1e-5f) ? dir / len : Vec3(0.0f, 1.0f, 0.0f);

        Vec3 mDir(-m_state.sunDirection.x, -m_state.sunDirection.y, (std::max)(m_state.sunDirection.z, 0.35f));
        const f32 mLen = mDir.length();
        m_state.moonDirection = (mLen > 1e-5f) ? mDir / mLen : Vec3(0.0f, 1.0f, 0.0f);

        const f32 sunUp       = clamp01(elev);
        const f32 moonUp      = clamp01(-elev);
        const f32 day         = clamp01(elev * 1.6f);          // 0 night .. 1 full day
        const f32 horizonGlow = clamp01(1.0f - std::fabs(elev) * 3.0f); // sunrise/sunset band

        m_state.sunIntensity  = (sunUp > 0.0f) ? (std::pow(sunUp, 0.55f) * 4.4f) : 0.0f;
        m_state.moonIntensity = (moonUp > 0.0f) ? (std::pow(moonUp, 0.65f) * 0.95f) : 0.0f;
        m_state.timeOfDay = m_hours;

        const Vec3 sunWarm(1.00f, 0.56f, 0.28f);
        const Vec3 sunWhite(1.00f, 0.96f, 0.90f);
        m_state.sunColor = lerp3(sunWarm, sunWhite, clamp01(sunUp * 1.45f));

        const Vec3 zenithDay(0.14f, 0.36f, 0.78f);
        const Vec3 zenithNight(0.008f, 0.014f, 0.038f);
        m_state.skyZenith = lerp3(zenithNight, zenithDay, day);

        const Vec3 horizonDay(0.62f, 0.76f, 0.92f);
        const Vec3 horizonNight(0.016f, 0.028f, 0.064f);
        Vec3 horizon = lerp3(horizonNight, horizonDay, day);
        horizon = lerp3(horizon, Vec3(0.95f, 0.45f, 0.22f), horizonGlow * 0.6f);
        m_state.skyHorizon = horizon;
    }
}
