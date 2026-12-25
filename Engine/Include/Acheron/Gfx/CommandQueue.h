#pragma once

#include <Acheron/Gfx/CommandList.h>
#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

namespace acheron::gfx
{
    // ---------------------------------------------------------------------------------
    // CommandQueue — one D3D12 queue + one timeline fence.
    //
    //   * Every submit signals the fence with a new, monotonically increasing value, so a
    //     SyncPoint{queue, value} identifies "everything submitted up to here".
    //   * Command allocators are pooled and recycled only once their fence value completes
    //     (no per-frame allocator arrays, any number of lists per frame, any thread).
    //   * Cross-queue dependencies are pure GPU waits (ID3D12CommandQueue::Wait), the CPU
    //     never blocks for them.
    // ---------------------------------------------------------------------------------
    class CommandQueue : NonCopyable
    {
    public:
        CommandQueue(GfxDevice& device, QueueType type);
        ~CommandQueue();

        // Returns an open command list (begin() already called). Thread-safe.
        [[nodiscard]] CommandList* acquireList();

        // Closes, executes in order, signals. Lists return to the pool. Thread-safe.
        SyncPoint submit(std::span<CommandList* const> lists);
        SyncPoint submit(CommandList* list) { return submit(std::span<CommandList* const>(&list, 1)); }

        // GPU-side wait for another queue's timeline (no CPU stall).
        void waitFor(const SyncPoint& point);

        // Signals a fresh value covering all work submitted so far.
        SyncPoint signal();

        [[nodiscard]] bool isComplete(u64 value) const;
        [[nodiscard]] u64 completedValue() const;
        void cpuWait(u64 value) const;
        void waitIdle();

        [[nodiscard]] SyncPoint lastSubmitted() const noexcept
        {
            return { m_type, m_lastSignaled.load(std::memory_order_acquire) };
        }
        [[nodiscard]] ID3D12CommandQueue* native() const noexcept { return m_queue.Get(); }
        [[nodiscard]] ID3D12Fence* fence() const noexcept { return m_fence.Get(); }
        [[nodiscard]] QueueType type() const noexcept { return m_type; }
        [[nodiscard]] u64 timestampFrequency() const noexcept { return m_timestampFrequency; }

    private:
        [[nodiscard]] ID3D12CommandAllocator* acquireAllocator();

        GfxDevice& m_device;
        QueueType m_type;
        D3D12_COMMAND_LIST_TYPE m_listType;
        ComPtr<ID3D12CommandQueue> m_queue;
        ComPtr<ID3D12Fence> m_fence;
        std::atomic<u64> m_lastSignaled{ 0 };
        u64 m_nextValue{ 1 };
        u64 m_timestampFrequency{ 1 };

        std::mutex m_submitMutex;
        std::mutex m_poolMutex;
        std::deque<std::pair<u64, ComPtr<ID3D12CommandAllocator>>> m_allocatorPool;  // (fence value, allocator)
        std::vector<std::unique_ptr<CommandList>> m_lists;
        std::vector<CommandList*> m_freeLists;
        std::vector<std::pair<CommandList*, ComPtr<ID3D12CommandAllocator>>> m_openLists;
    };
}
