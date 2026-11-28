#include <Acheron/RHI/D3D12Buffer.h>
#include <cstring>

namespace acheron::rhi
{
    void GpuBuffer::createStatic(
        D3D12Device& device,
        const void* data,
        u64 byteSize,
        D3D12_RESOURCE_STATES finalState,
        std::wstring_view debugName)
    {
        m_byteSize = byteSize;
        if (byteSize == 0) return;

        const auto defHeap = heapProps(D3D12_HEAP_TYPE_DEFAULT);
        const auto bufDesc = bufferResourceDesc(byteSize);
        checkHr(device.device()->CreateCommittedResource(
            &defHeap, D3D12_HEAP_FLAG_NONE, &bufDesc,
            D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&m_resource)), "CreateStaticGpuBuffer");
        setDebugName(m_resource.Get(), debugName);

        if (!data) return;

        ComPtr<ID3D12Resource> staging;
        const auto upHeap = heapProps(D3D12_HEAP_TYPE_UPLOAD);
        checkHr(device.device()->CreateCommittedResource(
            &upHeap, D3D12_HEAP_FLAG_NONE, &bufDesc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&staging)), "CreateStagingBuffer");

        void* mapped = nullptr;
        D3D12_RANGE emptyRead{ 0, 0 };
        checkHr(staging->Map(0, &emptyRead, &mapped), "StagingBuffer::Map");
        std::memcpy(mapped, data, static_cast<usize>(byteSize));
        staging->Unmap(0, nullptr);

        device.executeImmediate([&](ID3D12GraphicsCommandList* cmd) {
            const auto toCopy = makeTransitionBarrier(m_resource.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
            cmd->ResourceBarrier(1, &toCopy);
            cmd->CopyBufferRegion(m_resource.Get(), 0, staging.Get(), 0, byteSize);
            const auto toFinal = makeTransitionBarrier(m_resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST, finalState);
            cmd->ResourceBarrier(1, &toFinal);
        });
    }

    UploadRingBuffer::~UploadRingBuffer()
    {
        if (m_buffer && m_mappedBase)
        {
            m_buffer->Unmap(0, nullptr);
            m_mappedBase = nullptr;
        }
    }

    void UploadRingBuffer::initialize(D3D12Device& device, u64 bytesPerFrame)
    {
        m_bytesPerFrame = alignUp(bytesPerFrame, 256);
        const u64 totalBytes = m_bytesPerFrame * kFramesInFlight;

        const auto upHeap = heapProps(D3D12_HEAP_TYPE_UPLOAD);
        const auto desc   = bufferResourceDesc(totalBytes);
        checkHr(device.device()->CreateCommittedResource(
            &upHeap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&m_buffer)), "CreateUploadRingBuffer");
        setDebugName(m_buffer.Get(), L"Acheron_UploadRingBuffer");

        D3D12_RANGE emptyRead{ 0, 0 };
        checkHr(m_buffer->Map(0, &emptyRead, reinterpret_cast<void**>(&m_mappedBase)), "MapUploadRingBuffer");
        m_gpuBase = m_buffer->GetGPUVirtualAddress();
        m_frameOffsets.fill(0);
    }

    void UploadRingBuffer::resetFrame(u32 frameSlot)
    {
        m_frameOffsets[frameSlot] = 0;
    }

    DynamicAllocation UploadRingBuffer::allocate(u32 frameSlot, u64 byteSize, u64 alignment)
    {
        const u64 alignedOffset = alignUp(m_frameOffsets[frameSlot], alignment);
        if (alignedOffset + byteSize > m_bytesPerFrame)
        {
            throw EngineException("UploadRingBuffer frame slice overflow!");
        }

        const u64 globalOffset = static_cast<u64>(frameSlot) * m_bytesPerFrame + alignedOffset;
        m_frameOffsets[frameSlot] = alignedOffset + byteSize;

        return DynamicAllocation{
            .cpuPtr     = m_mappedBase + globalOffset,
            .gpuAddress = m_gpuBase + globalOffset,
            .offset     = globalOffset,
            .size       = byteSize
        };
    }
}
