#pragma once

#include <Acheron/Core/Types.h>
#include <unordered_map>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Virtual Texture Page System
    //
    // Tile/page-table virtual texturing (HFW-class): a virtual texture is split
    // into fixed-size tiles; a sparse page table keeps a budget of resident
    // pages. GPU feedback (readback) requests tiles; over-budget requests evict
    // the least-recently-used page. CPU model of the GPU VT residency manager.
    // ---------------------------------------------------------------------------

    class VirtualTextureSystem final
    {
    public:
        void initialize(u32 tileCountX, u32 tileCountY, u32 pageBudget) noexcept;

        // Request a tile to be resident. Returns true if resident after the call.
        bool requestTile(u32 x, u32 y) noexcept;
        [[nodiscard]] bool isResident(u32 x, u32 y) const noexcept;

        [[nodiscard]] u32 residentCount() const noexcept;
        [[nodiscard]] u32 pageBudget() const noexcept { return m_budget; }
        [[nodiscard]] u32 tileCountX() const noexcept { return m_tileCountX; }
        [[nodiscard]] u32 tileCountY() const noexcept { return m_tileCountY; }
        [[nodiscard]] u32 evictionCount() const noexcept { return m_evictions; }
        void clear() noexcept;

    private:
        struct Page
        {
            u32 x{ 0 };
            u32 y{ 0 };
            u64 lastUse{ 0 };
            bool used{ false };
        };

        [[nodiscard]] u64 key(u32 x, u32 y) const noexcept { return static_cast<u64>(y) * m_tileCountX + x; }
        void evictLru() noexcept;

        std::unordered_map<u64, u32> m_pageTable; // tile key -> page index
        std::vector<Page> m_pages;
        u32 m_tileCountX{ 0 };
        u32 m_tileCountY{ 0 };
        u32 m_budget{ 0 };
        u64 m_tick{ 0 };
        u32 m_evictions{ 0 };
    };
}