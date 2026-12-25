#pragma once

#include <Acheron/RHI/D3D12Device.h>
#include <array>
#include <string>
#include <vector>

namespace acheron::rhi
{
    class D3D12CommandContext final : NonCopyable
    {
    public:
        static constexpr u32 kMaxTimestampPasses = 32;
        static constexpr u32 kQueriesPerFrame    = kMaxTimestampPasses * 2;

        explicit D3D12CommandContext(D3D12Device& device);
        ~D3D12CommandContext();

        // Wait for previous GPU use of frameSlot, reset allocator & command list, read back completed GPU timings
        void beginFrame(u32 frameSlot);

        // Close, execute on graphics queue, signal fence for frameSlot
        void endFrameAndSubmit(u32 frameSlot);

        void waitForFrame(u32 frameSlot);
        void waitForAllFrames();

        // Resource barrier batching
        void transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES& trackedState, D3D12_RESOURCE_STATES newState);
        void uavBarrier(ID3D12Resource* resource = nullptr);
        void flushBarriers();

        // GPU hardware timestamp profiling
        void beginGpuPass(std::string_view name);
        void endGpuPass();

        [[nodiscard]] ID3D12GraphicsCommandList* cmdList() const noexcept { return m_cmdList.Get(); }
        [[nodiscard]] ID3D12GraphicsCommandList4* cmdList4() const noexcept { return m_cmdList4.Get(); }
        [[nodiscard]] u32 activeFrameSlot() const noexcept { return m_activeFrameSlot; }

    private:
        struct PassRecord
        {
            std::string name;
            u32 startQuery{ 0 };
            u32 endQuery{ 0 };
        };

        D3D12Device& m_device;
        std::array<ComPtr<ID3D12CommandAllocator>, kFramesInFlight> m_allocators{};
        ComPtr<ID3D12GraphicsCommandList> m_cmdList;
        ComPtr<ID3D12GraphicsCommandList4> m_cmdList4;

        ComPtr<ID3D12Fence> m_fence;
        HANDLE m_fenceEvent{ nullptr };
        u64 m_nextFenceValue{ 1 };
        std::array<u64, kFramesInFlight> m_frameFenceValues{};
        u32 m_activeFrameSlot{ 0 };

        std::vector<D3D12_RESOURCE_BARRIER> m_pendingBarriers;

        // GPU Timestamp profiling
        ComPtr<ID3D12QueryHeap> m_timestampHeap;
        ComPtr<ID3D12Resource> m_timestampReadback;
        u64* m_mappedTimestamps{ nullptr };
        std::array<std::vector<PassRecord>, kFramesInFlight> m_recordedPasses{};
        std::array<u32, kFramesInFlight> m_queryCounts{};
        i32 m_openPassIdx{ -1 };
    };
}
