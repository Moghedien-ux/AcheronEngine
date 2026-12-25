#pragma once

#include <Acheron/Gfx/CommandQueue.h>
#include <Acheron/Gfx/Descriptors.h>
#include <Acheron/Gfx/GpuMemory.h>
#include <Acheron/Gfx/VramBudget.h>
#include <Acheron/Gfx/ResourcePool.h>
#include <array>
#include <atomic>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace acheron
{
    class JobSystem;
}

namespace acheron::gfx
{
    class UploadManager;
    class ShaderCompiler;
    class PipelineCache;
    class GpuProfiler;

    struct GfxDeviceDesc
    {
        bool enableDebugLayer{ false };
        bool enableGpuValidation{ false };
        bool enableDred{ true };                   // Device Removed Extended Data: GPU crash breadcrumbs
        bool requireBindless{ true };              // SM 6.6 + resource binding tier 3 (all DX12 Ultimate GPUs)
        u32 persistentDescriptors{ 500'000 };
        u32 transientDescriptorsPerFrame{ 65'536 };
        u32 samplerDescriptors{ 1'024 };
        u32 rtvDescriptors{ 4'096 };
        u32 dsvDescriptors{ 1'024 };
        u64 vramBlockSize{ GpuMemoryAllocator::kDefaultBlockSize };
        u32 vramBudgetMB{ 0 };                     // T15.5: --vram-budget, 0 = what Windows allows; small budgets use smaller heap blocks
        u64 uploadRingSize{ 128ull << 20 };        // async copy-queue staging ring
        u64 frameUploadSize{ 32ull << 20 };        // per-frame linear upload memory (constants, dynamic data); a frame that needs more gets more blocks
        u32 maxGpuTimers{ 256 };
        std::string shaderCacheDirectory{ "ShaderCache" };
        std::string pipelineCachePath{ "ShaderCache/AcheronPipelines.bin" };  // pso_cache.bin (T6.4) lives next to it
        bool psoWarmUp{ true };                    // --no-pso-warmup: skip the start-up PSO compile (T6.4)
        std::vector<std::string> shaderDirectories{ "Shaders" };
        bool shaderDebugInfo{ false };
    };

    struct GfxCaps
    {
        std::string adapterName;
        u32 vendorId{ 0 };
        u64 dedicatedVideoMemory{ 0 };
        D3D_FEATURE_LEVEL featureLevel{ D3D_FEATURE_LEVEL_12_0 };
        D3D_SHADER_MODEL shaderModel{ D3D_SHADER_MODEL_6_0 };
        D3D12_RESOURCE_BINDING_TIER bindingTier{ D3D12_RESOURCE_BINDING_TIER_1 };
        D3D12_RESOURCE_HEAP_TIER heapTier{ D3D12_RESOURCE_HEAP_TIER_1 };
        D3D12_RAYTRACING_TIER raytracingTier{ D3D12_RAYTRACING_TIER_NOT_SUPPORTED };
        D3D12_MESH_SHADER_TIER meshShaderTier{ D3D12_MESH_SHADER_TIER_NOT_SUPPORTED };
        D3D12_VARIABLE_SHADING_RATE_TIER vrsTier{ D3D12_VARIABLE_SHADING_RATE_TIER_NOT_SUPPORTED };
        u32 vrsTileSize{ 0 };  // pixels per texel of a shading rate image
        D3D12_SAMPLER_FEEDBACK_TIER samplerFeedbackTier{ D3D12_SAMPLER_FEEDBACK_TIER_NOT_SUPPORTED };
        u32 waveLaneCountMin{ 0 };
        u32 waveLaneCountMax{ 0 };
        bool native16BitOps{ false };
        bool bindless{ false };            // SM 6.6 dynamic resources usable
        bool enhancedBarriers{ false };
        bool gpuUploadHeap{ false };       // ReBAR: CPU-writable VRAM
        bool copyQueueTimestamps{ false };
        bool tearing{ false };
        bool uma{ false };

        [[nodiscard]] bool supportsRaytracing() const noexcept { return raytracingTier >= D3D12_RAYTRACING_TIER_1_1; }
        [[nodiscard]] bool supportsMeshShaders() const noexcept { return meshShaderTier >= D3D12_MESH_SHADER_TIER_1; }
    };

    // Engine description -> D3D12 description (shared by GfxDevice and the render graph's
    // transient allocator). `desc.mipLevels` must already be resolved (non-zero).
    [[nodiscard]] D3D12_RESOURCE_DESC describeTexture(const TextureDesc& desc, D3D12_CLEAR_VALUE& clear, bool& hasClear);
    [[nodiscard]] D3D12_RESOURCE_DESC describeBuffer(const BufferDesc& desc);

    // ---------------------------------------------------------------------------------
    // GfxDevice — owns the D3D12 device and every low-level service:
    //   queues (graphics / async compute / copy), VRAM allocator, bindless heaps,
    //   resource pools, fence-gated deferred destruction, per-frame upload memory,
    //   async uploads, shader compiler, pipeline cache, GPU profiler, global root signature.
    //
    // Frame protocol:
    //     device.beginFrame();            // waits for the frame slot from N frames ago
    //     ... build + execute render graph, swapChain.present() ...
    //     device.endFrame();
    // ---------------------------------------------------------------------------------
    class GfxDevice : NonCopyable
    {
    public:
        explicit GfxDevice(const GfxDeviceDesc& desc);
        ~GfxDevice();

        // --- frame --------------------------------------------------------------------
        void beginFrame();
        void endFrame();
        [[nodiscard]] u64 frameIndex() const noexcept { return m_frameIndex; }
        // T16.6: frames of a start-up screen. The first one after them counts as the first frame: only then do pipelines stop going to the workers.
        void setLoading(bool on) noexcept { m_loading = on; }
        // T16.6: say it before anything is taken down: the program ends now, with this exit code. Then it need not wait for pipelines that the driver still makes
        // for later (up to 20 s at a first start): what is there is saved, and the process ends.
        void endsProcess(int code);
        [[nodiscard]] u64 framesShown() const noexcept { return m_firstFrame == ~0ull ? 0 : m_frameIndex - m_firstFrame; }
        [[nodiscard]] u32 frameSlot() const noexcept { return static_cast<u32>(m_frameIndex % kMaxFramesInFlight); }
        void waitIdle();
        void waitForFrameSlot();  // until the GPU has finished the frame whose resources the next one reuses

        // Make graphics + compute queues wait (GPU-side) for all uploads issued so far.
        void syncUploads();

        // --- resources ------------------------------------------------------------------
        [[nodiscard]] BufferHandle createBuffer(const BufferDesc& desc, const void* initialData = nullptr);
        [[nodiscard]] TextureHandle createTexture(const TextureDesc& desc);
        // Wraps an externally created resource (swap chain back buffer, interop).
        [[nodiscard]] TextureHandle registerExternalTexture(ComPtr<ID3D12Resource> resource, const TextureDesc& desc,
                                                            D3D12_RESOURCE_STATES state);
        // Views for a resource created elsewhere (render graph transient resources).
        void createViews(Buffer& buffer);
        void createViews(Texture& texture);
        void releaseViewsNow(Texture& texture);
        void releaseViewsNow(Buffer& buffer);

        // Destruction is deferred until the GPU has finished every frame that could use it.
        void destroy(BufferHandle h);
        void destroy(TextureHandle h);
        // Immediate destruction — only legal when the GPU is idle (e.g. swap chain resize).
        void destroyImmediate(TextureHandle h);

        [[nodiscard]] Buffer* tryGet(BufferHandle h) noexcept { return m_buffers.get(h); }
        [[nodiscard]] Texture* tryGet(TextureHandle h) noexcept { return m_textures.get(h); }
        [[nodiscard]] Buffer& get(BufferHandle h);
        [[nodiscard]] Texture& get(TextureHandle h);

        // Generic fence-gated release of any D3D12 object / allocation / descriptor set.
        void deferRelease(ComPtr<IUnknown> object);
        void deferRelease(ComPtr<IUnknown> object, const GpuAllocation& allocation);
        void deferReleaseBindless(u32 index);
        void deferReleaseTexture(Texture&& texture);
        void deferReleaseBuffer(Buffer&& buffer);

        // --- per-frame linear upload memory ---------------------------------------------
        [[nodiscard]] TransientAllocation allocateFrameMemory(u64 size, u64 alignment = 256);
        // Copies `count` elements of `stride` bytes into frame memory and returns a bindless SRV
        // (StructuredBuffer if stride > 0, else ByteAddressBuffer of `count` dwords). Valid this frame.
        [[nodiscard]] u32 createTransientSrv(const TransientAllocation& a, u32 stride, u32 count);
        template <typename T>
        [[nodiscard]] u32 uploadFrameStructured(const T* data, u32 count)
        {
            const u32 n = count > 0 ? count : 1;
            TransientAllocation a = allocateFrameMemory(sizeof(T) * n, sizeof(T));
            if (count > 0) std::memcpy(a.cpu, data, sizeof(T) * count);
            else           std::memset(a.cpu, 0, sizeof(T));
            return createTransientSrv(a, static_cast<u32>(sizeof(T)), n);
        }

        // --- services ---------------------------------------------------------------------
        [[nodiscard]] ID3D12Device* native() const noexcept { return m_device.Get(); }
        [[nodiscard]] ID3D12Device2* native2() const noexcept { return m_device2.Get(); }
        [[nodiscard]] ID3D12Device5* native5() const noexcept { return m_device5.Get(); }
        [[nodiscard]] IDXGIFactory6* factory() const noexcept { return m_factory.Get(); }
        [[nodiscard]] IDXGIAdapter4* adapter() const noexcept { return m_adapter.Get(); }
        [[nodiscard]] const GfxCaps& caps() const noexcept { return m_caps; }
        [[nodiscard]] const GfxDeviceDesc& desc() const noexcept { return m_desc; }

        [[nodiscard]] CommandQueue& queue(QueueType t) noexcept { return *m_queues[static_cast<u32>(t)]; }
        [[nodiscard]] CommandQueue& graphicsQueue() noexcept { return queue(QueueType::Graphics); }
        [[nodiscard]] CommandQueue& computeQueue() noexcept { return queue(QueueType::Compute); }
        [[nodiscard]] CommandQueue& copyQueue() noexcept { return queue(QueueType::Copy); }

        [[nodiscard]] BindlessDescriptorHeap& resourceHeap() noexcept { return m_resourceHeap; }
        [[nodiscard]] BindlessDescriptorHeap& samplerHeap() noexcept { return m_samplerHeap; }
        [[nodiscard]] CpuDescriptorHeap& rtvHeap() noexcept { return m_rtvHeap; }
        [[nodiscard]] CpuDescriptorHeap& dsvHeap() noexcept { return m_dsvHeap; }
        [[nodiscard]] GpuMemoryAllocator& memory() noexcept { return m_memory; }
        [[nodiscard]] VramBudget& vram() noexcept { return m_vram; }  // T15.5
        [[nodiscard]] UploadManager& uploads() noexcept { return *m_uploads; }
        [[nodiscard]] ShaderCompiler& shaders() noexcept { return *m_shaders; }
        [[nodiscard]] PipelineCache& pipelines() noexcept { return *m_pipelines; }
        [[nodiscard]] GpuProfiler& profiler() noexcept { return *m_profiler; }

        [[nodiscard]] ID3D12RootSignature* rootSignature() const noexcept { return m_rootSignature.Get(); }
        // ExecuteIndirect signatures. Draw variants write the root constant b0[0] (draw id) first.
        //   drawIndexed : { u32 drawId; D3D12_DRAW_INDEXED_ARGUMENTS }  (24 bytes)
        //   draw        : { u32 drawId; D3D12_DRAW_ARGUMENTS }          (20 bytes)
        //   dispatch    : { D3D12_DISPATCH_ARGUMENTS }                  (12 bytes)
        //   dispatchMesh: { u32 drawId; D3D12_DISPATCH_MESH_ARGUMENTS } (16 bytes)
        [[nodiscard]] ID3D12CommandSignature* drawIndexedIndirectSignature() const noexcept { return m_sigDrawIndexed.Get(); }
        [[nodiscard]] ID3D12CommandSignature* drawIndirectSignature() const noexcept { return m_sigDraw.Get(); }
        [[nodiscard]] ID3D12CommandSignature* dispatchIndirectSignature() const noexcept { return m_sigDispatch.Get(); }
        [[nodiscard]] ID3D12CommandSignature* dispatchMeshIndirectSignature() const noexcept { return m_sigDispatchMesh.Get(); }

        void setJobSystem(JobSystem* jobs) noexcept { m_jobs = jobs; }
        [[nodiscard]] JobSystem* jobSystem() const noexcept { return m_jobs; }

        // --- diagnostics ------------------------------------------------------------------
        u32 pollDebugMessages();
        void reportDeviceRemoved();
        [[nodiscard]] u32 liveBufferCount() const noexcept { return m_buffers.aliveCount(); }
        [[nodiscard]] u32 liveTextureCount() const noexcept { return m_textures.aliveCount(); }

    private:
        struct DeferredRelease
        {
            u64 frame{ 0 };
            ComPtr<IUnknown> object;
            GpuAllocation allocation{};
            bool hasAllocation{ false };
            std::vector<u32> bindless;
            std::vector<u32> rtvs;
            std::vector<u32> dsvs;
        };

        void createDevice();
        void queryCaps();
        void createRootSignature();
        void createCommandSignatures();
        void processDeferredReleases(bool force);
        void enqueueRelease(DeferredRelease&& r);

        GfxDeviceDesc m_desc;
        GfxCaps m_caps{};
        ComPtr<IDXGIFactory6> m_factory;
        ComPtr<IDXGIAdapter4> m_adapter;
        ComPtr<ID3D12Device> m_device;
        ComPtr<ID3D12Device2> m_device2;
        ComPtr<ID3D12Device5> m_device5;
        ComPtr<ID3D12InfoQueue> m_infoQueue;
        bool m_dredEnabled{ false };

        std::array<std::unique_ptr<CommandQueue>, kQueueCount> m_queues{};
        BindlessDescriptorHeap m_resourceHeap;
        BindlessDescriptorHeap m_samplerHeap;
        CpuDescriptorHeap m_rtvHeap;
        CpuDescriptorHeap m_dsvHeap;
        GpuMemoryAllocator m_memory;
        VramBudget m_vram;

        ResourcePool<Buffer, BufferHandle> m_buffers;
        ResourcePool<Texture, TextureHandle> m_textures;

        std::unique_ptr<UploadManager> m_uploads;
        std::unique_ptr<ShaderCompiler> m_shaders;
        std::unique_ptr<PipelineCache> m_pipelines;
        std::unique_ptr<GpuProfiler> m_profiler;

        ComPtr<ID3D12RootSignature> m_rootSignature;
        ComPtr<ID3D12CommandSignature> m_sigDrawIndexed;
        ComPtr<ID3D12CommandSignature> m_sigDraw;
        ComPtr<ID3D12CommandSignature> m_sigDispatch;
        ComPtr<ID3D12CommandSignature> m_sigDispatchMesh;

        // Per-frame linear upload memory
        ComPtr<ID3D12Resource> m_frameUploadBuffer;
        u8* m_frameUploadCpu{ nullptr };
        D3D12_GPU_VIRTUAL_ADDRESS m_frameUploadGpu{ 0 };
        std::atomic<u64> m_frameUploadOffset{ 0 };
        // T25.4: more, for frames that need it. They stay as long as every frame does.
        struct UploadBlock { ComPtr<ID3D12Resource> buffer; u8* cpu{ nullptr }; u64 gpu{ 0 }, size{ 0 }, used{ 0 }; };
        std::array<std::vector<UploadBlock>, kMaxFramesInFlight> m_moreUpload;
        std::mutex m_moreUploadMutex;
        [[nodiscard]] TransientAllocation moreFrameMemory(u64 size, u64 alignment);

        // Frame pacing
        u64 m_frameIndex{ 0 }, m_firstFrame{ ~0ull };
        int m_endCode{ 0 };
        bool m_endsProcess{ false };
        bool m_loading{ false };
        std::array<std::array<u64, kQueueCount>, kMaxFramesInFlight> m_frameFences{};

        std::mutex m_releaseMutex;
        std::vector<DeferredRelease> m_releases;

        JobSystem* m_jobs{ nullptr };
        u32 m_validationErrors{ 0 };
    };

    // Agility SDK: put this once in the *executable* (not a static lib) to ship a newer
    // D3D12Core.dll next to the exe (enables enhanced barriers, newest shader models,
    // GPU upload heaps etc. on any Windows 10/11 build). Version must match the redist.
#define ACHERON_D3D12_AGILITY_SDK(version, relativePath)                                         \
    extern "C" { __declspec(dllexport) extern const UINT D3D12SDKVersion = (version); }          \
    extern "C" { __declspec(dllexport) extern const char* D3D12SDKPath = (relativePath); }
}
