#include <Acheron/Renderer/BindlessResourceTable.h>

#include <algorithm>

namespace acheron
{
    void BindlessResourceTable::initialize(u32 capacity) noexcept
    {
        m_capacity = capacity;
        m_used.assign(capacity, false);
        m_names.assign(capacity, std::string{});
        m_lookup.clear();
    }

    void BindlessResourceTable::clear() noexcept
    {
        std::fill(m_used.begin(), m_used.end(), false);
        std::fill(m_names.begin(), m_names.end(), std::string{});
        m_lookup.clear();
    }

    bool BindlessResourceTable::has(const std::string& name) const noexcept
    {
        return m_lookup.find(name) != m_lookup.end();
    }

    u32 BindlessResourceTable::indexOf(const std::string& name) const noexcept
    {
        auto it = m_lookup.find(name);
        return it != m_lookup.end() ? it->second : UINT32_MAX;
    }

    u32 BindlessResourceTable::add(const std::string& name) noexcept
    {
        if (has(name)) return indexOf(name);
        for (u32 i = 0; i < m_capacity; ++i)
        {
            if (m_used[i]) continue;
            m_used[i] = true;
            m_names[i] = name;
            m_lookup[name] = i;
            return i;
        }
        return UINT32_MAX;
    }
}