#include <Acheron/Gfx/GpuMemory.h>
#include <algorithm>

namespace acheron::gfx
{
    void GpuMemoryAllocator::initialize(ID3D12Device* device, IDXGIAdapter3* adapter, D3D12_RESOURCE_HEAP_TIER tier, u64 blockSize)
    {
        m_device    = device;
        m_adapter   = adapter;
        m_tier2     = (tier >= D3D12_RESOURCE_HEAP_TIER_2);
        m_blockSize = alignUp(blockSize, kPageSize);
        GFX_LOG_INFO("GPU memory: resource heap tier {}, {} MiB blocks, TLSF placement in 64 KiB pages.",
            m_tier2 ? 2 : 1, m_blockSize >> 20);
    }

    void GpuMemoryAllocator::shutdown()
    {
        std::scoped_lock lock(m_mutex);
        for (auto& list : m_blocks)
        {
            for (auto& b : list)
            {
                if (!b.tlsf.isEmpty())
                {
                    GFX_LOG_WARN("GPU memory block released with {} live allocations (leak).", b.tlsf.allocationCount());
                }
            }
            list.clear();
        }
    }

    GpuMemoryAllocator::Category GpuMemoryAllocator::categoryFor(const D3D12_RESOURCE_DESC& desc) const noexcept
    {
        if (m_tier2) return kAll;
        if (desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) return kBuffers;
        if (desc.Flags & (D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET | D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)) return kRtDsTextures;
        return kOtherTextures;
    }

    D3D12_HEAP_FLAGS GpuMemoryAllocator::heapFlagsFor(Category c) const noexcept
    {
        switch (c)
        {
            case kBuffers:       return D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS;
            case kRtDsTextures:  return D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES;
            case kOtherTextures: return D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES;
            default:             return D3D12_HEAP_FLAG_ALLOW_ALL_BUFFERS_AND_TEXTURES;
        }
    }

    u32 GpuMemoryAllocator::ownerOf(std::string_view name)
    {
        std::string key(name.empty() ? std::string_view("(unnamed)") : name);
        const auto [it, added] = m_ownerIndex.try_emplace(key, static_cast<u32>(m_owners.size()));
        if (added) m_owners.push_back({ std::move(key), 0, 0 });
        return it->second;
    }

    void GpuMemoryAllocator::charge(GpuAllocation& a, std::string_view name)
    {
        a.owner = ownerOf(name);
        m_owners[a.owner].bytes += a.size;
        ++m_owners[a.owner].count;
    }

    void GpuMemoryAllocator::release(const GpuAllocation& a)
    {
        if (a.owner >= m_owners.size()) return;
        Owner& o = m_owners[a.owner];
        o.bytes -= (std::min)(o.bytes, a.size);
        if (o.count > 0) --o.count;
    }

    void GpuMemoryAllocator::reportExternal(std::string_view name, u64 bytes)
    {
        std::scoped_lock lock(m_mutex);
        Owner& o = m_owners[ownerOf(name)];
        m_externalBytes = m_externalBytes - o.bytes + bytes;
        o.bytes = bytes;
        o.count = bytes > 0 ? 1u : 0u;
    }

    std::vector<GpuMemoryAllocator::Owner> GpuMemoryAllocator::owners() const
    {
        std::vector<Owner> out;
        {
            std::scoped_lock lock(m_mutex);
            for (const Owner& o : m_owners)
                if (o.bytes > 0) out.push_back(o);
        }
        std::sort(out.begin(), out.end(), [](const Owner& a, const Owner& b) { return a.bytes > b.bytes; });
        return out;
    }

    void GpuMemoryAllocator::trim()
    {
        std::scoped_lock lock(m_mutex);
        for (auto& blocks : m_blocks)
        {
            for (Block& b : blocks)
                if (b.heap && b.tlsf.isEmpty())  // allocations name their block by index, so the entry stays and is used again
                {
                    b.heap.Reset();
                    b.size = 0;
                }
            while (!blocks.empty() && !blocks.back().heap) blocks.pop_back();
        }
    }

    u32 GpuMemoryAllocator::createBlock(Category c, u64 minSize)
    {
        u64 size = alignUp((std::max)(m_blockSize, minSize), kPageSize);

        D3D12_HEAP_DESC hd{};
        hd.SizeInBytes     = size;
        hd.Properties      = heapProperties(D3D12_HEAP_TYPE_DEFAULT);
        hd.Alignment       = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
        hd.Flags           = heapFlagsFor(c);

        ComPtr<ID3D12Heap> heap;
        HRESULT hr = E_FAIL;
        if (m_notZeroedSupported)
        {
            // Skipping the OS zero-fill makes block creation much cheaper; every resource we
            // place is initialised (uploaded/cleared/discarded) before it is read anyway.
            D3D12_HEAP_DESC nz = hd;
            nz.Flags |= D3D12_HEAP_FLAG_CREATE_NOT_ZEROED;
            hr = m_device->CreateHeap(&nz, IID_PPV_ARGS(&heap));
            if (FAILED(hr) && hr != E_OUTOFMEMORY) m_notZeroedSupported = false;
        }
        if (!heap)
        {
            hr = m_device->CreateHeap(&hd, IID_PPV_ARGS(&heap));
            if (hr == E_OUTOFMEMORY && size > alignUp(minSize, kPageSize))
            {
                // T15.5: no room for a whole block; one just large enough may still fit.
                size = hd.SizeInBytes = alignUp(minSize, kPageSize);
                GFX_LOG_WARN("Video memory is full: heap block reduced to {} MiB.", (size + (1ull << 20) - 1) >> 20);
                hr = m_device->CreateHeap(&hd, IID_PPV_ARGS(&heap));
            }
            checkHr(hr, "CreateHeap(GpuMemoryBlock)");
        }
        setDebugName(heap.Get(), std::format("Acheron_VramBlock_{}_{}", static_cast<u32>(c), m_blocks[c].size()));

        u32 index = 0;
        while (index < m_blocks[c].size() && m_blocks[c][index].heap) ++index;  // an entry whose heap was trimmed
        if (index == m_blocks[c].size()) m_blocks[c].emplace_back();
        Block& b = m_blocks[c][index];
        b.heap = std::move(heap);
        b.size = size;
        b.tlsf.reset(static_cast<u32>(size / kPageSize));
        return index;
    }

