#include <Acheron/Assets/VirtualTextureSystem.h>

#include <limits>

namespace acheron
{
    void VirtualTextureSystem::initialize(u32 tileCountX, u32 tileCountY, u32 pageBudget) noexcept
    {
        m_tileCountX = tileCountX;
        m_tileCountY = tileCountY;
        m_budget = pageBudget;
        m_pages.assign(pageBudget, Page{});
        m_pageTable.clear();
        m_tick = 0;
        m_evictions = 0;
    }

    void VirtualTextureSystem::clear() noexcept
    {
        for (Page& p : m_pages) p.used = false;
        m_pageTable.clear();
        m_tick = 0;
        m_evictions = 0;
    }

    bool VirtualTextureSystem::isResident(u32 x, u32 y) const noexcept
    {
        if (x >= m_tileCountX || y >= m_tileCountY) return false;
        return m_pageTable.find(key(x, y)) != m_pageTable.end();
    }

    u32 VirtualTextureSystem::residentCount() const noexcept
    {
        u32 n = 0;
        for (const Page& p : m_pages) if (p.used) ++n;
        return n;
    }

    void VirtualTextureSystem::evictLru() noexcept
    {
        u32 victim = UINT32_MAX;
        u64 oldest = std::numeric_limits<u64>::max();
        for (u32 i = 0; i < static_cast<u32>(m_pages.size()); ++i)
        {
            const Page& p = m_pages[i];
            if (!p.used) continue;
            if (p.lastUse < oldest)
            {
                oldest = p.lastUse;
                victim = i;
            }
        }
        if (victim == UINT32_MAX) return;
        Page& v = m_pages[victim];
        m_pageTable.erase(key(v.x, v.y));
        v.used = false;
        ++m_evictions;
    }

    bool VirtualTextureSystem::requestTile(u32 x, u32 y) noexcept
    {
        if (x >= m_tileCountX || y >= m_tileCountY || m_pages.empty()) return false;

        const u64 k = key(x, y);
        const auto it = m_pageTable.find(k);
        if (it != m_pageTable.end())
        {
            m_pages[it->second].lastUse = ++m_tick;
            return true;
        }

        // Find a free page, else evict LRU.
        u32 slot = UINT32_MAX;
        for (u32 i = 0; i < static_cast<u32>(m_pages.size()); ++i)
        {
            if (!m_pages[i].used) { slot = i; break; }
        }
        if (slot == UINT32_MAX)
        {
            evictLru();
            for (u32 i = 0; i < static_cast<u32>(m_pages.size()); ++i)
            {
                if (!m_pages[i].used) { slot = i; break; }
            }
        }
        if (slot == UINT32_MAX) return false;

        Page& p = m_pages[slot];
        p.x = x;
        p.y = y;
        p.used = true;
        p.lastUse = ++m_tick;
        m_pageTable[k] = slot;
        return true;
    }
}