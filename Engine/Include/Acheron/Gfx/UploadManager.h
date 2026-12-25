#pragma once

#include <Acheron/Gfx/GfxTypes.h>
#include <deque>
#include <mutex>
#include <span>

namespace acheron::gfx
{
    class GfxDevice;
    class CommandList;

    struct SubresourceData
    {
        const void* data{ nullptr };
        u64 rowPitch{ 0 };    // bytes per row (or per row of blocks for BC formats)
        u64 slicePitch{ 0 };  // bytes per 2D slice
    };

    // ---------------------------------------------------------------------------------
    // UploadManager — asynchronous CPU -> VRAM transfers.
    //
    //  * Data is written into a persistently mapped staging *ring* and copied by the
    //    dedicated COPY queue, so streaming never stalls the graphics queue or the CPU.
    //  * Ring space is reclaimed only once the copy fence passes, no per-upload allocations.
    //  * Destinations must be in COMMON state for the copy queue (fresh resources are).
    //    Uploads into resources that are already live in another state transparently fall
    //    back to the graphics queue with the right transitions.
    //  * GfxDevice::syncUploads() (called by beginFrame / the render graph) makes the
    //    graphics & compute queues GPU-wait for pending copies before using them.
    // ---------------------------------------------------------------------------------
    class UploadManager : NonCopyable
    {
    public:
        UploadManager(GfxDevice& device, u64 ringSize);
        ~UploadManager();

        void uploadBuffer(BufferHandle dst, u64 dstOffset, const void* data, u64 size);
        void uploadBuffer(Buffer& dst, u64 dstOffset, const void* data, u64 size);

        // Uploads `subresources.size()` subresources starting at `firstSubresource`
        // (subresource = mip + arraySlice * mipLevels).
        void uploadTexture(TextureHandle dst, std::span<const SubresourceData> subresources, u32 firstSubresource = 0, bool inUse = false);
        // inUse (T11.1): frames in flight read other subresources of the texture. Then the graphics queue copies, in order with them
        // (D3D12 allows a copy-queue write next to such reads only with ALLOW_SIMULTANEOUS_ACCESS).
        void uploadTexture(Texture& dst, std::span<const SubresourceData> subresources, u32 firstSubresource = 0, bool inUse = false);

        // T13.7: buffer to buffer on the graphics queue, in order with the frames. `src` and `dst` keep their states.
        void copyBuffer(Buffer& dst, u64 dstOffset, Buffer& src, u64 srcOffset, u64 size);

        // Submits all recorded copies. Returns the copy-queue sync point (invalid if none).
        SyncPoint flush();
        // Frees ring space whose copies completed (called each frame by GfxDevice).
        void reclaim();
        void waitIdle();

        [[nodiscard]] SyncPoint lastCopySync() const noexcept { return m_lastCopySync; }
        [[nodiscard]] u64 bytesUploadedTotal() const noexcept { return m_totalBytes; }
        [[nodiscard]] u64 ringSize() const noexcept { return m_ringSize; }

    private:
        struct StagingAlloc
        {
            u8* cpu{ nullptr };
            ID3D12Resource* resource{ nullptr };
            u64 offset{ 0 };
        };
        struct InFlight
        {
            SyncPoint sync{};
            u64 end{ 0 };
        };

        // Caller must hold m_mutex.
        StagingAlloc allocateStaging(u64 size, u64 alignment);
        CommandList& listFor(bool copyQueue);
        void flushLocked();

        GfxDevice& m_device;
        ComPtr<ID3D12Resource> m_ring;
        u8* m_ringCpu{ nullptr };
        u64 m_ringSize{ 0 };
        u64 m_writePos{ 0 };  // monotonically increasing (not wrapped)
        u64 m_readPos{ 0 };
        std::deque<InFlight> m_inFlight;

        CommandList* m_copyList{ nullptr };
        CommandList* m_gfxList{ nullptr };
        SyncPoint m_lastCopySync{};
        u64 m_totalBytes{ 0 };
        std::recursive_mutex m_mutex;
    };
}
