#pragma once

#include <Acheron/Core/Types.h>
#include <unordered_map>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Virtual Shadow Map (VSM) Page Allocator
    //
    // HFW-class virtual shadow mapping: a light-space atlas is divided into
    // fixed shadow pages. Casters request the pages their screen/light-space
    // bounds overlap; a fixed page budget evicts the least-recently-used page.
    // CPU model of the GPU VSM page-table / request pass.
    // ---------------------------------------------------------------------------

    class VirtualShadowMap final
    {
    public:
        void initialize(u32 tilesX, u32 tilesY, u32 pageBudget) noexcept;

        // Request every page overlapping the normalized light-space rect.
        // Returns the resident page count after the request.
        u32 requestRect(f32 u0, f32 v0, f32 u1, f32 v1) noexcept;
        [[nodiscard]] bool isResident(u32 x, u32 y) const noexcept;

        [[nodiscard]] u32 residentCount() const noexcept;
        [[nodiscard]] u32 pageBudget() const noexcept { return m_budget; }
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

        [[nodiscard]] u64 key(u32 x, u32 y) const noexcept { return static_cast<u64>(y) * m_tilesX + x; }
        bool requestPage(u32 x, u32 y) noexcept;
        void evictLru() noexcept;

        std::unordered_map<u64, u32> m_table;
        std::vector<Page> m_pages;
        u32 m_tilesX{ 0 };
        u32 m_tilesY{ 0 };
        u32 m_budget{ 0 };
        u64 m_tick{ 0 };
        u32 m_evictions{ 0 };
    };
}