    void GpuMemoryAllocator::createResource(const D3D12_RESOURCE_DESC& desc, D3D12_RESOURCE_STATES initialState,
                                            const D3D12_CLEAR_VALUE* clearValue, std::string_view name,
                                            ComPtr<ID3D12Resource>& outResource, GpuAllocation& outAllocation)
    {
        const D3D12_RESOURCE_ALLOCATION_INFO info = m_device->GetResourceAllocationInfo(0, 1, &desc);
        if (info.SizeInBytes == UINT64_MAX)
        {
            throw EngineException(std::format("Invalid resource description for '{}'", name));
        }

        const bool dedicated = (info.Alignment > kPageSize) || (info.SizeInBytes > m_blockSize / 2);
        if (dedicated)
        {
            const auto hp = heapProperties(D3D12_HEAP_TYPE_DEFAULT);
            checkHr(m_device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &desc, initialState, clearValue,
                IID_PPV_ARGS(&outResource)), "CreateCommittedResource(dedicated)");
            setDebugName(outResource.Get(), name);

            std::scoped_lock lock(m_mutex);
            outAllocation           = GpuAllocation{};
            outAllocation.size      = info.SizeInBytes;
            outAllocation.dedicated = true;
            charge(outAllocation, name);
            m_dedicatedBytes += info.SizeInBytes;
            ++m_allocationCount;
            return;
        }

        const Category cat  = categoryFor(desc);
        const u32 pages     = static_cast<u32>(alignUp(info.SizeInBytes, kPageSize) / kPageSize);

        GpuAllocation alloc{};
        {
            std::scoped_lock lock(m_mutex);
            auto& blocks = m_blocks[cat];
            TlsfAllocator::Allocation a{};
            u32 blockIdx = kInvalidIndex;
            for (u32 i = 0; i < blocks.size(); ++i)
            {
                if (!blocks[i].heap) continue;
                a = blocks[i].tlsf.allocate(pages);
                if (a.isValid()) { blockIdx = i; break; }
            }
            if (blockIdx == kInvalidIndex)
            {
                blockIdx = createBlock(cat, info.SizeInBytes);
                a = blocks[blockIdx].tlsf.allocate(pages);
                if (!a.isValid()) throw EngineException("GpuMemoryAllocator: fresh block could not satisfy allocation");
            }
            alloc.heap     = blocks[blockIdx].heap.Get();
            alloc.offset   = static_cast<u64>(a.offset) * kPageSize;
            alloc.size     = static_cast<u64>(a.size) * kPageSize;
            alloc.category = cat;
            alloc.block    = blockIdx;
            alloc.node     = a.node;
            charge(alloc, name);
            m_usedBytes += alloc.size;
            ++m_allocationCount;
        }

        const HRESULT hr = m_device->CreatePlacedResource(alloc.heap, alloc.offset, &desc, initialState, clearValue,
            IID_PPV_ARGS(&outResource));
        if (FAILED(hr))
        {
            free(alloc);
            checkHr(hr, std::format("CreatePlacedResource('{}')", name));
        }
        setDebugName(outResource.Get(), name);
        outAllocation = alloc;
    }

    void GpuMemoryAllocator::free(const GpuAllocation& a)
    {
        std::scoped_lock lock(m_mutex);
        release(a);
        if (a.dedicated)
        {
            m_dedicatedBytes -= (std::min)(m_dedicatedBytes, a.size);
            --m_allocationCount;
            return;
        }
        if (!a.heap || a.category >= kCategoryCount) return;
        auto& blocks = m_blocks[a.category];
        if (a.block >= blocks.size()) return;

        blocks[a.block].tlsf.free(a.node);
        m_usedBytes -= (std::min)(m_usedBytes, a.size);
        --m_allocationCount;

        // Return fully empty trailing blocks to the OS, but keep one block warm per category.
        while (blocks.size() > 1 && (!blocks.back().heap || blocks.back().tlsf.isEmpty()))
        {
            blocks.pop_back();
        }
    }

    GpuMemoryAllocator::Stats GpuMemoryAllocator::stats() const
    {
        Stats s{};
        {
            std::scoped_lock lock(m_mutex);
            for (const auto& list : m_blocks)
            {
                for (const auto& b : list)
                {
                    s.reservedBytes += b.size;
                    s.blockCount += b.heap ? 1u : 0u;
                }
            }
            s.reservedBytes  += m_dedicatedBytes;
            s.usedBytes       = m_usedBytes + m_dedicatedBytes;
            s.dedicatedBytes  = m_dedicatedBytes;
            s.externalBytes   = m_externalBytes;
            s.allocationCount = m_allocationCount;
        }
        if (m_adapter)
        {
            DXGI_QUERY_VIDEO_MEMORY_INFO info{};
            if (SUCCEEDED(m_adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info)))
            {
                s.budgetBytes       = info.Budget;
                s.currentUsageBytes = info.CurrentUsage;
            }
        }
        return s;
    }
}
