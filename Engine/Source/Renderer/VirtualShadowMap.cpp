#include <Acheron/Renderer/VirtualShadowMap.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace acheron
{
    void VirtualShadowMap::initialize(u32 tilesX, u32 tilesY, u32 pageBudget) noexcept
    {
        m_tilesX = tilesX;
        m_tilesY = tilesY;
        m_budget = pageBudget;
        m_pages.assign(pageBudget, Page{});
        m_table.clear();
        m_tick = 0;
        m_evictions = 0;
    }

    void VirtualShadowMap::clear() noexcept
    {
        for (Page& p : m_pages) p.used = false;
        m_table.clear();
        m_tick = 0;
        m_evictions = 0;
    }

    bool VirtualShadowMap::isResident(u32 x, u32 y) const noexcept
    {
        if (x >= m_tilesX || y >= m_tilesY) return false;
        return m_table.find(key(x, y)) != m_table.end();
    }

    u32 VirtualShadowMap::residentCount() const noexcept
    {
        u32 n = 0;
        for (const Page& p : m_pages) if (p.used) ++n;
        return n;
    }

    void VirtualShadowMap::evictLru() noexcept
    {
        u32 victim = UINT32_MAX;
        u64 oldest = std::numeric_limits<u64>::max();
        for (u32 i = 0; i < static_cast<u32>(m_pages.size()); ++i)
        {
            const Page& p = m_pages[i];
            if (!p.used) continue;
            if (p.lastUse < oldest) { oldest = p.lastUse; victim = i; }
        }
        if (victim == UINT32_MAX) return;
        Page& v = m_pages[victim];
        m_table.erase(key(v.x, v.y));
        v.used = false;
        ++m_evictions;
    }

    bool VirtualShadowMap::requestPage(u32 x, u32 y) noexcept
    {
        if (x >= m_tilesX || y >= m_tilesY || m_pages.empty()) return false;
        const u64 k = key(x, y);
        const auto it = m_table.find(k);
        if (it != m_table.end()) { m_pages[it->second].lastUse = ++m_tick; return true; }

        u32 slot = UINT32_MAX;
        for (u32 i = 0; i < static_cast<u32>(m_pages.size()); ++i)
            if (!m_pages[i].used) { slot = i; break; }
        if (slot == UINT32_MAX)
        {
            evictLru();
            for (u32 i = 0; i < static_cast<u32>(m_pages.size()); ++i)
                if (!m_pages[i].used) { slot = i; break; }
        }
        if (slot == UINT32_MAX) return false;

        Page& p = m_pages[slot];
        p.x = x; p.y = y; p.used = true; p.lastUse = ++m_tick;
        m_table[k] = slot;
        return true;
    }

    u32 VirtualShadowMap::requestRect(f32 u0, f32 v0, f32 u1, f32 v1) noexcept
    {
        if (m_tilesX == 0 || m_tilesY == 0) return 0;
        u0 = std::clamp(u0, 0.0f, 1.0f);
        v0 = std::clamp(v0, 0.0f, 1.0f);
        u1 = std::clamp(u1, 0.0f, 1.0f);
        v1 = std::clamp(v1, 0.0f, 1.0f);
        if (u1 < u0) std::swap(u0, u1);
        if (v1 < v0) std::swap(v0, v1);

        const i32 x0 = static_cast<i32>(std::floor(u0 * static_cast<f32>(m_tilesX)));
        const i32 y0 = static_cast<i32>(std::floor(v0 * static_cast<f32>(m_tilesY)));
        const i32 x1 = static_cast<i32>(std::ceil(u1 * static_cast<f32>(m_tilesX))) - 1;
        const i32 y1 = static_cast<i32>(std::ceil(v1 * static_cast<f32>(m_tilesY))) - 1;

        for (i32 y = y0; y <= y1; ++y)
            for (i32 x = x0; x <= x1; ++x)
                if (x >= 0 && y >= 0) requestPage(static_cast<u32>(x), static_cast<u32>(y));

        return residentCount();
    }
}