#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Day / Night Cycle
    //
    // Maps a time-of-day (0..24h) to sun/moon direction, light colors and sky
    // gradient. Drives the sky atmosphere, sun shadows and ambient lighting.
    // ---------------------------------------------------------------------------

    struct CelestialState
    {
        Vec3 sunDirection{ 0.0f, 1.0f, 0.0f }; // normalized, points toward the sun
        Vec3 moonDirection{ 0.0f, -1.0f, 0.0f }; // normalized, points toward the moon
        Vec3 sunColor{ 1.0f, 1.0f, 1.0f };
        Vec3 skyZenith{ 0.20f, 0.40f, 0.85f };
        Vec3 skyHorizon{ 0.60f, 0.75f, 0.95f };
        f32  sunIntensity{ 1.0f };
        f32  moonIntensity{ 0.0f };
        f32  timeOfDay{ 12.0f }; // hours [0,24)
    };

    class DayNightCycle final
    {
    public:
        void setTimeOfDay(f32 hours) noexcept;
        void update(f32 dt, f32 dayLengthSeconds = 180.0f) noexcept;

        [[nodiscard]] f32 timeOfDay() const noexcept { return m_hours; }
        [[nodiscard]] const CelestialState& state() const noexcept { return m_state; }

        // Recompute the celestial state for the current time.
        void refresh() noexcept;

    private:
        f32 m_hours{ 7.25f };
        CelestialState m_state{};
    };
}