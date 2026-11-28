#include <Acheron/Core/Timer.h>
#include <algorithm>

namespace acheron
{
    Timer::Timer()
        : m_startTime(Clock::now())
        , m_lastTime(m_startTime)
    {
        m_history.fill(16.667f);
    }

    void Timer::tick()
    {
        const auto now = Clock::now();
        f32 rawDt = std::chrono::duration<f32>(now - m_lastTime).count();
        m_lastTime = now;

        rawDt = std::clamp(rawDt, 0.00001f, 0.25f);
        m_unscaledDelta = rawDt;
        m_deltaTime = rawDt * m_timeScale;
        m_elapsedSeconds = std::chrono::duration<f64>(now - m_startTime).count();
        ++m_frameCount;

        const f32 instFps = 1.0f / rawDt;
        m_smoothedFps = (m_frameCount == 1) ? instFps : (m_smoothedFps * 0.92f + instFps * 0.08f);

        m_history[m_historyOffset] = rawDt * 1000.0f;
        m_historyOffset = (m_historyOffset + 1) % kHistorySize;
    }
}
