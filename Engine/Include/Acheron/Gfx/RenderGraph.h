#pragma once

#include <Acheron/Gfx/CommandList.h>
#include <Acheron/Gfx/GfxTypes.h>
#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace acheron::gfx
{
    class GfxDevice;

    // Logical (per-frame) resource identifiers. Cheap to copy, valid for one frame.
    struct RGTexture
    {
        u32 node{ kInvalidIndex };
        [[nodiscard]] bool isValid() const noexcept { return node != kInvalidIndex; }
    };
    struct RGBuffer
    {
        u32 node{ kInvalidIndex };
        [[nodiscard]] bool isValid() const noexcept { return node != kInvalidIndex; }
    };

    enum class RGQueue : u8
    {
        Graphics,      // graphics queue: draws, dispatches, copies
        AsyncCompute,  // async compute queue: overlaps with graphics work
    };

    enum class RGAccess : u8
    {
        ShaderRead,       // SRV in any stage
        UnorderedAccess,  // UAV read/write
        RenderTarget,
        DepthWrite,
        DepthRead,        // read-only depth test + sampling
        CopySource,
        CopyDest,
        IndirectArgs,
        IndexBuffer,
        VertexOrConstant,
        AccelerationStructure,
        ShadingRate,      // T15.4: hardware shading rate image (R8_UINT, one texel per shading rate tile)
    };

    struct RGTextureDesc
    {
        TextureDimension dimension{ TextureDimension::Texture2D };
        u32 width{ 1 };
        u32 height{ 1 };
        u32 depthOrArraySize{ 1 };
        u16 mipLevels{ 1 };  // 0 = full chain
        DXGI_FORMAT format{ DXGI_FORMAT_R16G16B16A16_FLOAT };
        u32 sampleCount{ 1 };
        std::array<f32, 4> clearColor{ 0.0f, 0.0f, 0.0f, 0.0f };
        f32 clearDepth{ 0.0f };
    };

    struct RGBufferDesc
    {
        u64 size{ 0 };
        u32 stride{ 0 };
    };

    struct RenderGraphStats
    {
        u32 declaredPasses{ 0 };
        u32 culledPasses{ 0 };
        u32 batches{ 0 };
        u32 commandLists{ 0 };             // T15.1: recorded; long batches have several
        u32 asyncComputePasses{ 0 };
        u32 barriers{ 0 };
        u32 transientResources{ 0 };
        u64 transientBytesRequested{ 0 };  // sum of all transient sizes
        u64 transientBytesAllocated{ 0 };  // after memory aliasing
        f32 compileMs{ 0.0f };
        f32 recordMs{ 0.0f };
    };

    class RenderGraph;

    // Declares what a pass reads and writes. Handed to the pass setup callback.
    class RGBuilder
    {
    public:
        RGTexture createTexture(std::string_view name, const RGTextureDesc& desc);
        RGBuffer createBuffer(std::string_view name, const RGBufferDesc& desc);

        RGTexture read(RGTexture t, RGAccess access = RGAccess::ShaderRead);
        RGTexture write(RGTexture t, RGAccess access = RGAccess::RenderTarget);
        RGBuffer read(RGBuffer b, RGAccess access = RGAccess::ShaderRead);
        RGBuffer write(RGBuffer b, RGAccess access = RGAccess::UnorderedAccess);

        // The pass must run even if nothing consumes its outputs (readbacks, debug, ...).
        void sideEffect();

        // The pass only dispatches compute work (no pixel shaders): its ShaderRead accesses use
        // NON_PIXEL_SHADER_RESOURCE on the graphics queue too. Resources shared with async
        // compute then stay in one state, so neither queue has to transition or wait for the other.
        void computePass();

    private:
        friend class RenderGraph;
        RGBuilder(RenderGraph& g, u32 pass) : m_graph(g), m_pass(pass) {}
        RenderGraph& m_graph;
        u32 m_pass;
    };

    // Given to the pass execute callback: resolves logical handles to physical resources.
    class RGContext
    {
    public:
        CommandList& cmd;

        [[nodiscard]] Texture& texture(RGTexture t) const;
        [[nodiscard]] Buffer& buffer(RGBuffer b) const;
        [[nodiscard]] u32 srv(RGTexture t) const;
        [[nodiscard]] u32 srv(RGTexture t, u32 mip) const;
        [[nodiscard]] u32 uav(RGTexture t, u32 mip = 0) const;
        [[nodiscard]] u32 srv(RGBuffer b) const;
        [[nodiscard]] u32 uav(RGBuffer b) const;
        [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE rtv(RGTexture t, u32 mip = 0) const;
        [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE dsv(RGTexture t, bool readOnly = false) const;
        [[nodiscard]] Extent2u extent(RGTexture t, u32 mip = 0) const;
        [[nodiscard]] GfxDevice& device() const noexcept;

    private:
        friend class RenderGraph;
        RGContext(CommandList& c, const RenderGraph& g) : cmd(c), m_graph(g) {}
        const RenderGraph& m_graph;
    };

    // ---------------------------------------------------------------------------------
    // RenderGraph — frame graph that turns declared passes into optimal GPU submissions.
    //
    // Each frame:
    //     graph.reset();
    //     auto bb = graph.importTexture(swapChain.currentBackBuffer(), D3D12_RESOURCE_STATE_PRESENT);
    //     auto& gbuf = graph.addPass<GBufferData>("GBuffer", RGQueue::Graphics,
    //         [&](RGBuilder& b, GBufferData& d) { d.albedo = b.createTexture(...); b.write(d.albedo); },
    //         [](const GBufferData& d, RGContext& ctx) { ... record ... });
    //     graph.execute();
    //
    // What compile() does for you:
    //   1. Culls passes whose outputs are never consumed (and resources only they touch).
    //   2. Derives resource flags (RT/DS/UAV/SRV) from declared usage.
    //   3. Places transient resources in shared heaps with memory aliasing: resources whose
    //      lifetimes don't overlap share VRAM (typically 30-50% savings on a deferred frame).
    //      Placed resources are cached across frames, so steady-state cost is ~zero.
    //   4. Emits every transition / UAV / aliasing barrier, batched per pass, and the
    //      DiscardResource calls aliased render targets need.
    //   5. Splits work into per-queue batches, inserts the minimal cross-queue fence waits
    //      for async compute, and routes transitions the compute queue can't perform onto the
    //      graphics queue. A graphics batch is also split right before the first pass that
    //      depends on new async work, so the graphics passes declared before it overlap
    //      with that work (fence waits happen at batch boundaries).
    //   6. Records batches in parallel on the JobSystem (one command list each), then submits
    //      them in order.
    // ---------------------------------------------------------------------------------
    class RenderGraph : NonCopyable
    {
    public:
        explicit RenderGraph(GfxDevice& device);
        ~RenderGraph();

        void reset();

        RGTexture importTexture(TextureHandle texture, std::optional<D3D12_RESOURCE_STATES> finalState = std::nullopt);
        RGBuffer importBuffer(BufferHandle buffer, std::optional<D3D12_RESOURCE_STATES> finalState = std::nullopt);

        template <typename Data, typename Setup, typename Execute>
        const Data& addPass(std::string_view name, RGQueue queue, Setup&& setup, Execute&& execute)
        {
            auto data = std::make_shared<Data>();
            const u32 idx = beginPass(name, queue);
            RGBuilder builder(*this, idx);
            setup(builder, *data);
            m_passes[idx].execute = [data, exec = std::forward<Execute>(execute)](RGContext& ctx) mutable { exec(*data, ctx); };
            m_passes[idx].data    = data;
            return *data;
        }

        void execute();

        void setAsyncComputeEnabled(bool enabled) noexcept { m_asyncCompute = enabled; }
        [[nodiscard]] bool asyncComputeEnabled() const noexcept { return m_asyncCompute; }
        void setParallelRecording(bool enabled) noexcept { m_parallelRecording = enabled; }
        // T15.1: long batches are recorded in parts, into command lists of their own (submitted together).
        void setSplitRecording(bool enabled) noexcept { m_splitRecording = enabled; }
        // CPU time to record each pass of the last frame, in ms.
        void passRecordTimes(const std::function<void(std::string_view, f32)>& use) const { for (const PassCost& c : m_passCosts) use(c.name, c.ms); }
        [[nodiscard]] const RenderGraphStats& stats() const noexcept { return m_stats; }
        [[nodiscard]] const RGTextureDesc& desc(RGTexture t) const { return m_nodes[t.node].tdesc; }
        [[nodiscard]] std::string dumpGraphviz() const;  // .dot text of the last compiled frame
        [[nodiscard]] std::string describeBatches() const;  // queue, passes and fence waits of each batch (last frame)

    private:
        friend class RGBuilder;
        friend class RGContext;

        struct Access
        {
            u32 node{ 0 };
            RGAccess access{ RGAccess::ShaderRead };
            bool write{ false };
        };

        struct Pass
        {
            std::string name;
            RGQueue queue{ RGQueue::Graphics };
            bool sideEffect{ false };
            bool computeOnly{ false };
            bool alive{ false };
            std::vector<Access> accesses;
            std::function<void(RGContext&)> execute;
            std::shared_ptr<void> data;
            u32 batch{ kInvalidIndex };
            std::vector<D3D12_RESOURCE_BARRIER> barriers;
            std::vector<ID3D12Resource*> discards;
        };

        struct Node
        {
            std::string name;
            bool isTexture{ true };
            bool imported{ false };
            RGTextureDesc tdesc{};
            RGBufferDesc bdesc{};
            TextureHandle importedTexture{};
            BufferHandle importedBuffer{};
            std::optional<D3D12_RESOURCE_STATES> finalState;

            // compile results
            TextureUsage textureUsage{ TextureUsage::None };
            BufferUsage bufferUsage{ BufferUsage::None };
            u32 firstPass{ kInvalidIndex };
            u32 lastPass{ 0 };
            bool usedByAsync{ false };
            bool aliased{ false };
            bool touched{ false };
            Texture* texture{ nullptr };
            Buffer* buffer{ nullptr };
            std::array<i32, 2> lastBatch{ -1, -1 };
            std::array<bool, 2> lastWrite{ false, false };
            std::array<i32, 2> lastWriteBatch{ -1, -1 };  // last batch per queue that wrote or transitioned it
            u64 heapOffset{ 0 };
            u64 allocSize{ 0 };
            u64 allocAlign{ 0 };
            u32 heapCategory{ 0 };
        };

        struct Batch
        {
            QueueType queue{ QueueType::Graphics };
            std::vector<u32> passes;
            std::vector<D3D12_RESOURCE_BARRIER> epilogue;
            std::vector<u32> waits;
            std::vector<u32> waitNodes;  // per wait: the resource that caused it (kInvalidIndex = structural)
            u32 firstPart{ 0 }, partCount{ 0 };
            SyncPoint sync{};
            // T18.2: barrier/wait timing. One GpuProfiler barrier scope per batch; its first
            // segment either spans the wait from the previous same-queue batch (begin written at
            // the end of that batch's list) or the prologue barriers, further segments the gaps
            // between passes.
            u32 barrierScope{ kInvalidIndex };
            u32 nextGapScope{ kInvalidIndex };  // this batch's list begins the next same-queue batch's wait segment
            bool waitFromPrev{ false };         // first segment began at the end of the previous same-queue batch
        };

        // T15.1: a run of passes of one batch, recorded into its own command list.
        struct Part
        {
            u32 batch{ 0 };
            u32 begin{ 0 }, end{ 0 };  // into Batch::passes
            CommandList* list{ nullptr };
        };
        struct PassCost
        {
            std::string name;
            f32 ms{ 0.0f };            // smoothed
        };

        struct TransientHeap
        {
            ComPtr<ID3D12Heap> heap;
            u64 size{ 0 };
            u32 generation{ 0 };
            u64 fitsSince{ 0 };  // T15.5: first frame of the current run that needed much less
        };

        struct CachedTexture
        {
            Texture texture;
            u64 lastUsedFrame{ 0 };
            u32 category{ 0 };
        };
        struct CachedBuffer
        {
            Buffer buffer;
            u64 lastUsedFrame{ 0 };
            u32 category{ 0 };
        };

        u32 beginPass(std::string_view name, RGQueue queue);
        u32 addNode(Node&& n);

        void compile();
        void cullPasses();
        void computeLifetimes();
        void allocateTransients();
        void buildBatches();
        void computeBarriers();
        void record();
        void splitBatches();
        void recordPart(Part& part);
        void submit();
        void evictUnused();
        void evictCategory(u32 category);

        [[nodiscard]] D3D12_RESOURCE_STATES stateFor(RGAccess a, QueueType q, bool computeOnly) const;
        [[nodiscard]] ID3D12Resource* nativeOf(const Node& n) const;
        [[nodiscard]] D3D12_RESOURCE_STATES& stateOf(Node& n) const;
        void addWait(u32 batch, u32 onBatch, u32 node = kInvalidIndex);

        GfxDevice& m_device;
        std::vector<Pass> m_passes;
        std::vector<Node> m_nodes;
        std::vector<Batch> m_batches;
        std::vector<u32> m_order;  // alive pass indices in execution order
        bool m_asyncCompute{ true };
        bool m_parallelRecording{ true };
        bool m_splitRecording{ true };
        std::vector<Part> m_parts;
        std::vector<PassCost> m_passCosts;  // by index in m_passes; another pass there means unknown
        RenderGraphStats m_stats{};
        u64 m_frame{ 0 };

        std::vector<TransientHeap> m_heaps;  // one per GpuMemoryAllocator category in use
        std::unordered_map<u64, std::unique_ptr<CachedTexture>> m_textureCache;
        std::unordered_map<u64, std::unique_ptr<CachedBuffer>> m_bufferCache;
        std::unordered_map<u64, D3D12_RESOURCE_ALLOCATION_INFO> m_allocInfoCache;
    };
}
