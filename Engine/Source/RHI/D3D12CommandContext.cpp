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
        (void)m_cmdList.As(&m_cmdList6);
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

        // Acheron 24.0 — Dedicated Hardware Async Compute Queue command list, fence & timestamp profiler
        if (m_device.computeQueue() != nullptr)
        {
            for (u32 i = 0; i < kFramesInFlight; ++i)
            {
                checkHr(m_device.device()->CreateCommandAllocator(
                    D3D12_COMMAND_LIST_TYPE_COMPUTE, IID_PPV_ARGS(&m_asyncAllocators[i])), "CreateAsyncAllocator");
                setDebugName(m_asyncAllocators[i].Get(), std::format(L"Acheron_AsyncAllocator_{}", i));
            }
            checkHr(m_device.device()->CreateCommandList(
                0, D3D12_COMMAND_LIST_TYPE_COMPUTE, m_asyncAllocators[0].Get(), nullptr, IID_PPV_ARGS(&m_asyncCmdList)), "CreateAsyncCmdList");
            setDebugName(m_asyncCmdList.Get(), L"Acheron_AsyncComputeCmdList");
            checkHr(m_asyncCmdList->Close(), "InitialAsyncCmdListClose");

            checkHr(m_device.device()->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_asyncFence)), "CreateAsyncFence");
            m_asyncFenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);

            D3D12_QUERY_HEAP_DESC aqhDesc{};
            aqhDesc.Type  = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
            aqhDesc.Count = kFramesInFlight * kAsyncQueriesPerFrame;
            checkHr(m_device.device()->CreateQueryHeap(&aqhDesc, IID_PPV_ARGS(&m_asyncTimestampHeap)), "CreateAsyncTimestampQueryHeap");

            const auto arbDesc = bufferResourceDesc(static_cast<u64>(aqhDesc.Count) * sizeof(u64));
            checkHr(m_device.device()->CreateCommittedResource(
                &rbHeap, D3D12_HEAP_FLAG_NONE, &arbDesc, D3D12_RESOURCE_STATE_COPY_DEST,
                nullptr, IID_PPV_ARGS(&m_asyncTimestampReadback)), "CreateAsyncTimestampReadback");

            D3D12_RANGE aReadRange{ 0, static_cast<SIZE_T>(aqhDesc.Count) * sizeof(u64) };
            checkHr(m_asyncTimestampReadback->Map(0, &aReadRange, reinterpret_cast<void**>(&m_mappedAsyncTimestamps)), "MapAsyncTimestampReadback");
        }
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
        if (m_asyncTimestampReadback && m_mappedAsyncTimestamps)
        {
            D3D12_RANGE written{ 0, 0 };
            m_asyncTimestampReadback->Unmap(0, &written);
            m_mappedAsyncTimestamps = nullptr;
        }
        if (m_fenceEvent) CloseHandle(m_fenceEvent);
        if (m_asyncFenceEvent) CloseHandle(m_asyncFenceEvent);
    }

    void D3D12CommandContext::waitForFrame(u32 frameSlot)
    {
        const u64 target = m_frameFenceValues[frameSlot];
        if (target != 0 && m_fence->GetCompletedValue() < target)
        {
            checkHr(m_fence->SetEventOnCompletion(target, m_fenceEvent), "Fence::SetEventOnCompletion");
            WaitForSingleObject(m_fenceEvent, INFINITE);
        }
        const u64 asyncTarget = m_asyncFrameFenceValues[frameSlot];
        if (m_asyncFence && asyncTarget != 0 && m_asyncFence->GetCompletedValue() < asyncTarget)
        {
            checkHr(m_asyncFence->SetEventOnCompletion(asyncTarget, m_asyncFenceEvent), "AsyncFence::SetEventOnCompletion");
            WaitForSingleObject(m_asyncFenceEvent, INFINITE);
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

        if (m_mappedAsyncTimestamps && !m_recordedAsyncPasses[frameSlot].empty())
        {
            const u64 freq = m_device.computeTimestampFrequency();
            const u32 baseOffset = frameSlot * kAsyncQueriesPerFrame;
            f32 totalAsyncMs = 0.0f;
            for (const auto& rec : m_recordedAsyncPasses[frameSlot])
            {
                const u64 t0 = m_mappedAsyncTimestamps[baseOffset + rec.startQuery];
                const u64 t1 = m_mappedAsyncTimestamps[baseOffset + rec.endQuery];
                const f32 ms = (t1 >= t0)
                    ? static_cast<f32>(static_cast<f64>(t1 - t0) * 1000.0 / static_cast<f64>(freq))
                    : 0.0f;
                totalAsyncMs += ms;
                Profiler::instance().recordGpuSample(rec.name, ms);
            }
            m_lastAsyncGpuMs = totalAsyncMs;
        }
        else
        {
            m_lastAsyncGpuMs = 0.0f;
        }
        m_recordedAsyncPasses[frameSlot].clear();
        m_asyncQueryCounts[frameSlot] = 0;
        m_openAsyncPassIdx = -1;
        m_asyncPendingBarriers.clear();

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
        m_lastSubmittedGfxFence = signalValue;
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

    ID3D12GraphicsCommandList* D3D12CommandContext::beginAsyncCompute(u32 frameSlot)
    {
        if (!m_asyncCmdList || !m_device.computeQueue()) return nullptr;
        checkHr(m_asyncAllocators[frameSlot]->Reset(), "AsyncAllocator::Reset");
        checkHr(m_asyncCmdList->Reset(m_asyncAllocators[frameSlot].Get(), nullptr), "AsyncCmdList::Reset");
        ID3D12DescriptorHeap* heaps[] = { m_device.srvHeap().native() };
        m_asyncCmdList->SetDescriptorHeaps(1, heaps);
        m_asyncPendingBarriers.clear();
        m_recordedAsyncPasses[frameSlot].clear();
        m_asyncQueryCounts[frameSlot] = 0;
        m_openAsyncPassIdx = -1;
        return m_asyncCmdList.Get();
    }

    void D3D12CommandContext::asyncTransition(ID3D12Resource* resource, D3D12_RESOURCE_STATES& trackedState, D3D12_RESOURCE_STATES newState)
    {
        if (!resource || trackedState == newState) return;
        m_asyncPendingBarriers.push_back(makeTransitionBarrier(resource, trackedState, newState));
        trackedState = newState;
    }

    void D3D12CommandContext::asyncUavBarrier(ID3D12Resource* resource)
    {
        m_asyncPendingBarriers.push_back(makeUavBarrier(resource));
    }

    void D3D12CommandContext::flushAsyncBarriers()
    {
        if (!m_asyncCmdList || m_asyncPendingBarriers.empty()) return;
        m_asyncCmdList->ResourceBarrier(static_cast<UINT>(m_asyncPendingBarriers.size()), m_asyncPendingBarriers.data());
        m_asyncPendingBarriers.clear();
    }

    void D3D12CommandContext::beginAsyncGpuPass(std::string_view name)
    {
        if (!m_asyncCmdList || !m_asyncTimestampHeap) return;
        auto& count = m_asyncQueryCounts[m_activeFrameSlot];
        if (count + 2 > kAsyncQueriesPerFrame) return;

        const u32 startLocal = count++;
        const u32 endLocal   = count++;
        const u32 baseOffset = m_activeFrameSlot * kAsyncQueriesPerFrame;

        m_asyncCmdList->EndQuery(m_asyncTimestampHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, baseOffset + startLocal);
        m_openAsyncPassIdx = static_cast<i32>(m_recordedAsyncPasses[m_activeFrameSlot].size());
        m_recordedAsyncPasses[m_activeFrameSlot].push_back(PassRecord{ std::string(name), startLocal, endLocal });
    }

    void D3D12CommandContext::endAsyncGpuPass()
    {
        if (!m_asyncCmdList || m_openAsyncPassIdx < 0) return;
        const u32 baseOffset = m_activeFrameSlot * kAsyncQueriesPerFrame;
        const auto& rec = m_recordedAsyncPasses[m_activeFrameSlot][static_cast<usize>(m_openAsyncPassIdx)];
        m_asyncCmdList->EndQuery(m_asyncTimestampHeap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, baseOffset + rec.endQuery);
        m_openAsyncPassIdx = -1;
    }

    u64 D3D12CommandContext::submitAsyncCompute(u32 frameSlot)
    {
        if (!m_asyncCmdList || !m_device.computeQueue() || !m_asyncFence) return 0;
        flushAsyncBarriers();

        const u32 numQueries = m_asyncQueryCounts[frameSlot];
        if (numQueries > 0 && m_asyncTimestampHeap && m_asyncTimestampReadback)
        {
            const u32 baseIdx = frameSlot * kAsyncQueriesPerFrame;
            m_asyncCmdList->ResolveQueryData(
                m_asyncTimestampHeap.Get(),
                D3D12_QUERY_TYPE_TIMESTAMP,
                baseIdx,
                numQueries,
                m_asyncTimestampReadback.Get(),
                static_cast<u64>(baseIdx) * sizeof(u64));
        }

        checkHr(m_asyncCmdList->Close(), "AsyncCmdList::Close");
        if (m_lastSubmittedGfxFence > 0)
        {
            checkHr(m_device.computeQueue()->Wait(m_fence.Get(), m_lastSubmittedGfxFence), "ComputeQueue::WaitGfx");
        }

        ID3D12CommandList* lists[] = { m_asyncCmdList.Get() };
        m_device.computeQueue()->ExecuteCommandLists(1, lists);

        const u64 val = m_nextAsyncFenceValue++;
        checkHr(m_device.computeQueue()->Signal(m_asyncFence.Get(), val), "ComputeQueue::Signal");
        m_asyncFrameFenceValues[frameSlot] = val;
        return val;
    }

    void D3D12CommandContext::flushGraphicsMidFrameAndSignal(u32 frameSlot)
    {
        flushBarriers();
        checkHr(m_cmdList->Close(), "MidFrameCmdList::Close");
        ID3D12CommandList* lists[] = { m_cmdList.Get() };
        m_device.graphicsQueue()->ExecuteCommandLists(1, lists);

        const u64 val = m_nextFenceValue++;
        checkHr(m_device.graphicsQueue()->Signal(m_fence.Get(), val), "GraphicsQueue::MidFrameSignal");
        m_lastSubmittedGfxFence = val;
        m_frameFenceValues[frameSlot] = val;

        checkHr(m_cmdList->Reset(m_allocators[frameSlot].Get(), nullptr), "MidFrameCmdList::Reset");
        ID3D12DescriptorHeap* heaps[] = { m_device.srvHeap().native() };
        m_cmdList->SetDescriptorHeaps(1, heaps);
    }

    void D3D12CommandContext::syncGraphicsWaitAsyncCompute(u32 frameSlot, u64 asyncFenceVal)
    {
        flushBarriers();
        checkHr(m_cmdList->Close(), "SyncWaitCmdList::Close");
        ID3D12CommandList* lists[] = { m_cmdList.Get() };
        m_device.graphicsQueue()->ExecuteCommandLists(1, lists);

        const u64 gfxVal = m_nextFenceValue++;
        checkHr(m_device.graphicsQueue()->Signal(m_fence.Get(), gfxVal), "GraphicsQueue::SyncPreWaitSignal");
        m_lastSubmittedGfxFence = gfxVal;
        m_frameFenceValues[frameSlot] = gfxVal;

        if (m_asyncFence && asyncFenceVal != 0)
        {
            checkHr(m_device.graphicsQueue()->Wait(m_asyncFence.Get(), asyncFenceVal), "GraphicsQueue::WaitAsyncCompute");
        }

        checkHr(m_cmdList->Reset(m_allocators[frameSlot].Get(), nullptr), "SyncWaitCmdList::Reset");
        ID3D12DescriptorHeap* heaps[] = { m_device.srvHeap().native() };
        m_cmdList->SetDescriptorHeaps(1, heaps);
    }
}
