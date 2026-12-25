#pragma once

#include <Acheron/Gfx/GfxTypes.h>
#include <span>
#include <vector>

namespace acheron::gfx
{
    class GfxDevice;

    // Memory handed out by the per-frame linear upload allocator. Valid until the GPU
    // finishes the frame it was allocated in.
    struct TransientAllocation
    {
        u8* cpu{ nullptr };
        D3D12_GPU_VIRTUAL_ADDRESS gpu{ 0 };
        ID3D12Resource* resource{ nullptr };
        u64 offset{ 0 };
        u64 size{ 0 };
    };

    // ---------------------------------------------------------------------------------
    // CommandList — thin, allocation-free wrapper around ID3D12GraphicsCommandList.
    //
    //  * The global bindless root signature + descriptor heaps are bound on begin().
    //  * Barriers are batched and flushed automatically before any draw/dispatch/copy.
    //  * Each instance is recorded by exactly one thread; record many in parallel and
    //    submit them in order through CommandQueue::submit().
    // ---------------------------------------------------------------------------------
    class CommandList : NonCopyable
    {
    public:
        CommandList(GfxDevice& device, QueueType type);
        ~CommandList();

        // --- lifecycle (driven by CommandQueue) ------------------------------------
        void begin(ID3D12CommandAllocator* allocator);
        void close();

        [[nodiscard]] ID3D12GraphicsCommandList* native() const noexcept { return m_list.Get(); }
        // T15.4: shades the following draws at the rates of the image (state ShadingRate). nullptr: every pixel again.
        void setShadingRateImage(ID3D12Resource* image);
        [[nodiscard]] ID3D12GraphicsCommandList6* native6() const noexcept { return m_list6.Get(); }
        [[nodiscard]] QueueType queueType() const noexcept { return m_type; }
        [[nodiscard]] GfxDevice& device() const noexcept { return m_device; }

        // --- barriers -------------------------------------------------------------
        void barrier(ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after,
                     u32 subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES);
        // Uses (and updates) the state tracked on the object. Do not mix with the render
        // graph for the same resource within a frame — the graph owns states it manages.
        void transition(Buffer& buffer, D3D12_RESOURCE_STATES after);
        void transition(Texture& texture, D3D12_RESOURCE_STATES after);
        void transition(BufferHandle h, D3D12_RESOURCE_STATES after);
        void transition(TextureHandle h, D3D12_RESOURCE_STATES after);
        void uavBarrier(ID3D12Resource* resource = nullptr);
        void aliasingBarrier(ID3D12Resource* before, ID3D12Resource* after);
        void flushBarriers();

        // --- pipeline & bindless parameters ---------------------------------------
        void setPipeline(PipelineHandle pipeline);
        void setPipeline(ID3D12PipelineState* pso, bool isCompute);
        [[nodiscard]] bool hasValidPipeline() const noexcept { return m_pipelineValid; }

        // Root constants b0 (dwords 1..15 — dword 0 is the ExecuteIndirect draw id).
        void setPushConstants(const void* data, u32 dwordCount, u32 dwordOffset = 1);
        template <typename T>
        void pushConstants(const T& value, u32 dwordOffset = 1)
        {
            static_assert(sizeof(T) % 4 == 0, "push constants must be dword-sized");
            setPushConstants(&value, static_cast<u32>(sizeof(T) / 4), dwordOffset);
        }

        void setPassConstants(D3D12_GPU_VIRTUAL_ADDRESS address);
        void setViewConstants(D3D12_GPU_VIRTUAL_ADDRESS address);

        // Copies `value` into per-frame upload memory and binds it as b1 / b2.
        template <typename T>
        D3D12_GPU_VIRTUAL_ADDRESS setPassConstants(const T& value)
        {
            const auto a = uploadTransient(&value, sizeof(T), 256);
            setPassConstants(a.gpu);
            return a.gpu;
        }
        template <typename T>
        D3D12_GPU_VIRTUAL_ADDRESS setViewConstants(const T& value)
        {
            const auto a = uploadTransient(&value, sizeof(T), 256);
            setViewConstants(a.gpu);
            return a.gpu;
        }

