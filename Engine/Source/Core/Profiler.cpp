#include <Acheron/Core/Profiler.h>

namespace acheron
{
    Profiler& Profiler::instance()
    {
        static Profiler s_instance;
        return s_instance;
    }

    void Profiler::beginFrame()
    {
        m_currentCpu.clear();
        m_currentGpu.clear();
    }

    void Profiler::recordCpuSample(std::string_view name, f32 durationMs)
    {
        m_currentCpu.push_back(ProfileSample{ std::string(name), durationMs, false });
    }

    void Profiler::recordGpuSample(std::string_view name, f32 durationMs)
    {
        m_currentGpu.push_back(ProfileSample{ std::string(name), durationMs, true });
    }

    void Profiler::endFrame()
    {
        m_lastCpu = m_currentCpu;
        m_lastGpu = m_currentGpu;

        m_lastTotalCpuMs = 0.0f;
        for (const auto& s : m_lastCpu) m_lastTotalCpuMs += s.durationMs;

        m_lastTotalGpuMs = 0.0f;
        for (const auto& s : m_lastGpu) m_lastTotalGpuMs += s.durationMs;
    }
}
