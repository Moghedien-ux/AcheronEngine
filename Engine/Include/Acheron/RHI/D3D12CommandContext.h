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
        static constexpr u32 kMaxTimestampPasses      = 64;
        static constexpr u32 kQueriesPerFrame         = kMaxTimestampPasses * 2;
        static constexpr u32 kMaxAsyncTimestampPasses = 16;
        static constexpr u32 kAsyncQueriesPerFrame    = kMaxAsyncTimestampPasses * 2;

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

        // Acheron 24.0 — Dedicated Hardware Async Compute Queue & Cross-Queue Fence Sync
        ID3D12GraphicsCommandList* beginAsyncCompute(u32 frameSlot);
        void asyncTransition(ID3D12Resource* resource, D3D12_RESOURCE_STATES& trackedState, D3D12_RESOURCE_STATES newState);
        void asyncUavBarrier(ID3D12Resource* resource = nullptr);
        void flushAsyncBarriers();
        void beginAsyncGpuPass(std::string_view name);
        void endAsyncGpuPass();
        u64  submitAsyncCompute(u32 frameSlot);
        void flushGraphicsMidFrameAndSignal(u32 frameSlot);
        void syncGraphicsWaitAsyncCompute(u32 frameSlot, u64 asyncFenceVal);

        [[nodiscard]] bool hasAsyncCompute() const noexcept { return m_asyncCmdList != nullptr; }
        [[nodiscard]] f32 lastAsyncGpuMs() const noexcept { return m_lastAsyncGpuMs; }

        [[nodiscard]] ID3D12GraphicsCommandList* cmdList() const noexcept { return m_cmdList.Get(); }
        [[nodiscard]] ID3D12GraphicsCommandList4* cmdList4() const noexcept { return m_cmdList4.Get(); }
        [[nodiscard]] ID3D12GraphicsCommandList6* cmdList6() const noexcept { return m_cmdList6.Get(); }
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
        ComPtr<ID3D12GraphicsCommandList6> m_cmdList6;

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

        // Dedicated Async Compute Queue state
        u64 m_lastSubmittedGfxFence{ 0 };
        std::array<ComPtr<ID3D12CommandAllocator>, kFramesInFlight> m_asyncAllocators{};
        ComPtr<ID3D12GraphicsCommandList> m_asyncCmdList;
        ComPtr<ID3D12Fence> m_asyncFence;
        HANDLE m_asyncFenceEvent{ nullptr };
        u64 m_nextAsyncFenceValue{ 1 };
        std::array<u64, kFramesInFlight> m_asyncFrameFenceValues{};
        std::vector<D3D12_RESOURCE_BARRIER> m_asyncPendingBarriers;
        ComPtr<ID3D12QueryHeap> m_asyncTimestampHeap;
        ComPtr<ID3D12Resource> m_asyncTimestampReadback;
        u64* m_mappedAsyncTimestamps{ nullptr };
        std::array<std::vector<PassRecord>, kFramesInFlight> m_recordedAsyncPasses{};
        std::array<u32, kFramesInFlight> m_asyncQueryCounts{};
        i32 m_openAsyncPassIdx{ -1 };
        f32 m_lastAsyncGpuMs{ 0.0f };
    };
}
