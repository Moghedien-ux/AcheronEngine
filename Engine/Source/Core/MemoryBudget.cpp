#include <Acheron/Core/MemoryBudget.h>

namespace acheron
{
    bool MemoryBudget::allocate(u64 bytes) noexcept
    {
        if (bytes > available()) return false;
        m_used += bytes;
        return true;
    }

    void MemoryBudget::free(u64 bytes) noexcept
    {
        m_used = (bytes >= m_used) ? 0 : m_used - bytes;
    }
}