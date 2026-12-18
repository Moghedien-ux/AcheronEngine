#include <Acheron/Core/GpuTimestampProfiler.h>

namespace acheron
{
    void GpuTimestampProfiler::initialize(u32 maxPasses, u64 timestampFrequency) noexcept
    {
        m_slots.clear();
        m_slots.reserve(maxPasses);
        m_frequency = timestampFrequency ? timestampFrequency : 1u;
    }

    u32 GpuTimestampProfiler::beginPass(const std::string& name) noexcept
    {
        Slot s;
        s.name = name;
        m_slots.push_back(std::move(s));
        return static_cast<u32>(m_slots.size() - 1u);
    }

    void GpuTimestampProfiler::endPass(u32 slot) noexcept
    {
        (void)slot; // end is resolved from the GPU timestamp readback
    }

    void GpuTimestampProfiler::resolve(const std::vector<u64>& timestamps) noexcept
    {
        for (u32 i = 0; i < static_cast<u32>(m_slots.size()); ++i)
        {
            const size_t b = static_cast<size_t>(i) * 2u;
            if (b + 1u >= timestamps.size()) break;
            const u64 delta = timestamps[b + 1u] - timestamps[b];
            m_slots[i].begin = timestamps[b];
            m_slots[i].end = timestamps[b + 1u];
            m_slots[i].ms = static_cast<f32>(delta) * 1000.0f / static_cast<f32>(m_frequency);
        }
    }

    f32 GpuTimestampProfiler::elapsedMs(u32 slot) const noexcept
    {
        return slot < m_slots.size() ? m_slots[slot].ms : 0.0f;
    }

    const std::string& GpuTimestampProfiler::name(u32 slot) const noexcept
    {
        static const std::string empty;
        return slot < m_slots.size() ? m_slots[slot].name : empty;
    }

    u32 GpuTimestampProfiler::passCount() const noexcept
    {
        return static_cast<u32>(m_slots.size());
    }
}