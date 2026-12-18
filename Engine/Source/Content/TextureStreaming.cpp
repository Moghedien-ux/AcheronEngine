#include <Acheron/Content/TextureStreaming.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace acheron
{
    u32 TextureStreamingPlanner::desiredMip(
        const TextureAssetInfo& tex,
        f32  screenCoverage,
        u32  screenWidth,
        u32  screenHeight) noexcept
    {
        const u32 maxMip = tex.mipCount == 0 ? 1u : tex.mipCount;
        const f64 texels = static_cast<f64>(tex.width) * static_cast<f64>(tex.height);
        f64 covered = static_cast<f64>(screenCoverage) *
                      static_cast<f64>(screenWidth) * static_cast<f64>(screenHeight);
        if (covered < 1.0) covered = 1.0;
        if (texels <= covered)
            return 0;

        const f64 ratio = texels / covered;
        const f64 mipF = std::floor(0.5 * std::log2(ratio));
        i32 mip = static_cast<i32>(mipF);
        if (mip < 0) mip = 0;
        if (mip > static_cast<i32>(maxMip - 1u)) mip = static_cast<i32>(maxMip - 1u);
        return static_cast<u32>(mip);
    }

    std::vector<u32> TextureStreamingPlanner::desiredMips(
        const std::vector<TextureAssetInfo>& textures,
        const std::vector<f32>&              coverages,
        u32  screenWidth,
        u32  screenHeight)
    {
        std::vector<u32> out;
        out.reserve(textures.size());
        for (usize i = 0; i < textures.size(); ++i)
        {
            const f32 cov = i < coverages.size() ? coverages[i] : 1.0f;
            out.push_back(desiredMip(textures[i], cov, screenWidth, screenHeight));
        }
        return out;
    }

    VirtualTexturePageTable::VirtualTexturePageTable(u64 budgetBytes)
        : m_budgetBytes(budgetBytes)
    {
    }

    u32 VirtualTexturePageTable::requestPage(const TexturePageCoord& coord, u64 pageBytes)
    {
        auto it = m_lookup.find(coord);
        if (it != m_lookup.end())
        {
            TexturePage& p = m_pages[it->second];
            p.lastAccess = ++m_tick;
            if (!p.resident)
            {
                p.resident = true;
                ++m_hits;
            }
            else
            {
                ++m_hits;
            }
            evictToBudget();
            return it->second;
        }

        ++m_misses;
        const u32 id = static_cast<u32>(m_pages.size());
        TexturePage page{};
        page.coord = coord;
        page.lastAccess = ++m_tick;
        page.sizeBytes = pageBytes;
        page.resident = true;
        m_pages.push_back(page);
        m_lookup.emplace(coord, id);
        evictToBudget();
        return id;
    }

    bool VirtualTexturePageTable::isResident(const TexturePageCoord& coord) const
    {
        auto it = m_lookup.find(coord);
        return it != m_lookup.end() && m_pages[it->second].resident;
    }

    bool VirtualTexturePageTable::isPinned(const TexturePageCoord& coord) const
    {
        auto it = m_lookup.find(coord);
        return it != m_lookup.end() && m_pages[it->second].pinned;
    }

    void VirtualTexturePageTable::pin(const TexturePageCoord& coord, u64 pageBytes)
    {
        const u32 id = requestPage(coord, pageBytes);
        m_pages[id].pinned = true;
        evictToBudget();
    }

    void VirtualTexturePageTable::unpin(const TexturePageCoord& coord)
    {
        auto it = m_lookup.find(coord);
        if (it != m_lookup.end())
            m_pages[it->second].pinned = false;
        evictToBudget();
    }

    void VirtualTexturePageTable::evictToBudget()
    {
        u64 residentBytes = 0;
        for (const auto& p : m_pages)
            if (p.resident) residentBytes += p.sizeBytes;

        while (residentBytes > m_budgetBytes)
        {
            i32 victim = -1;
            u64 oldest = std::numeric_limits<u64>::max();
            for (usize i = 0; i < m_pages.size(); ++i)
            {
                const TexturePage& p = m_pages[i];
                if (!p.resident || p.pinned) continue;
                if (p.lastAccess < oldest)
                {
                    oldest = p.lastAccess;
                    victim = static_cast<i32>(i);
                }
            }
            if (victim < 0) break; // everything pinned
            TexturePage& v = m_pages[victim];
            v.resident = false;
            residentBytes -= v.sizeBytes;
            ++m_evictions;
        }
    }

    TextureStreamingStats VirtualTexturePageTable::stats() const
    {
        TextureStreamingStats s{};
        s.budgetBytes = m_budgetBytes;
        s.evictions = m_evictions;
        s.cacheHits = m_hits;
        s.cacheMisses = m_misses;
        for (const auto& p : m_pages)
        {
            if (!p.resident) continue;
            ++s.residentPages;
            s.residentBytes += p.sizeBytes;
            if (p.pinned) ++s.pinnedPages;
        }
        return s;
    }

    void VirtualTexturePageTable::clear()
    {
        m_lookup.clear();
        m_pages.clear();
        m_tick = 0;
        m_evictions = 0;
        m_hits = 0;
        m_misses = 0;
    }
}