#pragma once

#include <Acheron/Core/Types.h>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace acheron::gfx
{
    class GpuMemoryAllocator;

    // ---------------------------------------------------------------------------------
    // VramBudget (T15.5) — shares the video memory between the pools that can change size.
    //
    //  * The target is what Windows grants this process (DXGI_QUERY_VIDEO_MEMORY_INFO; it falls when other
    //    programs need memory) or a forced number (--vram-budget), minus some headroom.
    //  * Everything that is not in a pool (render targets, meshes, acceleration structures) is fixed: usage of
    //    the process minus the pools.
    //  * A pool reports what it holds, what it wants now, and the least it can work with. All pools get their
    //    minimum; the rest goes to what they want, most important pool first; what is left then goes up to
    //    their configured maximum.
    //  * Limits fall at once and rise slowly, so a budget that swings does not make the pools load and drop
    //    the same data again and again.
    //  * If even the minimums do not fit, pressure() rises step by step and the renderer gives up quality.
    // ---------------------------------------------------------------------------------
    class VramBudget
    {
    public:
        static constexpr u32 kMaxPressure = 3;

        struct Pool
        {
            std::string name;
            u32 priority{ 0 };  // higher = served first
            u64 minimum{ 0 }, wanted{ 0 }, maximum{ 0 };
            u64 used{ 0 };
            u64 limit{ ~0ull };
        };

        struct State
        {
            u64 budget{ 0 };     // granted by Windows, or forced
            u64 target{ 0 };     // budget minus headroom
            u64 usage{ 0 };      // whole process
            u64 fixed{ 0 };      // usage outside the pools
            u64 deficit{ 0 };    // missing for the minimums
            bool forced{ false };
            u32 steps{ 0 };      // how often quality went down
        };

        u32 addPool(std::string_view name, u32 priority);
        void report(u32 pool, u64 used, u64 minimum, u64 wanted, u64 maximum);
        [[nodiscard]] u64 limit(u32 pool) const noexcept { return m_enabled && pool < m_pools.size() ? m_pools[pool].limit : ~0ull; }

        // Once per frame, before the pools update.
        void update(GpuMemoryAllocator& memory, u64 frame);

        void setForced(u64 bytes) noexcept { m_forced = bytes; }
        void setEnabled(bool on) noexcept { m_enabled = on; }
        [[nodiscard]] bool enabled() const noexcept { return m_enabled; }
        [[nodiscard]] u32 pressure() const noexcept { return m_enabled ? m_pressure : 0u; }
        [[nodiscard]] const State& state() const noexcept { return m_state; }
        [[nodiscard]] std::span<const Pool> pools() const noexcept { return m_pools; }

        // Sets `limit` of every pool; returns the bytes missing for the minimums.
        static u64 distribute(u64 available, std::span<Pool> pools);
        static bool selfTest(std::string& error);

    private:
        static constexpr u32 kRiseFrames     = 60;   // more room must last this long before limits rise
        static constexpr u32 kPressureFrames = 30;   // between two steps of pressure
        static constexpr u32 kReliefFrames   = 600;

        std::vector<Pool> m_pools;
        std::vector<u64> m_before;
        State m_state{};
        u64 m_forced{ 0 };
        u64 m_lastQuery{ ~0ull };
        u64 m_lastStep{ 0 }, m_lastTrim{ 0 }, m_roomSince{ 0 }, m_tightSince{ 0 };
        u32 m_pressure{ 0 };
        bool m_enabled{ true };
    };
}
