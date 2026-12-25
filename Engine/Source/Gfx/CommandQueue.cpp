#include <Acheron/Gfx/CommandQueue.h>
#include <Acheron/Gfx/GfxDevice.h>
#include <algorithm>

namespace acheron::gfx
{
    CommandQueue::CommandQueue(GfxDevice& device, QueueType type)
        : m_device(device), m_type(type)
    {
        switch (type)
        {
            case QueueType::Compute: m_listType = D3D12_COMMAND_LIST_TYPE_COMPUTE; break;
            case QueueType::Copy:    m_listType = D3D12_COMMAND_LIST_TYPE_COPY;    break;
            default:                 m_listType = D3D12_COMMAND_LIST_TYPE_DIRECT;  break;
        }

        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type     = m_listType;
        qd.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
        qd.Flags    = D3D12_COMMAND_QUEUE_FLAG_NONE;
        checkHr(device.native()->CreateCommandQueue(&qd, IID_PPV_ARGS(&m_queue)), "CreateCommandQueue");
        setDebugName(m_queue.Get(), std::format("Acheron_{}Queue", queueName(type)));

        checkHr(device.native()->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence)), "CreateFence(queue)");
        setDebugName(m_fence.Get(), std::format("Acheron_{}Fence", queueName(type)));

        if (type != QueueType::Copy || device.caps().copyQueueTimestamps)
        {
            if (FAILED(m_queue->GetTimestampFrequency(&m_timestampFrequency)) || m_timestampFrequency == 0)
            {
                m_timestampFrequency = 1;
            }
        }
    }

    CommandQueue::~CommandQueue()
    {
        waitIdle();
    }

    ID3D12CommandAllocator* CommandQueue::acquireAllocator()
    {
        // Caller holds m_poolMutex.
        if (!m_allocatorPool.empty() && isComplete(m_allocatorPool.front().first))
        {
            ComPtr<ID3D12CommandAllocator> a = std::move(m_allocatorPool.front().second);
            m_allocatorPool.pop_front();
            checkHr(a->Reset(), "CommandAllocator::Reset");
            ID3D12CommandAllocator* raw = a.Get();
            m_openLists.back().second = std::move(a);
            return raw;
        }

        ComPtr<ID3D12CommandAllocator> a;
        checkHr(m_device.native()->CreateCommandAllocator(m_listType, IID_PPV_ARGS(&a)), "CreateCommandAllocator");
        setDebugName(a.Get(), std::format("Acheron_{}Allocator", queueName(m_type)));
        ID3D12CommandAllocator* raw = a.Get();
        m_openLists.back().second = std::move(a);
        return raw;
    }

    CommandList* CommandQueue::acquireList()
    {
        CommandList* list = nullptr;
        ID3D12CommandAllocator* allocator = nullptr;
        {
            std::scoped_lock lock(m_poolMutex);
            if (!m_freeLists.empty())
            {
                list = m_freeLists.back();
                m_freeLists.pop_back();
            }
            else
            {
                m_lists.push_back(std::make_unique<CommandList>(m_device, m_type));
                list = m_lists.back().get();
            }
            m_openLists.emplace_back(list, nullptr);
            allocator = acquireAllocator();
        }
        list->begin(allocator);
        return list;
    }

    SyncPoint CommandQueue::submit(std::span<CommandList* const> lists)
    {
        if (lists.empty()) return lastSubmitted();

        std::array<ID3D12CommandList*, 64> natives{};
        if (lists.size() > natives.size()) throw EngineException("Too many command lists in one submit");
        for (usize i = 0; i < lists.size(); ++i)
        {
            lists[i]->close();
            natives[i] = lists[i]->native();
        }

        u64 value;
        {
            std::scoped_lock lock(m_submitMutex);
            m_queue->ExecuteCommandLists(static_cast<UINT>(lists.size()), natives.data());
            value = m_nextValue++;
            checkHr(m_queue->Signal(m_fence.Get(), value), "Queue::Signal");
            m_lastSignaled.store(value, std::memory_order_release);
        }

        {
            std::scoped_lock lock(m_poolMutex);
            for (CommandList* l : lists)
            {
                auto it = std::find_if(m_openLists.begin(), m_openLists.end(), [l](const auto& p) { return p.first == l; });
                if (it != m_openLists.end())
                {
                    m_allocatorPool.emplace_back(value, std::move(it->second));
                    m_openLists.erase(it);
                }
                m_freeLists.push_back(l);  // a list may be Reset as soon as ExecuteCommandLists returned
            }
        }
        return { m_type, value };
    }

    void CommandQueue::waitFor(const SyncPoint& point)
    {
        if (!point.isValid() || point.queue == m_type) return;  // same-queue work is already ordered
        CommandQueue& other = m_device.queue(point.queue);
        if (other.isComplete(point.value)) return;
        std::scoped_lock lock(m_submitMutex);
        checkHr(m_queue->Wait(other.fence(), point.value), "Queue::Wait");
    }

    SyncPoint CommandQueue::signal()
    {
        std::scoped_lock lock(m_submitMutex);
        const u64 value = m_nextValue++;
        checkHr(m_queue->Signal(m_fence.Get(), value), "Queue::Signal");
        m_lastSignaled.store(value, std::memory_order_release);
        return { m_type, value };
    }

    bool CommandQueue::isComplete(u64 value) const
    {
        return completedValue() >= value;
    }

    u64 CommandQueue::completedValue() const
    {
        const u64 v = m_fence->GetCompletedValue();
        if (v == UINT64_MAX)
        {
            // A removed device reports UINT64_MAX on every fence.
            throwHrFailure(DXGI_ERROR_DEVICE_REMOVED, "Fence::GetCompletedValue");
        }
        return v;
    }

    void CommandQueue::cpuWait(u64 value) const
    {
        if (value == 0 || isComplete(value)) return;
        // A null event handle makes SetEventOnCompletion block until the fence reaches value.
        checkHr(m_fence->SetEventOnCompletion(value, nullptr), "Fence::SetEventOnCompletion");
    }

    void CommandQueue::waitIdle()
    {
        if (!m_queue || !m_fence) return;
        try
        {
            cpuWait(signal().value);
        }
        catch (const EngineException&)
        {
            // Device lost during shutdown — nothing left to wait for.
        }
    }
}
