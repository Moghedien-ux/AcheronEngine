#include <Acheron/RHI/D3D12DescriptorHeap.h>

namespace acheron::rhi
{
    void DescriptorHeap::initialize(
        ID3D12Device* device,
        D3D12_DESCRIPTOR_HEAP_TYPE type,
        u32 capacity,
        bool shaderVisible,
        u32 reservedPrefixCount,
        std::wstring_view debugName)
    {
        m_type           = type;
        m_capacity       = capacity;
        m_reservedPrefix = reservedPrefixCount;
        m_shaderVisible  = shaderVisible;
        m_descriptorSize = device->GetDescriptorHandleIncrementSize(type);

        D3D12_DESCRIPTOR_HEAP_DESC desc{};
        desc.Type           = type;
        desc.NumDescriptors = capacity;
        desc.Flags          = shaderVisible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        desc.NodeMask       = 0;

        checkHr(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&m_heap)), "CreateDescriptorHeap");
        setDebugName(m_heap.Get(), debugName);

        m_cpuStart = m_heap->GetCPUDescriptorHandleForHeapStart();
        m_gpuStart = shaderVisible ? m_heap->GetGPUDescriptorHandleForHeapStart() : D3D12_GPU_DESCRIPTOR_HANDLE{ 0 };

        m_freeList.clear();
        m_freeList.reserve(capacity - reservedPrefixCount);
        for (u32 i = capacity; i > reservedPrefixCount; --i)
        {
            m_freeList.push_back(i - 1);
        }
    }

    DescriptorHandle DescriptorHeap::allocate()
    {
        std::scoped_lock lock(m_mutex);
        if (m_freeList.empty())
        {
            throw EngineException("DescriptorHeap exhausted! Increase heap capacity.");
        }
        const u32 idx = m_freeList.back();
        m_freeList.pop_back();
        return handleAt(idx);
    }

    void DescriptorHeap::free(u32 index)
    {
        if (index == kInvalidIndex || index < m_reservedPrefix || index >= m_capacity) return;
        std::scoped_lock lock(m_mutex);
        m_freeList.push_back(index);
    }

    void DescriptorHeap::free(const DescriptorHandle& handle)
    {
        free(handle.index);
    }

    DescriptorHandle DescriptorHeap::handleAt(u32 index) const noexcept
    {
        DescriptorHandle h{};
        h.index = index;
        h.cpu.ptr = m_cpuStart.ptr + static_cast<SIZE_T>(index) * m_descriptorSize;
        if (m_shaderVisible)
        {
            h.gpu.ptr = m_gpuStart.ptr + static_cast<UINT64>(index) * m_descriptorSize;
        }
        return h;
    }

    u32 DescriptorHeap::indexFromCpu(D3D12_CPU_DESCRIPTOR_HANDLE cpu) const noexcept
    {
        if (cpu.ptr < m_cpuStart.ptr || m_descriptorSize == 0) return kInvalidIndex;
        const SIZE_T offset = cpu.ptr - m_cpuStart.ptr;
        const u32 idx = static_cast<u32>(offset / m_descriptorSize);
        return idx < m_capacity ? idx : kInvalidIndex;
    }
}
