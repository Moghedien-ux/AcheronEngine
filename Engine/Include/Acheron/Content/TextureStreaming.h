#pragma once

#include <Acheron/Core/Types.h>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — Texture Streaming & Virtual Texture Page Table
    //
    // Content/streaming tooling that decides which mip of each texture is
    // required for the current camera (a physically-based texel:Pixel density
    // planner) and manages a bounded, LRU-evicted pool of virtual-texture pages
    // (the sparse "page table" that a virtual texturing / SVT runtime samples).
    //
    // Pure CPU and deterministic: the same planner drives the cook-time
    // residency report and the runtime streaming request queue.
    // ---------------------------------------------------------------------------

    struct TextureAssetInfo
    {
        std::string name;
        u32  width{ 1 };
        u32  height{ 1 };
        u32  mipCount{ 1 };
        u32  bytesPerPixel{ 4 };
        u32  tileSize{ 128 }; // virtual-texture page edge length (texels)

        [[nodiscard]] u64 fullMipBytes() const noexcept
        {
            return static_cast<u64>(width) * height * bytesPerPixel;
        }
    };

    struct TexturePageCoord
    {
        u32 textureId{ 0 };
        u32 mip{ 0 };
        i32 tileX{ 0 };
        i32 tileY{ 0 };
        bool operator==(const TexturePageCoord& o) const noexcept
        {
            return textureId == o.textureId && mip == o.mip && tileX == o.tileX && tileY == o.tileY;
        }
    };

    class TextureStreamingPlanner final
    {
    public:
        // Choose the mip level that yields ~1:1 texel:pixel density for the
        // given fraction of the screen the texture covers (0..1).
        // Higher coverage -> lower (sharper) mip. Result is clamped to the mip chain.
        [[nodiscard]] static u32 desiredMip(
            const TextureAssetInfo& tex,
            f32  screenCoverage,
            u32  screenWidth,
            u32  screenHeight) noexcept;

        // Build the full desired-residency mip list for a set of textures given
        // their individual screen coverages.
        static std::vector<u32> desiredMips(
            const std::vector<TextureAssetInfo>& textures,
            const std::vector<f32>&              coverages,
            u32  screenWidth,
            u32  screenHeight);
    };

    struct TexturePage
    {
        TexturePageCoord coord{};
        u64  lastAccess{ 0 };
        u64  sizeBytes{ 0 };
        bool resident{ false };
        bool pinned{ false };
    };

    struct TextureStreamingStats
    {
        u32 residentPages{ 0 };
        u32 pinnedPages{ 0 };
        u64 residentBytes{ 0 };
        u64 budgetBytes{ 0 };
        u32 evictions{ 0 };
        u32 cacheHits{ 0 };
        u32 cacheMisses{ 0 };
    };

    class VirtualTexturePageTable final
    {
    public:
        explicit VirtualTexturePageTable(u64 budgetBytes = 256ull * 1024 * 1024);

        void setBudget(u64 budgetBytes) noexcept { m_budgetBytes = budgetBytes; }
        [[nodiscard]] u64 budget() const noexcept { return m_budgetBytes; }

        // Request (touch) a page. Returns a stable pageId. Touches update LRU
        // order and may trigger eviction to stay within budget.
        u32 requestPage(const TexturePageCoord& coord, u64 pageBytes);

        [[nodiscard]] bool isResident(const TexturePageCoord& coord) const;
        [[nodiscard]] bool isPinned(const TexturePageCoord& coord) const;

        void pin(const TexturePageCoord& coord, u64 pageBytes);
        void unpin(const TexturePageCoord& coord);

        // Evict least-recently-used unpinned pages until residentBytes <= budget.
        void evictToBudget();

        [[nodiscard]] TextureStreamingStats stats() const;
        [[nodiscard]] u32 pageCount() const noexcept { return static_cast<u32>(m_pages.size()); }
        void clear();

    private:
        struct PageKeyHash
        {
            [[nodiscard]] usize operator()(const TexturePageCoord& c) const noexcept
            {
                u64 h = 1469598103934665603ull;
                auto mix = [&](u64 v) { h ^= v; h *= 1099511628211ull; };
                mix(c.textureId);
                mix(c.mip);
                mix(static_cast<u32>(c.tileX));
                mix(static_cast<u32>(c.tileY));
                return static_cast<usize>(h);
            }
        };

        std::unordered_map<TexturePageCoord, u32, PageKeyHash> m_lookup;
        std::vector<TexturePage> m_pages;
        u64 m_budgetBytes{ 0 };
        u64 m_tick{ 0 };
        u32 m_evictions{ 0 };
        u32 m_hits{ 0 };
        u32 m_misses{ 0 };
    };
}