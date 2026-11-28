#pragma once

#include <Acheron/Core/Types.h>
#include <array>
#include <chrono>

namespace acheron
{
    class Timer final
    {
    public:
        static constexpr usize kHistorySize = 180;

        Timer();

        void tick();

        [[nodiscard]] f32 deltaTime() const noexcept { return m_deltaTime; }
        [[nodiscard]] f32 unscaledDeltaTime() const noexcept { return m_unscaledDelta; }
        [[nodiscard]] f64 elapsedSeconds() const noexcept { return m_elapsedSeconds; }
        [[nodiscard]] f32 fps() const noexcept { return m_smoothedFps; }
        [[nodiscard]] f32 frameTimeMs() const noexcept { return m_unscaledDelta * 1000.0f; }
        [[nodiscard]] u64 frameCount() const noexcept { return m_frameCount; }

        void setTimeScale(f32 scale) noexcept { m_timeScale = scale; }
        [[nodiscard]] f32 timeScale() const noexcept { return m_timeScale; }

        [[nodiscard]] const std::array<f32, kHistorySize>& frameTimeHistory() const noexcept { return m_history; }
        [[nodiscard]] usize historyOffset() const noexcept { return m_historyOffset; }

    private:
        using Clock = std::chrono::steady_clock;
        Clock::time_point m_startTime;
        Clock::time_point m_lastTime;

        f32 m_unscaledDelta{ 1.0f / 60.0f };
        f32 m_deltaTime{ 1.0f / 60.0f };
        f32 m_timeScale{ 1.0f };
        f64 m_elapsedSeconds{ 0.0 };
        f32 m_smoothedFps{ 60.0f };
        u64 m_frameCount{ 0 };

        std::array<f32, kHistorySize> m_history{};
        usize m_historyOffset{ 0 };
    };
}
