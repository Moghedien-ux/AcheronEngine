#include <Acheron/Gfx/VramBudget.h>
#include <Acheron/Gfx/GfxCommon.h>
#include <Acheron/Gfx/GpuMemory.h>
#include <algorithm>
#include <array>
#include <format>

namespace acheron::gfx
{
    u32 VramBudget::addPool(std::string_view name, u32 priority)
    {
        Pool p{};
        p.name     = name;
        p.priority = priority;
        m_pools.push_back(std::move(p));
        return static_cast<u32>(m_pools.size() - 1);
    }

    void VramBudget::report(u32 pool, u64 used, u64 minimum, u64 wanted, u64 maximum)
    {
        if (pool >= m_pools.size()) return;
        Pool& p   = m_pools[pool];
        p.used    = used;
        p.maximum = (std::max)(maximum, minimum);
        p.minimum = minimum;
        p.wanted  = std::clamp(wanted, minimum, p.maximum);
    }

    u64 VramBudget::distribute(u64 available, std::span<Pool> pools)
    {
        u64 floors = 0;
        for (Pool& p : pools)
        {
            p.limit = p.minimum;
            floors += p.minimum;
        }
        if (floors >= available) return floors - available;

        u64 rest = available - floors;
        for (const bool toMaximum : { false, true })
        {
            // Highest priority first; pools are few, so a search per step is fine.
            std::array<bool, 32> done{};
            for (usize n = 0; n < pools.size(); ++n)
            {
                usize best = pools.size();
                for (usize i = 0; i < pools.size() && i < done.size(); ++i)
                    if (!done[i] && (best == pools.size() || pools[i].priority > pools[best].priority)) best = i;
                if (best == pools.size()) break;
                done[best] = true;
                Pool& p = pools[best];
                const u64 goal = toMaximum ? p.maximum : p.wanted;
                const u64 more = (std::min)(rest, goal > p.limit ? goal - p.limit : 0ull);
                p.limit += more;
                rest -= more;
            }
        }
        return 0;
    }

    void VramBudget::update(GpuMemoryAllocator& memory, u64 frame)
    {
        // The query costs some microseconds; the budget does not change every frame.
        if (m_lastQuery != ~0ull && frame < m_lastQuery + 4) return;
        m_lastQuery = frame;

        const GpuMemoryAllocator::Stats s = memory.stats();
        m_state.forced = m_forced > 0;
        m_state.budget = m_forced > 0 ? (s.budgetBytes > 0 ? (std::min)(m_forced, s.budgetBytes) : m_forced) : s.budgetBytes;
        m_state.usage  = s.currentUsageBytes;
        if (m_state.budget == 0) return;  // no answer from DXGI: keep the configured sizes

        const u64 headroom = std::clamp(m_state.budget / 16, 64ull << 20, 384ull << 20);
        m_state.target = m_state.budget - (std::min)(headroom, m_state.budget / 2);
        u64 inPools = 0;
        for (const Pool& p : m_pools) inPools += p.used;
        m_state.fixed = m_state.usage - (std::min)(m_state.usage, inPools);
        const u64 available = m_state.target - (std::min)(m_state.target, m_state.fixed);

        m_before.resize(m_pools.size());
        for (usize i = 0; i < m_pools.size(); ++i) m_before[i] = m_pools[i].limit;
        m_state.deficit = distribute(available, m_pools);
        for (Pool& p : m_pools)
            if (p.limit >= p.maximum) p.limit = ~0ull;  // enough for all it may use: do not hold it back when it grows

        bool rises = false;
        for (usize i = 0; i < m_pools.size(); ++i) rises |= m_before[i] != ~0ull && m_pools[i].limit > m_before[i];
        if (!rises) m_roomSince = frame;
        if (rises && frame < m_roomSince + kRiseFrames)
        {
            for (usize i = 0; i < m_pools.size(); ++i) m_pools[i].limit = (std::min)(m_pools[i].limit, m_before[i]);
        }

        if (!m_enabled) return;
        if (m_state.usage > m_state.target && frame >= m_lastTrim + kPressureFrames)
        {
            m_lastTrim = frame;
            memory.trim();
        }
        const bool over = m_state.deficit > 0 || m_state.usage > m_state.budget;
        if (over)
        {
            if (m_tightSince == 0) m_tightSince = frame;
            // Pools need some frames to let go of memory: only a lack that lasts costs quality.
            if (m_pressure < kMaxPressure && frame >= m_tightSince + kPressureFrames && frame >= m_lastStep + kPressureFrames)
            {
                ++m_pressure;
                m_lastStep = frame;
                ++m_state.steps;
                GFX_LOG_WARN("Video memory is short: {} MiB used, {} MiB allowed, {} MiB missing. Reducing quality to step {} of {}.", m_state.usage >> 20,
                    m_state.budget >> 20, m_state.deficit >> 20, m_pressure, kMaxPressure);
            }
            return;
        }
        m_tightSince = 0;
        // Steps back only when a quarter of the budget is free: the step would otherwise come right back.
        if (m_pressure > 0 && frame >= m_lastStep + kReliefFrames && m_state.usage + m_state.budget / 4 < m_state.budget)
        {
            --m_pressure;
            m_lastStep = frame;
            GFX_LOG_INFO("Video memory: room again, quality step {} of {}.", m_pressure, kMaxPressure);
        }
    }

    bool VramBudget::selfTest(std::string& error)
    {
        const auto make = [] {
            std::array<Pool, 3> p{};
            p[0] = { "low", 1, 10, 50, 100, 0, 0 };
            p[1] = { "high", 3, 20, 60, 80, 0, 0 };
            p[2] = { "mid", 2, 0, 0, 40, 0, 0 };
            return p;
        };
        struct Case { u64 available; std::array<u64, 3> limits; u64 deficit; };
        const std::array<Case, 6> cases{ {
            { 20, { 10, 20, 0 }, 10 },       // the minimums do not fit
            { 30, { 10, 20, 0 }, 0 },
            { 50, { 10, 40, 0 }, 0 },        // the rest goes to the important pool
            { 90, { 30, 60, 0 }, 0 },
            { 140, { 50, 80, 10 }, 0 },      // wants are met: up to the maximum in the same order
            { 1000, { 100, 80, 40 }, 0 },
        } };
        for (const Case& c : cases)
        {
            auto p = make();
            const u64 deficit = distribute(c.available, p);
            for (usize i = 0; i < p.size(); ++i)
            {
                if (p[i].limit == c.limits[i] && deficit == c.deficit) continue;
                error = std::format("{} available: pool {} got {} instead of {}, missing {} instead of {}", c.available, p[i].name, p[i].limit, c.limits[i], deficit, c.deficit);
                return false;
            }
        }
        return true;
    }
}
