#include <Acheron/Core/Profiler.h>
#include <algorithm>

namespace acheron
{
    Profiler& Profiler::instance()
    {
        static Profiler s_instance;
        return s_instance;
    }

    void Profiler::beginFrame()
    {
        std::scoped_lock lock(m_mutex);
        m_currentCpu.clear();
        m_frameStart  = std::chrono::steady_clock::now();
        m_frameThread = std::this_thread::get_id();
        if (m_collect) ++m_sectionFrames;
        m_currentGpu.clear();
    }

    void Profiler::recordCpuSample(std::string_view name, f32 durationMs)
    {
        std::scoped_lock lock(m_mutex);  // T17.5: called from worker threads (PSO warm-up, async builds)
        m_currentCpu.push_back(ProfileSample{ std::string(name), durationMs, false });
    }

    void Profiler::recordCpuScope(std::string_view name, std::chrono::steady_clock::time_point start, std::chrono::steady_clock::time_point end, u32 depth)
    {
        const f64 ms = std::chrono::duration<f64, std::milli>(end - start).count();
        std::scoped_lock lock(m_mutex);
        m_currentCpu.push_back(ProfileSample{ std::string(name), static_cast<f32>(ms), false });
        if (!m_collect || m_sectionFrames == 0) return;
        const bool worker = std::this_thread::get_id() != m_frameThread;
        auto it = std::find_if(m_sections.begin(), m_sections.end(), [&](const CpuSection& s) { return s.name == name && s.worker == worker && s.depth == depth; });
        if (it == m_sections.end()) it = m_sections.insert(m_sections.end(), CpuSection{ std::string(name), depth, worker });
        it->sumMs   += ms;
        it->startMs += std::chrono::duration<f64, std::milli>(start - m_frameStart).count();
        ++it->count;
    }

    std::vector<CpuSection> Profiler::sections() const
    {
        std::scoped_lock lock(m_mutex);
        std::vector<CpuSection> out = m_sections;
        std::stable_sort(out.begin(), out.end(), [](const CpuSection& a, const CpuSection& b) {
            if (a.worker != b.worker) return !a.worker;
            const f64 x = a.startMs / a.count, y = b.startMs / b.count;
            return x != y ? x < y : a.depth < b.depth;
        });
        return out;
    }

    void Profiler::recordGpuSample(std::string_view name, f32 durationMs)
    {
        std::scoped_lock lock(m_mutex);
        m_currentGpu.push_back(ProfileSample{ std::string(name), durationMs, true });
    }

    void Profiler::endFrame()
    {
        std::scoped_lock lock(m_mutex);
        m_lastCpu = m_currentCpu;
        m_lastGpu = m_currentGpu;

        m_lastTotalCpuMs = 0.0f;
        for (const auto& s : m_lastCpu) m_lastTotalCpuMs += s.durationMs;

        m_lastTotalGpuMs = 0.0f;
        for (const auto& s : m_lastGpu) m_lastTotalGpuMs += s.durationMs;
    }
}
