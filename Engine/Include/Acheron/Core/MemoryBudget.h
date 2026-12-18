#pragma once

#include <Acheron/Core/Types.h>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — GPU Memory Budget
    //
    // Tracks resident GPU bytes against a fixed budget (streaming pool, RT
    // targets, cluster buffers). Allocation fails rather than exceeding the
    // budget so the streaming system can react (evict / lower LOD).
    // ---------------------------------------------------------------------------

    class MemoryBudget final
    {
    public:
        explicit MemoryBudget(u64 budgetBytes = 0) noexcept : m_budget(budgetBytes) {}

        void setBudget(u64 bytes) noexcept { m_budget = bytes; }
        [[nodiscard]] u64 budget() const noexcept { return m_budget; }
        [[nodiscard]] u64 used() const noexcept { return m_used; }
        [[nodiscard]] u64 available() const noexcept { return m_budget > m_used ? m_budget - m_used : 0; }

        [[nodiscard]] bool canAllocate(u64 bytes) const noexcept { return bytes <= available(); }
        bool allocate(u64 bytes) noexcept;
        void free(u64 bytes) noexcept;
        void reset() noexcept { m_used = 0; }

    private:
        u64 m_budget{ 0 };
        u64 m_used{ 0 };
    };
}