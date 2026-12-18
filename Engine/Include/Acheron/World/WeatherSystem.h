#pragma once

#include <Acheron/Core/Types.h>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Dynamic Weather System
    //
    // Blends a continuous weather state (wetness, wind, fog, cloud coverage,
    // precipitation) between discrete weather types over a transition time.
    // Drives rain/wetness shaders, wind field, volumetric fog and cloud cover.
    // ---------------------------------------------------------------------------

    enum class WeatherType : u32
    {
        Clear = 0,
        Cloudy,
        Rain,
        Storm,
        Snow,
        Fog
    };

    struct WeatherState
    {
        f32 wetness{ 0.0f };        // 0 dry .. 1 soaked (drives puddle/wetness shaders)
        f32 windStrength{ 0.0f };   // 0 calm .. 1 gale
        f32 fogDensity{ 0.0f };     // volumetric fog multiplier
        f32 cloudCoverage{ 0.0f };  // 0 clear sky .. 1 overcast
        f32 precipitation{ 0.0f };  // 0 none .. 1 heavy
    };

    class WeatherSystem final
    {
    public:
        WeatherSystem() = default;

        // Request a new weather type; state blends toward it over transitionSeconds.
        void setTarget(WeatherType type, f32 transitionSeconds = 6.0f);
        void update(f32 dt) noexcept;

        [[nodiscard]] WeatherType target() const noexcept { return m_target; }
        [[nodiscard]] WeatherType current() const noexcept { return m_current; }
        [[nodiscard]] const WeatherState& state() const noexcept { return m_state; }
        [[nodiscard]] f32 transitionRemaining() const noexcept { return m_remaining; }

        // Deterministic preset state for a weather type.
        static WeatherState preset(WeatherType type) noexcept;

    private:
        WeatherType m_target{ WeatherType::Clear };
        WeatherType m_current{ WeatherType::Clear };
        WeatherState m_state{};
        WeatherState m_from{};
        f32 m_duration{ 0.0f };
        f32 m_remaining{ 0.0f };
    };
}