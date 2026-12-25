#include <Acheron/RHI/D3D12CommandContext.h>
#include <Acheron/Core/Profiler.h>

namespace acheron::rhi
{
    D3D12CommandContext::D3D12CommandContext(D3D12Device& device)
        : m_device(device)
    {
        for (u32 i = 0; i < kFramesInFlight; ++i)
        {
            checkHr(m_device.device()->CreateCommandAllocator(
                D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&m_allocators[i])), "CreateCommandAllocator");
            setDebugName(m_allocators[i].Get(), std::format(L"Acheron_CmdAllocator_{}", i));
        }

        checkHr(m_device.device()->CreateCommandList(
            0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_allocators[0].Get(), nullptr, IID_PPV_ARGS(&m_cmdList)), "CreateCommandList");
        (void)m_cmdList.As(&m_cmdList4);
        setDebugName(m_cmdList.Get(), L"Acheron_MainCmdList");
        checkHr(m_cmdList->Close(), "InitialCmdListClose");

        checkHr(m_device.device()->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_fence)), "CreateFrameFence");
        m_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);

        // GPU Timestamp query heap + readback buffer
        D3D12_QUERY_HEAP_DESC qhDesc{};
        qhDesc.Type  = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
        qhDesc.Count = kFramesInFlight * kQueriesPerFrame;
        checkHr(m_device.device()->CreateQueryHeap(&qhDesc, IID_PPV_ARGS(&m_timestampHeap)), "CreateTimestampQueryHeap");

        const auto rbHeap = heapProps(D3D12_HEAP_TYPE_READBACK);
        const auto rbDesc = bufferResourceDesc(static_cast<u64>(qhDesc.Count) * sizeof(u64));
        checkHr(m_device.device()->CreateCommittedResource(
            &rbHeap, D3D12_HEAP_FLAG_NONE, &rbDesc, D3D12_RESOURCE_STATE_COPY_DEST,
            nullptr, IID_PPV_ARGS(&m_timestampReadback)), "CreateTimestampReadback");

        D3D12_RANGE readRange{ 0, static_cast<SIZE_T>(qhDesc.Count) * sizeof(u64) };
        checkHr(m_timestampReadback->Map(0, &readRange, reinterpret_cast<void**>(&m_mappedTimestamps)), "MapTimestampReadback");
    }

    D3D12CommandContext::~D3D12CommandContext()
    {
        waitForAllFrames();
        if (m_timestampReadback && m_mappedTimestamps)
        {
            D3D12_RANGE written{ 0, 0 };
            m_timestampReadback->Unmap(0, &written);
            m_mappedTimestamps = nullptr;
        }
        if (m_fenceEvent) CloseHandle(m_fenceEvent);
    }

    void D3D12CommandContext::waitForFrame(u32 frameSlot)
    {
        const u64 target = m_frameFenceValues[frameSlot];
        if (target == 0) return;
        if (m_fence->GetCompletedValue() < target)
        {
            checkHr(m_fence->SetEventOnCompletion(target, m_fenceEvent), "Fence::SetEventOnCompletion");
            WaitForSingleObject(m_fenceEvent, INFINITE);
        }
    }

    void D3D12CommandContext::waitForAllFrames()
    {
        for (u32 i = 0; i < kFramesInFlight; ++i)
        {
            waitForFrame(i);
        }
    }

    void D3D12CommandContext::beginFrame(u32 frameSlot)
    {
        m_activeFrameSlot = frameSlot;
        waitForFrame(frameSlot);

        // Read back resolved GPU pass timestamps from this completed frame slot
        if (m_mappedTimestamps && !m_recordedPasses[frameSlot].empty())
        {
            const u64 freq = m_device.gpuTimestampFrequency();
            const u32 baseOffset = frameSlot * kQueriesPerFrame;
            for (const auto& rec : m_recordedPasses[frameSlot])
            {
                const u64 t0 = m_mappedTimestamps[baseOffset + rec.startQuery];
                const u64 t1 = m_mappedTimestamps[baseOffset + rec.endQuery];
                const f32 ms = (t1 >= t0)
                    ? static_cast<f32>(static_cast<f64>(t1 - t0) * 1000.0 / static_cast<f64>(freq))
                    : 0.0f;
                Profiler::instance().recordGpuSample(rec.name, ms);
            }
        }

        m_recordedPasses[frameSlot].clear();
        m_queryCounts[frameSlot] = 0;
        m_openPassIdx = -1;
        m_pendingBarriers.clear();

        checkHr(m_allocators[frameSlot]->Reset(), "CommandAllocator::Reset");
        checkHr(m_cmdList->Reset(m_allocators[frameSlot].Get(), nullptr), "CommandList::Reset");
    }

    void D3D12CommandContext::endFrameAndSubmit(u32 frameSlot)
    {
        flushBarriers();

        const u32 numQueries = m_queryCounts[frameSlot];
        if (numQueries > 0)
        {
            const u32 baseIdx = frameSlot * kQueriesPerFrame;
            m_cmdList->ResolveQueryData(
                m_timestampHeap.Get(),
                D3D12_QUERY_TYPE_TIMESTAMP,
                baseIdx,
                numQueries,
                m_timestampReadback.Get(),
                static_cast<u64>(baseIdx) * sizeof(u64));
        }

        checkHr(m_cmdList->Close(), "CommandList::Close");
        ID3D12CommandList* lists[] = { m_cmdList.Get() };
        m_device.graphicsQueue()->ExecuteCommandLists(1, lists);

        const u64 signalValue = m_nextFenceValue++;
        checkHr(m_device.graphicsQueue()->Signal(m_fence.Get(), signalValue), "GraphicsQueue::Signal");
        m_frameFenceValues[frameSlot] = signalValue;
    }

    void D3D12CommandContext::transition(ID3D12Resource* resource, D3D12_RESOURCE_STATES& trackedState, D3D12_RESOURCE_STATES newState)
    {
        if (!resource || trackedState == newState) return;
        m_pendingBarriers.push_back(makeTransitionBarrier(resource, trackedState, newState));
        trackedState = newState;
    }

    void D3D12CommandContext::uavBarrier(ID3D12Resource* resource)
    {
        m_pendingBarriers.push_back(makeUavBarrier(resource));
    }

    void D3D12CommandContext::flushBarriers()
    {
        if (m_pendingBarriers.empty()) return;
        m_cmdList->ResourceBarrier(static_cast<UINT>(m_pendingBarriers.size()), m_pendingBarriers.data());
        m_pendingBarriers.clear();
    }

    void D3D12CommandContext::beginGpuPass(std::string_view name)
    {
        auto& count = m_queryCounts[m_activeFrameSlot];
        if (count + 2 > kQueriesPerFrame) return;

        const u32 startLocal = count++;
        const u32 endLocal   = count++;
        const u32 baseOffset = m_activeFrameSlot * kQueriesPerFrame;

        m_cmdList->EndQuery(m_timestampHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, baseOffset + startLocal);
        m_openPassIdx = static_cast<i32>(m_recordedPasses[m_activeFrameSlot].size());
        m_recordedPasses[m_activeFrameSlot].push_back(PassRecord{ std::string(name), startLocal, endLocal });
    }

    void D3D12CommandContext::endGpuPass()
    {
        if (m_openPassIdx < 0) return;
        const u32 baseOffset = m_activeFrameSlot * kQueriesPerFrame;
        const auto& rec = m_recordedPasses[m_activeFrameSlot][static_cast<usize>(m_openPassIdx)];
        m_cmdList->EndQuery(m_timestampHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, baseOffset + rec.endQuery);
        m_openPassIdx = -1;
    }
}