        TransientAllocation allocateTransient(u64 size, u64 alignment = 256);
        TransientAllocation uploadTransient(const void* data, u64 size, u64 alignment = 256);

        // --- render targets ---------------------------------------------------------
        void setRenderTargets(std::span<const D3D12_CPU_DESCRIPTOR_HANDLE> rtvs, const D3D12_CPU_DESCRIPTOR_HANDLE* dsv);
        void setViewportAndScissor(u32 width, u32 height, f32 minDepth = 0.0f, f32 maxDepth = 1.0f);
        void clearRenderTarget(D3D12_CPU_DESCRIPTOR_HANDLE rtv, const f32 color[4]);
        void clearDepthStencil(D3D12_CPU_DESCRIPTOR_HANDLE dsv, f32 depth, u8 stencil = 0,
                               D3D12_CLEAR_FLAGS flags = D3D12_CLEAR_FLAG_DEPTH);
        void discard(ID3D12Resource* resource);

        // --- geometry & drawing -------------------------------------------------------
        void setIndexBuffer(const Buffer& buffer, DXGI_FORMAT format = DXGI_FORMAT_R32_UINT, u64 offset = 0);
        void setPrimitiveTopology(D3D12_PRIMITIVE_TOPOLOGY topology);
        void draw(u32 vertexCount, u32 instanceCount = 1, u32 firstVertex = 0, u32 firstInstance = 0);
        void drawIndexed(u32 indexCount, u32 instanceCount = 1, u32 firstIndex = 0, i32 baseVertex = 0, u32 firstInstance = 0);
        void dispatch(u32 x, u32 y = 1, u32 z = 1);
        void dispatchMesh(u32 x, u32 y = 1, u32 z = 1);
        // Dispatches ceil(count / groupSize) groups.
        void dispatchGroups(u32 countX, u32 groupSizeX, u32 countY = 1, u32 groupSizeY = 1);

        // GPU-driven submission. Signatures come from GfxDevice (drawIndexedIndirectSignature etc).
        void executeIndirect(ID3D12CommandSignature* signature, u32 maxCommands,
                             const Buffer& args, u64 argsOffset = 0,
                             const Buffer* count = nullptr, u64 countOffset = 0);

        // --- copies -------------------------------------------------------------
        void copyBuffer(const Buffer& dst, u64 dstOffset, const Buffer& src, u64 srcOffset, u64 size);
        void copyBuffer(ID3D12Resource* dst, u64 dstOffset, ID3D12Resource* src, u64 srcOffset, u64 size);
        void copyResource(ID3D12Resource* dst, ID3D12Resource* src);

        // --- markers & GPU timing -----------------------------------------------------
        void beginEvent(std::string_view name);
        void endEvent();
        u32 beginTimer(std::string_view name);   // returns scope id (also emits a PIX event)
        void endTimer(u32 scope);

    private:
        friend class CommandQueue;

        GfxDevice& m_device;
        QueueType m_type;
        ComPtr<ID3D12GraphicsCommandList> m_list;
        ComPtr<ID3D12GraphicsCommandList6> m_list6;
        std::vector<D3D12_RESOURCE_BARRIER> m_barriers;
        bool m_computeBound{ false };
        bool m_pipelineValid{ false };
        u32 m_timerDepth{ 0 };
    };

    // RAII helpers
    class ScopedGpuEvent
    {
    public:
        ScopedGpuEvent(CommandList& cl, std::string_view name) : m_cl(cl), m_id(cl.beginTimer(name)) {}
        ~ScopedGpuEvent() { m_cl.endTimer(m_id); }
        ScopedGpuEvent(const ScopedGpuEvent&) = delete;
        ScopedGpuEvent& operator=(const ScopedGpuEvent&) = delete;

    private:
        CommandList& m_cl;
        u32 m_id;
    };
}

#define ACH_GPU_SCOPE(cmdList, name) ::acheron::gfx::ScopedGpuEvent _achGpuScope_##__LINE__((cmdList), (name))
