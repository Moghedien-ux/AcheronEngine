#pragma once

#include <Acheron/Gfx/GfxTypes.h>
#include <Acheron/Gfx/TlsfAllocator.h>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace acheron::gfx
{
    // ---------------------------------------------------------------------------------
    // GpuMemoryAllocator — VRAM sub-allocator for DEFAULT-heap resources.
    //
    // Instead of one CreateCommittedResource (= one OS/kernel allocation) per buffer or
    // texture, we reserve large ID3D12Heaps ("blocks", 256 MiB by default) and place
    // resources inside them with CreatePlacedResource. A TLSF allocator per block tracks
    // free space in 64 KiB pages, so allocation/free are O(1) and fragmentation stays low.
    //
    // Heap categories follow the D3D12 resource heap tier:
    //   Tier 1: buffers / RT+DS textures / other textures need separate heaps.
    //   Tier 2: one category holds everything.
    // Very large resources and resources needing >64 KiB alignment (MSAA) get a dedicated
    // committed allocation.
    // ---------------------------------------------------------------------------------
    class GpuMemoryAllocator : NonCopyable
    {
    public:
        static constexpr u64 kPageSize         = 64ull * 1024ull;
        static constexpr u64 kDefaultBlockSize = 256ull * 1024ull * 1024ull;

        enum Category : u32
        {
            kBuffers = 0,
            kRtDsTextures,
            kOtherTextures,
            kAll,  // resource heap tier 2
            kCategoryCount
        };

        struct Stats
        {
            u64 reservedBytes{ 0 };   // heap blocks + dedicated allocations
            u64 usedBytes{ 0 };       // bytes handed out to resources
            u64 dedicatedBytes{ 0 };
            u64 externalBytes{ 0 };   // reportExternal
            u32 blockCount{ 0 };
            u32 allocationCount{ 0 };
            u64 budgetBytes{ 0 };     // OS-provided local VRAM budget
            u64 currentUsageBytes{ 0 };  // process-wide local VRAM usage reported by DXGI
        };

        // T15.5: bytes per resource name (names shared by several resources are summed).
        struct Owner
        {
            std::string name;
            u64 bytes{ 0 };
            u32 count{ 0 };
        };

        GpuMemoryAllocator() = default;
        ~GpuMemoryAllocator() = default;

        void initialize(ID3D12Device* device, IDXGIAdapter3* adapter, D3D12_RESOURCE_HEAP_TIER tier,
                        u64 blockSize = kDefaultBlockSize);
        void shutdown();

        // Creates a DEFAULT-heap resource, placed when possible.
        void createResource(const D3D12_RESOURCE_DESC& desc, D3D12_RESOURCE_STATES initialState,
                            const D3D12_CLEAR_VALUE* clearValue, std::string_view name,
                            ComPtr<ID3D12Resource>& outResource, GpuAllocation& outAllocation);

        // Must only be called once the GPU no longer uses the resource (GfxDevice defers this).
        void free(const GpuAllocation& allocation);

        [[nodiscard]] Category categoryFor(const D3D12_RESOURCE_DESC& desc) const noexcept;
        [[nodiscard]] D3D12_HEAP_FLAGS heapFlagsFor(Category c) const noexcept;
        [[nodiscard]] Stats stats() const;
        // Copy of the table, largest first.
        [[nodiscard]] std::vector<Owner> owners() const;
        // Memory from heaps created elsewhere (render graph, texture streaming): sets the bytes of that owner.
        void reportExternal(std::string_view name, u64 bytes);
        // Releases every empty heap block, the one normally kept included.
        void trim();
        [[nodiscard]] bool isTier2() const noexcept { return m_tier2; }

    private:
        struct Block
        {
            ComPtr<ID3D12Heap> heap;
            TlsfAllocator tlsf;
            u64 size{ 0 };
        };

        u32 createBlock(Category c, u64 minSize);  // index of the block
        u32 ownerOf(std::string_view name);  // m_mutex held
        void charge(GpuAllocation& a, std::string_view name);
        void release(const GpuAllocation& a);

        ID3D12Device* m_device{ nullptr };
        IDXGIAdapter3* m_adapter{ nullptr };
        bool m_tier2{ false };
        bool m_notZeroedSupported{ true };
        u64 m_blockSize{ kDefaultBlockSize };
        std::vector<Block> m_blocks[kCategoryCount];
        u64 m_usedBytes{ 0 };
        u64 m_dedicatedBytes{ 0 };
        u32 m_allocationCount{ 0 };
        u64 m_externalBytes{ 0 };
        std::vector<Owner> m_owners;
        std::unordered_map<std::string, u32> m_ownerIndex;
        mutable std::mutex m_mutex;
    };
}
