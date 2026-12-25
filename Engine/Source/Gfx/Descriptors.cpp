#include <Acheron/Gfx/Descriptors.h>

namespace acheron::gfx
{
    void BindlessDescriptorHeap::initialize(ID3D12Device* device, D3D12_DESCRIPTOR_HEAP_TYPE type,
                                            u32 persistentCapacity, u32 transientPerFrame, std::string_view name)
    {
        m_persistentCapacity = persistentCapacity;
        m_transientPerFrame  = transientPerFrame;

        D3D12_DESCRIPTOR_HEAP_DESC desc{};
        desc.Type           = type;
        desc.NumDescriptors = persistentCapacity + transientPerFrame * kMaxFramesInFlight;
        desc.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        checkHr(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&m_heap)), "CreateDescriptorHeap(bindless)");
        setDebugName(m_heap.Get(), name);

        m_increment = device->GetDescriptorHandleIncrementSize(type);
        m_cpuStart  = m_heap->GetCPUDescriptorHandleForHeapStart();
        m_gpuStart  = m_heap->GetGPUDescriptorHandleForHeapStart();

        m_freeList.clear();
        m_freeList.reserve(persistentCapacity);
        for (u32 i = persistentCapacity; i > 1; --i) m_freeList.push_back(i - 1);  // index 0 reserved

        // Index 0 = null view so a zero-initialised index never reads garbage.
        if (type == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV)
        {
            D3D12_SHADER_RESOURCE_VIEW_DESC nullSrv{};
            nullSrv.Format                  = DXGI_FORMAT_R8G8B8A8_UNORM;
            nullSrv.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D;
            nullSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            nullSrv.Texture2D.MipLevels     = 1;
            device->CreateShaderResourceView(nullptr, &nullSrv, cpu(0));
        }
        else if (type == D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER)
        {
            D3D12_SAMPLER_DESC s{};
            s.Filter   = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
            s.AddressU = s.AddressV = s.AddressW = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
            s.MaxLOD   = D3D12_FLOAT32_MAX;
            device->CreateSampler(&s, cpu(0));
        }
    }

    u32 BindlessDescriptorHeap::allocate()
    {
        std::scoped_lock lock(m_mutex);
        if (m_freeList.empty())
        {
            throw EngineException("Bindless descriptor heap exhausted (persistent range).");
        }
        const u32 idx = m_freeList.back();
        m_freeList.pop_back();
        m_persistentInUse.fetch_add(1, std::memory_order_relaxed);
        return idx;
    }

    void BindlessDescriptorHeap::free(u32 index)
    {
        if (index == 0 || index >= m_persistentCapacity) return;
        std::scoped_lock lock(m_mutex);
        m_freeList.push_back(index);
        m_persistentInUse.fetch_sub(1, std::memory_order_relaxed);
    }

    u32 BindlessDescriptorHeap::allocateTransient(u32 count)
    {
        const u32 offset = m_transientOffset.fetch_add(count, std::memory_order_relaxed);
        if (offset + count > m_transientPerFrame)
        {
            throw EngineException("Bindless descriptor heap exhausted (transient per-frame range).");
        }
        return m_persistentCapacity + m_frameSlot * m_transientPerFrame + offset;
    }

    void BindlessDescriptorHeap::beginFrame(u32 frameSlot)
    {
        m_frameSlot = frameSlot;
        m_transientOffset.store(0, std::memory_order_relaxed);
    }

    void CpuDescriptorHeap::initialize(ID3D12Device* device, D3D12_DESCRIPTOR_HEAP_TYPE type, u32 capacity, std::string_view name)
    {
        m_capacity = capacity;
        D3D12_DESCRIPTOR_HEAP_DESC desc{};
        desc.Type           = type;
        desc.NumDescriptors = capacity;
        desc.Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        checkHr(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&m_heap)), "CreateDescriptorHeap(cpu)");
        setDebugName(m_heap.Get(), name);

        m_increment = device->GetDescriptorHandleIncrementSize(type);
        m_cpuStart  = m_heap->GetCPUDescriptorHandleForHeapStart();
        m_freeList.clear();
        m_freeList.reserve(capacity);
        for (u32 i = capacity; i > 0; --i) m_freeList.push_back(i - 1);
    }

    u32 CpuDescriptorHeap::allocate()
    {
        std::scoped_lock lock(m_mutex);
        if (m_freeList.empty()) throw EngineException("CPU descriptor heap exhausted.");
        const u32 idx = m_freeList.back();
        m_freeList.pop_back();
        return idx;
    }

    void CpuDescriptorHeap::free(u32 index)
    {
        if (index >= m_capacity) return;
        std::scoped_lock lock(m_mutex);
        m_freeList.push_back(index);
    }
}
