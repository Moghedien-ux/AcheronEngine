#pragma once

#include <Acheron/Core/Types.h>
#include <string>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — GPU Timestamp Profiler
    //
    // Manages per-pass GPU timestamp query slots (begin/end) and resolves raw
    // timestamp deltas into milliseconds using the GPU timestamp frequency.
    // CPU model of the timestamp readback used by the GPU profiler.
    // ---------------------------------------------------------------------------

    class GpuTimestampProfiler final
    {
    public:
        void initialize(u32 maxPasses, u64 timestampFrequency) noexcept;

        // Begin a pass; returns its slot id. Call endPass before resolve.
        u32 beginPass(const std::string& name) noexcept;
        void endPass(u32 slot) noexcept;

        // Provide the raw GPU timestamps (2 per slot, begin then end).
        void resolve(const std::vector<u64>& timestamps) noexcept;

        [[nodiscard]] f32 elapsedMs(u32 slot) const noexcept;
        [[nodiscard]] const std::string& name(u32 slot) const noexcept;
        [[nodiscard]] u32 passCount() const noexcept;
        [[nodiscard]] u64 frequency() const noexcept { return m_frequency; }

    private:
        struct Slot
        {
            std::string name;
            u64 begin{ 0 };
            u64 end{ 0 };
            f32 ms{ 0.0f };
        };

        std::vector<Slot> m_slots;
        u64 m_frequency{ 1u };
    };
}