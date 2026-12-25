#include <Acheron/Gfx/UploadManager.h>
#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Core/Profiler.h>
#include <algorithm>
#include <cstring>

namespace acheron::gfx
{
    UploadManager::UploadManager(GfxDevice& device, u64 ringSize)
        : m_device(device)
        , m_ringSize(alignUp(ringSize, 64ull * 1024ull))
    {
        const auto hp = heapProperties(D3D12_HEAP_TYPE_UPLOAD);
        const auto bd = bufferDesc(m_ringSize);
        checkHr(device.native()->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ,
            nullptr, IID_PPV_ARGS(&m_ring)), "CreateCommittedResource(UploadRing)");
        setDebugName(m_ring.Get(), "Acheron_UploadRing");
        const D3D12_RANGE none{ 0, 0 };
        checkHr(m_ring->Map(0, &none, reinterpret_cast<void**>(&m_ringCpu)), "Map(UploadRing)");
    }

    UploadManager::~UploadManager()
    {
        try { waitIdle(); } catch (...) {}
        if (m_ring && m_ringCpu) m_ring->Unmap(0, nullptr);
    }

    CommandList& UploadManager::listFor(bool copyQueue)
    {
        if (copyQueue)
        {
            if (!m_copyList) m_copyList = m_device.copyQueue().acquireList();
            return *m_copyList;
        }
        if (!m_gfxList) m_gfxList = m_device.graphicsQueue().acquireList();
        return *m_gfxList;
    }

    UploadManager::StagingAlloc UploadManager::allocateStaging(u64 size, u64 alignment)
    {
        if (size > m_ringSize) return {};

        for (;;)
        {
            reclaim();
            u64 off = alignUp(m_writePos, alignment);
            const u64 phys = off % m_ringSize;
            if (phys + size > m_ringSize) off += m_ringSize - phys;  // do not straddle the end; wrap to 0

            if (off + size - m_readPos <= m_ringSize)
            {
                m_writePos = off + size;
                const u64 p = off % m_ringSize;
                return StagingAlloc{ m_ringCpu + p, m_ring.Get(), p };
            }

            // Ring full: submit what we have and wait for the oldest batch to retire.
            flushLocked();
            if (m_inFlight.empty())
            {
                m_readPos = m_writePos;
                continue;
            }
            const InFlight& oldest = m_inFlight.front();
            m_device.queue(oldest.sync.queue).cpuWait(oldest.sync.value);
        }
    }

    void UploadManager::uploadBuffer(BufferHandle dst, u64 dstOffset, const void* data, u64 size)
    {
        uploadBuffer(m_device.get(dst), dstOffset, data, size);
    }

    void UploadManager::uploadBuffer(Buffer& dst, u64 dstOffset, const void* data, u64 size)
    {
        if (size == 0 || !data) return;
        ACH_PROFILE_SCOPE("Buffer upload");  // T17.5: staging memcpy + copy records (skipped for mapped buffers)
        if (dst.mapped)
        {
            std::memcpy(dst.mapped + dstOffset, data, static_cast<usize>(size));
            return;
        }

        std::scoped_lock lock(m_mutex);
        const bool viaCopyQueue = dst.state == D3D12_RESOURCE_STATE_COMMON;
        const u64 chunkMax = m_ringSize / 4;
        const auto* src = static_cast<const u8*>(data);

        for (u64 done = 0; done < size;)
        {
            const u64 n = (std::min)(chunkMax, size - done);
            const StagingAlloc s = allocateStaging(n, 16);
            std::memcpy(s.cpu, src + done, static_cast<usize>(n));

            CommandList& cl = listFor(viaCopyQueue);
            if (!viaCopyQueue) cl.barrier(dst.resource.Get(), dst.state, D3D12_RESOURCE_STATE_COPY_DEST);
            cl.copyBuffer(dst.resource.Get(), dstOffset + done, s.resource, s.offset, n);
            if (!viaCopyQueue) cl.barrier(dst.resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST, dst.state);
            done += n;
        }
        m_totalBytes += size;
    }

    void UploadManager::copyBuffer(Buffer& dst, u64 dstOffset, Buffer& src, u64 srcOffset, u64 size)
    {
        std::scoped_lock lock(m_mutex);
        CommandList& cl = listFor(false);
        cl.barrier(src.resource.Get(), src.state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        cl.barrier(dst.resource.Get(), dst.state, D3D12_RESOURCE_STATE_COPY_DEST);
        cl.copyBuffer(dst.resource.Get(), dstOffset, src.resource.Get(), srcOffset, size);
        cl.barrier(src.resource.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, src.state);
        cl.barrier(dst.resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST, dst.state);
    }

    void UploadManager::uploadTexture(TextureHandle dst, std::span<const SubresourceData> subresources, u32 firstSubresource, bool inUse)
    {
        uploadTexture(m_device.get(dst), subresources, firstSubresource, inUse);
    }

    void UploadManager::uploadTexture(Texture& dst, std::span<const SubresourceData> subresources, u32 firstSubresource, bool inUse)
    {
        if (subresources.empty()) return;
        ACH_PROFILE_SCOPE("Texture upload");  // T17.5: staging copies — the hot CPU cost of texture streaming
        std::scoped_lock lock(m_mutex);

        const D3D12_RESOURCE_DESC rd = dst.resource->GetDesc();
        const bool viaCopyQueue = dst.state == D3D12_RESOURCE_STATE_COMMON && !inUse;

        for (u32 i = 0; i < static_cast<u32>(subresources.size()); ++i)
        {
            const u32 sub = firstSubresource + i;
            D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
            UINT numRows = 0;
            UINT64 rowSize = 0, total = 0;
            m_device.native()->GetCopyableFootprints(&rd, sub, 1, 0, &layout, &numRows, &rowSize, &total);

            // Staging memory: the ring, or a one-off buffer for gigantic subresources.
            StagingAlloc s = allocateStaging(total, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
            ComPtr<ID3D12Resource> oneOff;
            if (!s.cpu)
            {
                const auto hp = heapProperties(D3D12_HEAP_TYPE_UPLOAD);
                const auto bd = bufferDesc(total);
                checkHr(m_device.native()->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd,
                    D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&oneOff)), "CreateCommittedResource(LargeUpload)");
                const D3D12_RANGE none{ 0, 0 };
                checkHr(oneOff->Map(0, &none, reinterpret_cast<void**>(&s.cpu)), "Map(LargeUpload)");
                s.resource = oneOff.Get();
                s.offset   = 0;
            }

            const SubresourceData& srcData = subresources[i];
            const u32 depth = layout.Footprint.Depth;
            for (u32 z = 0; z < depth; ++z)
            {
                const u8* srcSlice = static_cast<const u8*>(srcData.data) + static_cast<u64>(z) * srcData.slicePitch;
                u8* dstSlice = s.cpu + static_cast<u64>(z) * layout.Footprint.RowPitch * numRows;
                for (u32 row = 0; row < numRows; ++row)
                {
                    std::memcpy(dstSlice + static_cast<u64>(row) * layout.Footprint.RowPitch,
                                srcSlice + static_cast<u64>(row) * srcData.rowPitch,
                                static_cast<usize>(rowSize));
                }
            }
            if (oneOff) oneOff->Unmap(0, nullptr);

            CommandList& cl = listFor(viaCopyQueue);
            if (!viaCopyQueue) cl.barrier(dst.resource.Get(), dst.state, D3D12_RESOURCE_STATE_COPY_DEST);
            cl.flushBarriers();

            D3D12_TEXTURE_COPY_LOCATION dstLoc{};
            dstLoc.pResource        = dst.resource.Get();
            dstLoc.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            dstLoc.SubresourceIndex = sub;

            D3D12_TEXTURE_COPY_LOCATION srcLoc{};
            srcLoc.pResource       = s.resource;
            srcLoc.Type            = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            srcLoc.PlacedFootprint = layout;
            srcLoc.PlacedFootprint.Offset = s.offset;

            cl.native()->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
            if (!viaCopyQueue) cl.barrier(dst.resource.Get(), D3D12_RESOURCE_STATE_COPY_DEST, dst.state);

            if (oneOff) m_device.deferRelease(ComPtr<IUnknown>(oneOff));
            m_totalBytes += total;
        }
    }

    void UploadManager::flushLocked()
    {
        if (m_copyList)
        {
            m_lastCopySync = m_device.copyQueue().submit(m_copyList);
            m_copyList = nullptr;
            m_inFlight.push_back({ m_lastCopySync, m_writePos });
        }
        if (m_gfxList)
        {
            const SyncPoint sp = m_device.graphicsQueue().submit(m_gfxList);
            m_gfxList = nullptr;
            m_inFlight.push_back({ sp, m_writePos });
        }
    }

    SyncPoint UploadManager::flush()
    {
        std::scoped_lock lock(m_mutex);
        flushLocked();
        if (m_lastCopySync.isValid() && !m_device.copyQueue().isComplete(m_lastCopySync.value))
        {
            return m_lastCopySync;
        }
        return {};
    }

    void UploadManager::reclaim()
    {
        std::scoped_lock lock(m_mutex);
        while (!m_inFlight.empty())
        {
            const InFlight& f = m_inFlight.front();
            if (!m_device.queue(f.sync.queue).isComplete(f.sync.value)) break;
            m_readPos = (std::max)(m_readPos, f.end);
            m_inFlight.pop_front();
        }
    }

    void UploadManager::waitIdle()
    {
        std::scoped_lock lock(m_mutex);
        flushLocked();
        for (const InFlight& f : m_inFlight)
        {
            m_device.queue(f.sync.queue).cpuWait(f.sync.value);
        }
        reclaim();
    }
}
