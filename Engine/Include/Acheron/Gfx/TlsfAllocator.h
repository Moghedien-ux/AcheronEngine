#pragma once

#include <Acheron/Core/Types.h>
#include <array>
#include <vector>

namespace acheron::gfx
{
    // ---------------------------------------------------------------------------------
    // TlsfAllocator — O(1) Two-Level Segregated Fit *offset* allocator.
    //
    // It manages an abstract range [0, capacity) measured in "units" (the caller decides
    // what a unit is: 64 KiB pages for GPU heaps, bytes for buffer sub-ranges, ...).
    // It never touches the memory itself, so the same code sub-allocates ID3D12Heaps,
    // shared geometry buffers, descriptor ranges, etc.
    //
    //   * allocate/free are O(1): two bitmap scans + list operations.
    //   * Freed blocks are coalesced immediately with free physical neighbours.
    //   * First level = power-of-two size class, second level = 16 linear subdivisions,
    //     which bounds internal fragmentation of the search to ~6%.
    // ---------------------------------------------------------------------------------
    class TlsfAllocator
    {
    public:
        struct Allocation
        {
            u32 offset{ kInvalidIndex };
            u32 size{ 0 };
            u32 node{ kInvalidIndex };

            [[nodiscard]] bool isValid() const noexcept { return node != kInvalidIndex; }
        };

        struct Stats
        {
            u32 capacity{ 0 };
            u32 freeUnits{ 0 };
            u32 allocationCount{ 0 };
            u32 freeBlockCount{ 0 };
            u32 largestFreeBlock{ 0 };
        };

        TlsfAllocator() = default;
        explicit TlsfAllocator(u32 capacity) { reset(capacity); }

        void reset(u32 capacity);
        void grow(u32 capacity);  // T13.7: more room behind the end; what is allocated stays

        // `alignment` is in units and may be any positive value (not only powers of two).
        [[nodiscard]] Allocation allocate(u32 size, u32 alignment = 1);
        void free(u32 node);
        void free(const Allocation& a) { free(a.node); }

        [[nodiscard]] u32 capacity() const noexcept { return m_capacity; }
        [[nodiscard]] u32 freeUnits() const noexcept { return m_freeUnits; }
        [[nodiscard]] u32 allocationCount() const noexcept { return m_allocationCount; }
        [[nodiscard]] bool isEmpty() const noexcept { return m_allocationCount == 0; }
        [[nodiscard]] Stats stats() const;

    private:
        static constexpr u32 kSlLog2   = 4;
        static constexpr u32 kSlCount  = 1u << kSlLog2;
        static constexpr u32 kFlCount  = 32 - kSlLog2 + 1;
        static constexpr u32 kBinCount = kFlCount * kSlCount;
        static constexpr u32 kNone     = kInvalidIndex;

        struct Node
        {
            u32 offset{ 0 };
            u32 size{ 0 };
            u32 prevPhys{ kNone };
            u32 nextPhys{ kNone };
            u32 prevFree{ kNone };
            u32 nextFree{ kNone };
            bool used{ false };
            bool alive{ false };
        };

        static void mapInsert(u32 size, u32& fl, u32& sl) noexcept;
        static void mapSearch(u32 size, u32& fl, u32& sl) noexcept;

        [[nodiscard]] u32 newNode();
        void releaseNode(u32 idx);
        void insertFree(u32 idx);
        void removeFree(u32 idx);
        [[nodiscard]] u32 findFree(u32 fl, u32 sl) const noexcept;

        std::vector<Node> m_nodes;
        std::vector<u32> m_spareNodes;
        std::array<u32, kBinCount> m_heads{};
        std::array<u32, kFlCount> m_slBitmap{};
        u32 m_flBitmap{ 0 };
        u32 m_capacity{ 0 };
        u32 m_freeUnits{ 0 };
        u32 m_allocationCount{ 0 };
    };
}
