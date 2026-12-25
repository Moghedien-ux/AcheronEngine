#pragma once
// =====================================================================================
// RaytracingWorld — DXR 1.1 acceleration structure manager (per-mesh BLAS cache with
// static compaction + dynamic BLAS refit in place + incremental multi-buffered
// TLAS + sparse GPU instance descriptor patcher) integrated with RenderGraph.
// =====================================================================================

#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Gfx/RenderGraph.h>
#include <array>
#include <string>
#include <unordered_map>
#include <vector>

namespace acheron::render
{
    struct RtInstanceDesc
    {
        u64 meshId{ 0 };
        const content::MeshAsset* mesh{ nullptr };  // optional pre-resolved pointer (avoids hash lookup per instance)
        u32 instanceIndex{ 0 };
        Mat4 world{};
        // Optional skinned vertex slice in the global vertex buffer (kInvalidIndex = use mesh rest pose).
        u32 dynamicVertexOffset{ kInvalidIndex };
        u64 dynamicKey{ 0 };
        u32 lod{ 0 };                // T13.7: level of detail of the mesh rays meet
        bool moved{ true };          // its skinned vertices are not where they were last frame
        bool transformMoved{ true }; // T18.4: world transform changed since last frame (or unknown)
        u64 owner{ 0 };              // whose instance it is: transformMoved speaks of the owner, not of the place in the list
        bool cutout{ false };        // T16.7: rays ask its texture at every triangle
        bool shadows{ true };        // T26.8: off = rays towards a light go through it (mask bit 1, kRtMaskShadow in RtHit.hlsli)
    };

    struct RtBuildOptions
    {
        bool refit{ true };                // T13.7: refit skinned BLASes
        bool incremental{ true };          // T18.4: compaction, displacement rebuild, multi-buffered TLAS/BLAS, GPU descs
        bool originChanged{ false };       // T10.1: camera-relative render origin shifted this frame
        u32  instanceSrv{ kInvalidIndex }; // GPU StructuredBuffer<Instance> SRV for compute descriptor build/patch
    };

    class RaytracingWorld : NonCopyable
    {
    public:
        RaytracingWorld(gfx::GfxDevice& device, content::AssetDatabase& assets);
        ~RaytracingWorld();

        [[nodiscard]] bool isSupported() const noexcept { return m_supported; }

        // Records BLAS builds/compactions and incremental TLAS update/build into `graph`.
        // Returns the imported TLAS RGBuffer (invalid if unsupported or empty scene).
        gfx::RGBuffer buildPasses(gfx::RenderGraph& graph, gfx::RGBuffer vertices, gfx::RGBuffer indices,
                                  const std::vector<RtInstanceDesc>& instances, const RtBuildOptions& opt);

        // Legacy overload kept for callers that only pass `refit`.
        gfx::RGBuffer buildPasses(gfx::RenderGraph& graph, gfx::RGBuffer vertices, gfx::RGBuffer indices,
                                  const std::vector<RtInstanceDesc>& instances, bool refit = true)
        {
            RtBuildOptions opt{};
            opt.refit = refit;
            return buildPasses(graph, vertices, indices, instances, opt);
        }

        [[nodiscard]] u32 blasCount() const noexcept { return static_cast<u32>(m_blas.size() + m_dynamicBlas.size()); }
        [[nodiscard]] u32 tlasInstanceCount() const noexcept { return m_lastInstanceCount; }
        // Cumulative TLAS work: full builds, in-place/out-of-place refits, frames skipped (scene unchanged).
        [[nodiscard]] u64 tlasBuilds() const noexcept { return m_tlasBuilds; }
        [[nodiscard]] u64 tlasUpdates() const noexcept { return m_tlasUpdates; }
        [[nodiscard]] u64 tlasSkips() const noexcept { return m_tlasSkips; }
        // T18.4: static BLAS compaction savings + dynamic BLAS build/refit counters.
        [[nodiscard]] u32 compactedBlasCount() const noexcept { return m_compactedBlasCount; }
        [[nodiscard]] u64 blasUncompactedBytes() const noexcept { return m_blasUncompactedBytes; }
        [[nodiscard]] u64 blasCompactedBytes() const noexcept { return m_blasCompactedBytes; }
        [[nodiscard]] u64 dynamicBlasBuilds() const noexcept { return m_dynamicBlasBuilds; }
        [[nodiscard]] u64 dynamicBlasRefits() const noexcept { return m_dynamicBlasRefits; }
        [[nodiscard]] u32 movedInstancesLastFrame() const noexcept { return static_cast<u32>(m_dirtyPatches.size()); }
        [[nodiscard]] bool usedGpuDescsLastFrame() const noexcept { return m_usedGpuDescs; }
        // True when the last buildPasses() saw a different instance set (added/removed/re-meshed).
        [[nodiscard]] bool layoutChanged() const noexcept { return m_layoutChanged; }

        // Verifies GPU instance descriptor binary layout matches D3D12_RAYTRACING_INSTANCE_DESC.
        static bool verifyGpuDescLayout(std::string& error);

    private:
        static constexpr u64 kNeverUsed = ~0ull;

        struct BlasEntry
        {
            gfx::BufferHandle buffer{};
            u64 revision{ 0 };
            u32 firstVertex{ 0 };
            u32 vertexCount{ 0 };
            u32 firstIndex{ 0 };
            u32 indexCount{ 0 };
            u64 uncompactedBytes{ 0 };
            u64 compactedBytes{ 0 };
            bool refittable{ false };
            bool allowCompaction{ false };
            bool compacted{ false };
            u32 refits{ 0 };       // since its last build
            u64 lastFrame{ 0 };
            std::string name;
        };

        struct StaticBlasCache
        {
            u64 meshId{ 0 };
            u64 revision{ 0 };
            D3D12_GPU_VIRTUAL_ADDRESS gpuAddress{ 0 };
        };

        struct PendingCompaction
        {
            u64 meshKey{ 0 };
            u64 revision{ 0 };
            gfx::BufferHandle originalBuffer{};
            u64 readyFrame{ 0 };
            u32 frameSlot{ 0 };
            u32 querySlot{ 0 };
        };

        struct GpuRtBind  // 16 bytes — matches Shaders/World/RtInstances.hlsl
        {
            u32 instanceIndex{ 0 };
            u32 flagsAndMask{ 0 };
            u32 blasAddrLo{ 0 };
            u32 blasAddrHi{ 0 };
        };

        struct GpuRtPatch  // 20 bytes — matches Shaders/World/RtInstances.hlsl
        {
            u32 rtIndex{ 0 };
            u32 instanceIndex{ 0 };
            u32 flagsAndMask{ 0 };
            u32 blasAddrLo{ 0 };
            u32 blasAddrHi{ 0 };
        };

        struct PrevInstanceState
        {
            u64 blasKey{ 0 };       // dynamicKey for dynamic BLASes, meshId for static BLASes
            u64 blasGpu{ 0 };
            u32 instanceIndex{ 0 };
            u32 flagsAndMask{ 0 };
            bool isDynamic{ false };
            u64 owner{ 0 };
            Vec3 buildPos{};        // translation at the last full TLAS rebuild (large-motion quality trigger)
            f32 transform[12]{};    // last 3x4 row-major transform (compared when the owner moved, is another one, or frames were missed)
        };

        gfx::RGBuffer buildPassesLegacy(gfx::RenderGraph& graph, gfx::RGBuffer vertices, gfx::RGBuffer indices,
                                        const std::vector<RtInstanceDesc>& instances, bool refit);

        void ensureScratch(u64 bytes);
        void ensureTlasSlot(u32 slot, u64 bytes);
        void ensureCompactionBuffers(u32 slot, u32 queryCount);
        void ensureGpuInstanceBuffers(u32 count);
        void processCompletedCompactions(u64 gpuFrame, std::vector<std::pair<D3D12_GPU_VIRTUAL_ADDRESS, gfx::BufferHandle>>& toCompact);

        // Always use persistent VRAM RT.InstanceDescs + sparse compute patching when GPU pipelines are ready:
        // when only skinned vertices animate (0 transform changes), 0 bytes are uploaded and 0 compute passes run.
        static constexpr u32 kGpuInstanceDescThreshold = 1;

        gfx::GfxDevice& m_device;
        content::AssetDatabase& m_assets;
        static constexpr u32 kAheadPerFrame = 16;  // T25.9
        bool m_supported{ false };
        gfx::PipelineHandle m_instanceDescsPso{};
        gfx::PipelineHandle m_patchDescsPso{};

        std::unordered_map<u64, BlasEntry> m_blas;
        std::unordered_map<u64, BlasEntry> m_dynamicBlas;
        std::vector<StaticBlasCache> m_staticCache;  // O(1) lookup by mesh->tableIndex
        std::vector<PendingCompaction> m_pendingCompactions;

        gfx::BufferHandle m_scratch{};
        u64 m_scratchSize{ 0 };

        // Ring-buffered TLAS slots: guarantees no frame in flight is reading a slot being updated/rebuilt.
        std::array<gfx::BufferHandle, gfx::kMaxFramesInFlight> m_tlasSlots{};
        std::array<u64, gfx::kMaxFramesInFlight> m_tlasSlotSizes{};
        std::array<u64, gfx::kMaxFramesInFlight> m_tlasSlotLastRead{};
        u32 m_activeTlasSlot{ 0 };

        // Async static BLAS compaction postbuild-info query buffers (zero CPU waits).
        std::array<gfx::BufferHandle, gfx::kMaxFramesInFlight> m_compactionUav{};
        std::array<gfx::BufferHandle, gfx::kMaxFramesInFlight> m_compactionReadback{};
        std::array<u32, gfx::kMaxFramesInFlight> m_compactionCaps{};

        // Persistent GPU instance-descriptor buffer (T18.4).
        gfx::BufferHandle m_gpuInstanceDescs{};
        u32 m_gpuInstanceCap{ 0 };
        bool m_gpuDescsValid{ false };
        bool m_usedGpuDescs{ false };

        // Reused CPU scratch vectors (zero per-frame heap allocations in steady state).
        std::vector<D3D12_RAYTRACING_INSTANCE_DESC> m_prevDescs;
        std::vector<D3D12_RAYTRACING_INSTANCE_DESC> m_scratchDescs;
        std::vector<PrevInstanceState> m_prevState;
        std::vector<GpuRtBind> m_curBinds;
        std::vector<GpuRtPatch> m_dirtyPatches;

        u32 m_lastInstanceCount{ 0 };
        bool m_tlasValid{ false };
        bool m_layoutChanged{ true };
        u64 m_lastBuildFrame{ kNeverUsed };  // of the last buildPasses with incremental upkeep
        bool m_prevIncremental{ true };
        u32 m_updatesSinceRebuild{ 0 };
        u64 m_frame{ 0 };
        u64 m_tlasBuilds{ 0 }, m_tlasUpdates{ 0 }, m_tlasSkips{ 0 };
        u32 m_compactedBlasCount{ 0 };
        u64 m_blasUncompactedBytes{ 0 }, m_blasCompactedBytes{ 0 };
        u64 m_dynamicBlasBuilds{ 0 }, m_dynamicBlasRefits{ 0 };
    };
}
