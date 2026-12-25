#include <Acheron/Render/RaytracingWorld.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Gfx/PipelineCache.h>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace acheron::render
{
    using namespace gfx;

    static_assert(sizeof(D3D12_RAYTRACING_INSTANCE_DESC) == 64, "D3D12_RAYTRACING_INSTANCE_DESC must be 64 bytes");

    bool RaytracingWorld::verifyGpuDescLayout(std::string& error)
    {
        // Verify bitfield packing in Shaders/World/RtInstances.hlsl matches D3D12_RAYTRACING_INSTANCE_DESC.
        D3D12_RAYTRACING_INSTANCE_DESC ref{};
        ref.Transform[0][0] = 1.0f; ref.Transform[0][3] = 2.5f;
        ref.Transform[1][1] = 3.0f; ref.Transform[1][3] = -4.5f;
        ref.Transform[2][2] = 5.0f; ref.Transform[2][3] = 6.25f;
        ref.InstanceID                          = 0x00123456u;
        ref.InstanceMask                        = 0xABu;
        ref.InstanceContributionToHitGroupIndex = 0x00004321u;
        ref.Flags                               = D3D12_RAYTRACING_INSTANCE_FLAG_FORCE_OPAQUE;
        ref.AccelerationStructure               = 0x0000012345678900ull;

        struct Packed
        {
            f32 row0[4];
            f32 row1[4];
            f32 row2[4];
            u32 idAndMask;
            u32 hitAndFlags;
            u32 blasAddrLo;
            u32 blasAddrHi;
        };
        static_assert(sizeof(Packed) == sizeof(D3D12_RAYTRACING_INSTANCE_DESC));

        Packed p{};
        std::memcpy(p.row0, ref.Transform[0], 16);
        std::memcpy(p.row1, ref.Transform[1], 16);
        std::memcpy(p.row2, ref.Transform[2], 16);
        const u32 flagsAndMask = 0xABu | (static_cast<u32>(D3D12_RAYTRACING_INSTANCE_FLAG_FORCE_OPAQUE) << 8) | (0x4321u << 16);
        p.idAndMask   = (0x00123456u & 0x00FFFFFFu) | ((flagsAndMask & 0xFFu) << 24);
        p.hitAndFlags = ((flagsAndMask >> 16) & 0x00FFFFFFu) | (((flagsAndMask >> 8) & 0xFFu) << 24);
        p.blasAddrLo  = static_cast<u32>(ref.AccelerationStructure & 0xFFFFFFFFull);
        p.blasAddrHi  = static_cast<u32>(ref.AccelerationStructure >> 32);

        if (std::memcmp(&ref, &p, sizeof(ref)) != 0)
        {
            error = "GPU RtInstanceDescGpu bitfield layout does not match D3D12_RAYTRACING_INSTANCE_DESC";
            return false;
        }
        return true;
    }

    RaytracingWorld::RaytracingWorld(GfxDevice& device, content::AssetDatabase& assets)
        : m_device(device), m_assets(assets)
    {
        m_tlasSlotLastRead.fill(kNeverUsed);
        m_supported = device.caps().supportsRaytracing() && device.native5() != nullptr;
        if (m_supported)
        {
            m_instanceDescsPso = device.pipelines().createCompute({
                "World.RtInstanceDescs",
                { "World/RtInstances.hlsl", "RtInstanceDescsCS", "cs_6_6" }
            });
            m_patchDescsPso = device.pipelines().createCompute({
                "World.RtPatchDescs",
                { "World/RtInstances.hlsl", "RtPatchDescsCS", "cs_6_6" }
            });
            ACH_LOG_INFO("Raytracing", "DXR 1.1 inline raytracing active (BLAS/TLAS + DDGI + RT reflections).");
        }
    }

    RaytracingWorld::~RaytracingWorld()
    {
        for (auto& [k, e] : m_blas)
            if (e.buffer.isValid()) m_device.destroy(e.buffer);
        for (auto& [k, e] : m_dynamicBlas)
            if (e.buffer.isValid()) m_device.destroy(e.buffer);
        if (m_scratch.isValid()) m_device.destroy(m_scratch);
        for (BufferHandle& h : m_tlasSlots)
            if (h.isValid()) m_device.destroy(h);
        for (BufferHandle& h : m_compactionUav)
            if (h.isValid()) m_device.destroy(h);
        for (BufferHandle& h : m_compactionReadback)
            if (h.isValid()) m_device.destroy(h);
        if (m_gpuInstanceDescs.isValid()) m_device.destroy(m_gpuInstanceDescs);
    }

    void RaytracingWorld::ensureScratch(u64 bytes)
    {
        bytes = alignUp((std::max<u64>)(bytes, 64 * 1024), 256);
        if (m_scratch.isValid() && m_scratchSize >= bytes) return;
        if (m_scratch.isValid()) m_device.destroy(m_scratch);
        u64 cap = 1024 * 1024;
        while (cap < bytes) cap *= 2;
        BufferDesc bd{};
        bd.size  = cap;
        bd.usage = BufferUsage::UnorderedAccess;
        bd.name  = "RT.Scratch";
        m_scratch     = m_device.createBuffer(bd);
        m_scratchSize = cap;
    }

    void RaytracingWorld::ensureTlasSlot(u32 slot, u64 bytes)
    {
        bytes = alignUp((std::max<u64>)(bytes, 64 * 1024), 256);
        if (m_tlasSlots[slot].isValid() && m_tlasSlotSizes[slot] >= bytes) return;
        if (m_tlasSlots[slot].isValid()) m_device.destroy(m_tlasSlots[slot]);
        if (slot == m_activeTlasSlot) m_tlasValid = false;
        u64 cap = 256 * 1024;
        while (cap < bytes) cap *= 2;
        BufferDesc bd{};
        bd.size  = cap;
        bd.usage = BufferUsage::AccelerationStructure;
        bd.name  = "RT.TLAS";
        m_tlasSlots[slot]     = m_device.createBuffer(bd);
        m_tlasSlotSizes[slot] = cap;
    }

    void RaytracingWorld::ensureCompactionBuffers(u32 slot, u32 queryCount)
    {
        if (m_compactionUav[slot].isValid() && m_compactionReadback[slot].isValid() && m_compactionCaps[slot] >= queryCount)
            return;
        if (m_compactionUav[slot].isValid()) m_device.destroy(m_compactionUav[slot]);
        if (m_compactionReadback[slot].isValid()) m_device.destroy(m_compactionReadback[slot]);
        u32 cap = 64;
        while (cap < queryCount) cap *= 2;
        const u64 bytes = alignUp(static_cast<u64>(cap) * sizeof(u64), 256);

        BufferDesc ud{};
        ud.size  = bytes;
        ud.usage = BufferUsage::UnorderedAccess;
        ud.name  = "RT.CompactionQuery";
        m_compactionUav[slot] = m_device.createBuffer(ud);

        BufferDesc rd{};
        rd.size   = bytes;
        rd.usage  = BufferUsage::None;
        rd.memory = MemoryType::Readback;
        rd.name   = "RT.CompactionReadback";
        m_compactionReadback[slot] = m_device.createBuffer(rd);
        m_compactionCaps[slot] = cap;
    }

    void RaytracingWorld::ensureGpuInstanceBuffers(u32 count)
    {
        if (m_gpuInstanceDescs.isValid() && m_gpuInstanceCap >= count)
            return;
        if (m_gpuInstanceDescs.isValid()) m_device.destroy(m_gpuInstanceDescs);
        u32 cap = 256;
        while (cap < count) cap *= 2;

        BufferDesc dd{};
        dd.size   = static_cast<u64>(cap) * sizeof(D3D12_RAYTRACING_INSTANCE_DESC);
        dd.stride = sizeof(D3D12_RAYTRACING_INSTANCE_DESC);
        dd.usage  = BufferUsage::UnorderedAccess | BufferUsage::ShaderResource;
        dd.name   = "RT.InstanceDescs";
        m_gpuInstanceDescs = m_device.createBuffer(dd);
        m_gpuInstanceCap   = cap;
        m_gpuDescsValid    = false;
    }

    void RaytracingWorld::processCompletedCompactions(
        u64 gpuFrame,
        std::vector<std::pair<D3D12_GPU_VIRTUAL_ADDRESS, BufferHandle>>& toCompact)
    {
        if (m_pendingCompactions.empty()) return;

        auto writeIt = m_pendingCompactions.begin();
        for (auto it = m_pendingCompactions.begin(); it != m_pendingCompactions.end(); ++it)
        {
            if (gpuFrame < it->readyFrame)
            {
                if (writeIt != it) *writeIt = *it;
                ++writeIt;
                continue;
            }

            // Frame slot's GPU fence has already passed in GfxDevice::beginFrame(): zero CPU wait.
            const BufferHandle rbHandle = m_compactionReadback[it->frameSlot];
            auto blasIt = m_blas.find(it->meshKey);
            if (!rbHandle.isValid() || blasIt == m_blas.end()) continue;
            BlasEntry& entry = blasIt->second;
            if (entry.compacted || entry.revision != it->revision || entry.buffer != it->originalBuffer) continue;

            const Buffer& rb = m_device.get(rbHandle);
            if (!rb.mapped) continue;
            u64 compactedSize = 0;
            std::memcpy(&compactedSize, rb.mapped + static_cast<usize>(it->querySlot) * sizeof(u64), sizeof(u64));
            const u64 alignedCompact = alignUp((std::max<u64>)(compactedSize, 256), 256);

            if (compactedSize > 0 && alignedCompact + 256 <= entry.uncompactedBytes)
            {
                const D3D12_GPU_VIRTUAL_ADDRESS srcGpu = m_device.get(entry.buffer).gpuAddress;
                BufferDesc bd{};
                bd.size  = alignedCompact;
                bd.usage = BufferUsage::AccelerationStructure;
                bd.name  = std::format("RT.BLAS.{}", entry.name);
                const BufferHandle compactBuf = m_device.createBuffer(bd);

                // Old uncompacted buffer stays alive for kMaxFramesInFlight frames via deferReleaseBuffer
                // (safe for both this frame's CopyRaytracingAccelerationStructure read and any in-flight traces).
                m_device.destroy(entry.buffer);
                entry.buffer         = compactBuf;
                entry.compacted      = true;
                entry.compactedBytes = alignedCompact;
                ++m_compactedBlasCount;
                m_blasUncompactedBytes += entry.uncompactedBytes;
                m_blasCompactedBytes   += alignedCompact;

                // Update fast table cache so the new compacted GPU address is picked up everywhere.
                if (const content::MeshAsset* mesh = m_assets.mesh(it->meshKey);
                    mesh && mesh->tableIndex < m_staticCache.size() && m_staticCache[mesh->tableIndex].meshId == it->meshKey)
                {
                    m_staticCache[mesh->tableIndex].gpuAddress = m_device.get(compactBuf).gpuAddress;
                }

                toCompact.emplace_back(srcGpu, compactBuf);
            }
            else
            {
                entry.compacted      = true;
                entry.compactedBytes = entry.uncompactedBytes;
            }
        }
        m_pendingCompactions.erase(writeIt, m_pendingCompactions.end());
    }

    RGBuffer RaytracingWorld::buildPasses(RenderGraph& graph, RGBuffer vertices, RGBuffer indices,
                                          const std::vector<RtInstanceDesc>& instances, const RtBuildOptions& opt)
    {
        if (opt.incremental != m_prevIncremental)
        {
            m_tlasValid       = false;
            m_gpuDescsValid   = false;
            m_prevIncremental = opt.incremental;
        }
        if (!opt.incremental)
            return buildPassesLegacy(graph, vertices, indices, instances, opt.refit);

        m_lastInstanceCount = 0;
        m_usedGpuDescs      = false;
        ++m_frame;
        if (!m_supported || instances.empty()) return {};

        const u64 gpuFrame  = m_device.frameIndex();
        const u32 frameSlot = m_device.frameSlot();
        ID3D12Device5* dev5 = m_device.native5();
        const Buffer& vb    = m_device.get(m_assets.vertexBuffer());
        const Buffer& ib    = m_device.get(m_assets.indexBuffer());

        // 0. Harvest completed static BLAS compaction size queries from kMaxFramesInFlight frames ago.
        struct CompactOp
        {
            D3D12_GPU_VIRTUAL_ADDRESS srcGpu{ 0 };
            D3D12_GPU_VIRTUAL_ADDRESS dstGpu{ 0 };
            ID3D12Resource* dstRes{ nullptr };
        };
        std::vector<std::pair<D3D12_GPU_VIRTUAL_ADDRESS, BufferHandle>> compactPairs;
        processCompletedCompactions(gpuFrame, compactPairs);
        std::vector<CompactOp> toCompact;
        toCompact.reserve(compactPairs.size());
        for (const auto& [srcGpu, dstHandle] : compactPairs)
        {
            const Buffer& dstBuf = m_device.get(dstHandle);
            toCompact.push_back({ srcGpu, dstBuf.gpuAddress, dstBuf.resource.Get() });
        }

        struct PendingBlas
        {
            D3D12_RAYTRACING_GEOMETRY_DESC geom{};
            D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS flags{ D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE };
            D3D12_GPU_VIRTUAL_ADDRESS srcGpu{ 0 };
            D3D12_GPU_VIRTUAL_ADDRESS dstGpu{ 0 };
            ID3D12Resource* dstRes{ nullptr };
            u64 scratchOffset{ 0 };
            u32 querySlot{ kInvalidIndex };  // static BLAS compaction postbuild-info slot
            bool wait{ false };
        };
        std::vector<PendingBlas> toBuild;
        u64 maxScratch = 0, scratchAt = 0;
        constexpr u64 kScratchBudget = 48ull << 20;
        u32 compactionQueryCount = 0;

        auto makeGeomDesc = [&](u32 firstVert, u32 vertCount, u32 firstIdx, u32 idxCount) {
            D3D12_RAYTRACING_GEOMETRY_DESC gd{};
            gd.Type                                 = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
            gd.Flags                                = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
            gd.Triangles.VertexBuffer.StartAddress  = vb.gpuAddress + static_cast<u64>(firstVert) * sizeof(content::Vertex);
            gd.Triangles.VertexBuffer.StrideInBytes = sizeof(content::Vertex);
            gd.Triangles.VertexCount                = vertCount;
            gd.Triangles.VertexFormat               = DXGI_FORMAT_R32G32B32_FLOAT;
            gd.Triangles.IndexBuffer                = ib.gpuAddress + static_cast<u64>(firstIdx) * sizeof(u32);
            gd.Triangles.IndexCount                 = idxCount;
            gd.Triangles.IndexFormat                = DXGI_FORMAT_R32_UINT;
            return gd;
        };

        // 1. Collect BLAS work + fast incremental dirty/layout check + sparse patch list in one pass.
        m_curBinds.clear();
        m_curBinds.reserve(instances.size());
        m_dirtyPatches.clear();

        // Movement is reported from one frame to the next: after a frame without us (ray tracing switched off) compare everything.
        const bool missedFrames = m_lastBuildFrame == kNeverUsed || m_lastBuildFrame + 1 != gpuFrame;
        m_lastBuildFrame        = gpuFrame;

        const usize prevCount = m_prevState.size();
        bool sameLayout        = m_tlasValid && toCompact.empty();
        bool anyTransformMoved = opt.originChanged;
        bool largeMove         = opt.originChanged;
        constexpr f32 kMaxRefitDistSq = 4.0f * 4.0f;  // 4 m from last full TLAS rebuild -> rebuild for tree quality

        // The structure of a mesh that keeps its shape; built when it is not there or the mesh changed.
        const auto standing = [&](const content::MeshAsset* mesh) {
            auto it = m_blas.find(mesh->id);
            const bool stale = (it == m_blas.end()) || (it->second.revision != mesh->revision) ||
                               (it->second.firstVertex != mesh->firstVertex) || (it->second.vertexCount != mesh->vertexCount) ||
                               (it->second.firstIndex != mesh->firstIndex) || (it->second.indexCount != mesh->indexCount);
            if (stale)
            {
                D3D12_RAYTRACING_GEOMETRY_DESC gd = makeGeomDesc(mesh->firstVertex, mesh->vertexCount, mesh->firstIndex, mesh->indexCount);
                D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
                inputs.Type           = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
                inputs.Flags          = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE |
                                        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_COMPACTION;
                inputs.NumDescs       = 1;
                inputs.DescsLayout    = D3D12_ELEMENTS_LAYOUT_ARRAY;
                inputs.pGeometryDescs = &gd;

                D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info{};
                dev5->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &info);

                BlasEntry& entry = m_blas[mesh->id];
                const u64 needBytes = alignUp((std::max<u64>)(info.ResultDataMaxSizeInBytes, 256), 256);
                if (!entry.buffer.isValid() || m_device.get(entry.buffer).desc.size < needBytes || entry.compacted)
                {
                    if (entry.buffer.isValid()) m_device.destroy(entry.buffer);
                    BufferDesc bd{};
                    bd.size  = needBytes;
                    bd.usage = BufferUsage::AccelerationStructure;
                    bd.name  = std::format("RT.BLAS.{}", mesh->name);
                    entry.buffer = m_device.createBuffer(bd);
                }
                entry.revision         = mesh->revision;
                entry.firstVertex      = mesh->firstVertex;
                entry.vertexCount      = mesh->vertexCount;
                entry.firstIndex       = mesh->firstIndex;
                entry.indexCount       = mesh->indexCount;
                entry.uncompactedBytes = m_device.get(entry.buffer).desc.size;
                entry.compactedBytes   = 0;
                entry.refittable       = false;
                entry.allowCompaction  = true;
                entry.compacted        = false;
                entry.refits           = 0;
                entry.name             = mesh->name;

                const u32 qSlot = compactionQueryCount++;
                m_pendingCompactions.push_back({
                    mesh->id, mesh->revision, entry.buffer,
                    gpuFrame + kMaxFramesInFlight, frameSlot, qSlot
                });

                const u64 need = alignUp((std::max<u64>)(info.ScratchDataSizeInBytes, 256), 256);
                const bool wait = scratchAt > 0 && scratchAt + need > kScratchBudget;
                if (wait) scratchAt = 0;
                const Buffer& bBuf = m_device.get(entry.buffer);
                toBuild.push_back({ gd, inputs.Flags, 0, bBuf.gpuAddress, bBuf.resource.Get(), scratchAt, qSlot, wait });
                scratchAt += need;
                maxScratch = (std::max)(maxScratch, scratchAt);
                it = m_blas.find(mesh->id);
            }
            it->second.lastFrame = m_frame;
            const D3D12_GPU_VIRTUAL_ADDRESS blasGpu = m_device.get(it->second.buffer).gpuAddress;
            const u32 tidx = mesh->tableIndex;
            if (tidx >= m_staticCache.size()) m_staticCache.resize(static_cast<usize>(tidx) + 1);
            m_staticCache[tidx] = { mesh->id, mesh->revision, blasGpu };
            return blasGpu;
        };
        // T25.9: of meshes that will be drawn sooner or later, a few in each frame, so that a wall that breaks finds those of its pieces.
        for (u32 n = 0; n < kAheadPerFrame;)
        {
            const u64 id = m_assets.takeSoon();
            if (!id) break;
            const content::MeshAsset* mesh = m_assets.mesh(id);
            if (!mesh || mesh->vertexCount == 0 || mesh->indexCount == 0) continue;
            (void)standing(mesh);
            ++n;
        }

        u32 outIdx = 0;
        for (const RtInstanceDesc& inst : instances)
        {
            const content::MeshAsset* mesh = inst.mesh ? inst.mesh : m_assets.mesh(inst.meshId);
            if (!mesh || mesh->vertexCount == 0 || mesh->indexCount == 0) continue;

            const bool dynamic = (inst.dynamicVertexOffset != kInvalidIndex);
            const u64 blasKey = dynamic ? inst.dynamicKey : mesh->id;
            D3D12_GPU_VIRTUAL_ADDRESS blasGpu = 0;

            if (!dynamic)
            {
                // O(1) flat-array fast path for already-built static BLASes (eliminates 10k hash lookups/frame).
                const u32 tidx = mesh->tableIndex;
                if (tidx < m_staticCache.size() &&
                    m_staticCache[tidx].meshId == mesh->id &&
                    m_staticCache[tidx].revision == mesh->revision &&
                    m_staticCache[tidx].gpuAddress != 0)
                {
                    blasGpu = m_staticCache[tidx].gpuAddress;
                }
                else
                {
                    blasGpu = standing(mesh);
                }
            }
            else
            {
                // Dynamic (skinned / cloth / morphed) BLAS:
                // Refit in place only when vertices changed, with periodic full rebuilds.
                // Safe across frames on the graphics queue because GPU Skinning transitions `vertices`
                // from NON_PIXEL_SHADER_RESOURCE -> UNORDERED_ACCESS before writing this frame's pose,
                // synchronizing all prior-frame raytracing shaders (which all read `vertices`).
                const u32 firstVert = inst.dynamicVertexOffset;
                const content::MeshLod* level = inst.lod < mesh->lods.size() ? &mesh->lods[inst.lod] : nullptr;
                const u32 vertCount = level ? level->vertexCount : mesh->vertexCount;
                const u32 firstIdx  = level ? level->firstIndex  : mesh->firstIndex;
                const u32 idxCount  = level ? level->indexCount  : mesh->indexCount;
                const u64 key       = inst.dynamicKey;

                auto it = m_dynamicBlas.find(key);
                const bool stale = (it == m_dynamicBlas.end()) || (it->second.revision != mesh->revision) ||
                                   (it->second.firstVertex != firstVert) || (it->second.vertexCount != vertCount) ||
                                   (it->second.firstIndex != firstIdx) || (it->second.indexCount != idxCount);
                const u32 rebuildPeriod = 120u + static_cast<u32>((key * 0x9E3779B97F4A7C15ull) >> 58);
                const bool update = opt.refit && !stale && it->second.refittable && it->second.refits < rebuildPeriod;
                const bool needsBuild = stale || (!opt.refit || inst.moved);
                if (needsBuild)
                {
                    D3D12_RAYTRACING_GEOMETRY_DESC gd = makeGeomDesc(firstVert, vertCount, firstIdx, idxCount);
                    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
                    inputs.Type           = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
                    inputs.Flags          = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
                    if (opt.refit) inputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE;
                    inputs.NumDescs       = 1;
                    inputs.DescsLayout    = D3D12_ELEMENTS_LAYOUT_ARRAY;
                    inputs.pGeometryDescs = &gd;

                    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info{};
                    dev5->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &info);

                    BlasEntry& entry = m_dynamicBlas[key];
                    const u64 needBytes = alignUp((std::max<u64>)(info.ResultDataMaxSizeInBytes, 256), 256);
                    bool reallocated = false;
                    if (!entry.buffer.isValid() || m_device.get(entry.buffer).desc.size < needBytes)
                    {
                        if (entry.buffer.isValid()) m_device.destroy(entry.buffer);
                        BufferDesc bd{};
                        bd.size  = needBytes;
                        bd.usage = BufferUsage::AccelerationStructure;
                        bd.name  = std::format("RT.BLAS.{}", mesh->name);
                        entry.buffer = m_device.createBuffer(bd);
                        reallocated = true;
                    }
                    entry.revision    = mesh->revision;
                    entry.firstVertex = firstVert;
                    entry.vertexCount = vertCount;
                    entry.firstIndex  = firstIdx;
                    entry.indexCount  = idxCount;
                    entry.refittable  = opt.refit;
                    const bool doBlasUpdate = update && !reallocated;
                    entry.refits      = doBlasUpdate ? entry.refits + 1 : 0;
                    if (doBlasUpdate) ++m_dynamicBlasRefits;
                    else              ++m_dynamicBlasBuilds;

                    const u64 need = alignUp((std::max<u64>)(doBlasUpdate ? info.UpdateScratchDataSizeInBytes : info.ScratchDataSizeInBytes, 256), 256);
                    const bool wait = scratchAt > 0 && scratchAt + need > kScratchBudget;
                    if (wait) scratchAt = 0;
                    const Buffer& dstBuf = m_device.get(entry.buffer);
                    toBuild.push_back({
                        gd,
                        inputs.Flags | (doBlasUpdate ? D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE
                                                     : D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_NONE),
                        doBlasUpdate ? dstBuf.gpuAddress : 0,
                        dstBuf.gpuAddress, dstBuf.resource.Get(), scratchAt, kInvalidIndex, wait
                    });
                    scratchAt += need;
                    maxScratch = (std::max)(maxScratch, scratchAt);
                    it = m_dynamicBlas.find(key);
                }
                it->second.lastFrame = m_frame;
                blasGpu = m_device.get(it->second.buffer).gpuAddress;
            }

            const u32 flagsAndMask = (inst.shadows ? 0xFFu : 0xFDu) | (inst.cutout ? static_cast<u32>(D3D12_RAYTRACING_INSTANCE_FLAG_FORCE_NON_OPAQUE) << 8 : 0u);  // HitGroup=0
            const u32 blasLo = static_cast<u32>(blasGpu & 0xFFFFFFFFull);
            const u32 blasHi = static_cast<u32>(blasGpu >> 32);
            m_curBinds.push_back({ inst.instanceIndex, flagsAndMask, blasLo, blasHi });

            if (sameLayout)
            {
                if (outIdx >= prevCount)
                {
                    sameLayout = false;
                }
                else
                {
                    const PrevInstanceState& prev = m_prevState[outIdx];
                    const bool blasAddrChanged = (prev.blasGpu != blasGpu);
                    // Static BLAS address change (compaction or mesh swap) -> full rebuild;
                    // a dynamic BLAS that grew into another buffer is only patched (DXR allows another non-null address on a TLAS update).
                    if (prev.instanceIndex != inst.instanceIndex ||
                        prev.flagsAndMask  != flagsAndMask ||
                        prev.isDynamic     != dynamic ||
                        prev.blasKey       != blasKey ||
                        (!dynamic && blasAddrChanged))
                    {
                        sameLayout = false;
                    }
                    else
                    {
                        bool xformChanged = false;
                        // Another owner in this place: one instance went and another came in the same frame, the ones between moved up.
                        if (inst.transformMoved || missedFrames || prev.owner != inst.owner)
                        {
                            const auto& M = inst.world.m;
                            const f32 curT[12] = {
                                M._11, M._21, M._31, M._41,
                                M._12, M._22, M._32, M._42,
                                M._13, M._23, M._33, M._43
                            };
                            if (std::memcmp(curT, prev.transform, sizeof(curT)) != 0)
                            {
                                xformChanged      = true;
                                anyTransformMoved = true;
                                if (!largeMove)
                                {
                                    const Vec3 dp = Vec3{ M._41, M._42, M._43 } - prev.buildPos;
                                    if (dp.lengthSq() > kMaxRefitDistSq) largeMove = true;
                                }
                            }
                        }
                        if (xformChanged || blasAddrChanged)
                        {
                            m_dirtyPatches.push_back({ outIdx, inst.instanceIndex, flagsAndMask, blasLo, blasHi });
                        }
                    }
                }
            }
            ++outIdx;
        }

        if (outIdx != prevCount) sameLayout = false;

        // Reclaim dynamic BLASes of characters that left the scene.
        for (auto it = m_dynamicBlas.begin(); it != m_dynamicBlas.end();)
        {
            if (it->second.lastFrame + 30 < m_frame)
            {
                if (it->second.buffer.isValid()) m_device.destroy(it->second.buffer);
                it = m_dynamicBlas.erase(it);
            }
            else ++it;
        }

        const u32 count = static_cast<u32>(m_curBinds.size());
        if (count == 0) return {};
        m_lastInstanceCount = count;
        m_layoutChanged     = !sameLayout;

        // 2. Skip everything when nothing is dirty (same layout, no moved transforms, no BLAS work).
        if (sameLayout && !anyTransformMoved && toBuild.empty() && toCompact.empty())
        {
            ++m_tlasSkips;
            m_tlasSlotLastRead[m_activeTlasSlot] = gpuFrame;
            return graph.importBuffer(m_tlasSlots[m_activeTlasSlot]);
        }

        // 3. Decide TLAS update vs full rebuild.
        constexpr u32 kRebuildInterval = 240;
        const bool forceRebuild = !sameLayout || !m_tlasValid || largeMove ||
                                  (m_updatesSinceRebuild >= kRebuildInterval) || !toCompact.empty();
        const bool doUpdate = !forceRebuild;

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS tlasInputs{};
        tlasInputs.Type        = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
        tlasInputs.Flags       = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD |
                                 D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE;
        tlasInputs.NumDescs    = count;
        tlasInputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;

        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO tlasInfo{};
        dev5->GetRaytracingAccelerationStructurePrebuildInfo(&tlasInputs, &tlasInfo);

        // Give TLAS its own scratch slice when it fits alongside BLAS scratch (avoids a scratch UAV barrier).
        const u64 tlasScratchNeed = alignUp((std::max<u64>)(
            tlasInfo.UpdateScratchDataSizeInBytes, tlasInfo.ScratchDataSizeInBytes), 256);  // either may follow
        bool tlasScratchWait = false;
        u64 tlasScratchOffset = 0;
        if (scratchAt > 0)
        {
            if (scratchAt + tlasScratchNeed <= kScratchBudget)
            {
                tlasScratchOffset = scratchAt;
                maxScratch = (std::max)(maxScratch, scratchAt + tlasScratchNeed);
            }
            else
            {
                tlasScratchWait = true;
                tlasScratchOffset = 0;
                maxScratch = (std::max)(maxScratch, tlasScratchNeed);
            }
        }
        else
        {
            maxScratch = (std::max)(maxScratch, tlasScratchNeed);
        }
        ensureScratch(maxScratch);

        // Pick a TLAS slot guaranteed not to be read by any frame in flight (graphics or async compute).
        u32 dstSlot = frameSlot;
        for (u32 i = 0; i < kMaxFramesInFlight; ++i)
        {
            const u32 cand = (frameSlot + i) % kMaxFramesInFlight;
            if (m_tlasSlotLastRead[cand] == kNeverUsed || m_tlasSlotLastRead[cand] + kMaxFramesInFlight <= gpuFrame)
            {
                dstSlot = cand;
                break;
            }
        }
        const u32 srcSlot = m_activeTlasSlot;
        const bool canUpdate = doUpdate && m_tlasValid && m_tlasSlots[srcSlot].isValid();
        ensureTlasSlot(dstSlot, tlasInfo.ResultDataMaxSizeInBytes);

        const bool useUpdate = canUpdate && m_tlasValid && m_tlasSlots[srcSlot].isValid();
        if (useUpdate)
        {
            tlasInputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
            ++m_updatesSinceRebuild;
            ++m_tlasUpdates;
        }
        else
        {
            m_updatesSinceRebuild = 0;
            ++m_tlasBuilds;
        }

        // Update m_prevState for next frame's dirty/displacement tracking (zero heap allocs in steady state).
        const bool resetBuildPos = !useUpdate;
        if (m_prevState.size() != count) m_prevState.resize(count);
        {
            u32 idx = 0;
            for (const RtInstanceDesc& inst : instances)
            {
                const content::MeshAsset* mesh = inst.mesh ? inst.mesh : m_assets.mesh(inst.meshId);
                if (!mesh || mesh->vertexCount == 0 || mesh->indexCount == 0) continue;
                const bool dynamic = (inst.dynamicVertexOffset != kInvalidIndex);
                PrevInstanceState& st = m_prevState[idx];
                const GpuRtBind& b = m_curBinds[idx];
                st.blasKey       = dynamic ? inst.dynamicKey : mesh->id;
                st.blasGpu       = (static_cast<u64>(b.blasAddrHi) << 32) | b.blasAddrLo;
                st.instanceIndex = b.instanceIndex;
                st.flagsAndMask  = b.flagsAndMask;
                st.isDynamic     = dynamic;
                if (!sameLayout || resetBuildPos || inst.transformMoved || missedFrames || st.owner != inst.owner)
                {
                    const auto& M = inst.world.m;
                    st.transform[0] = M._11; st.transform[1] = M._21; st.transform[2]  = M._31; st.transform[3]  = M._41;
                    st.transform[4] = M._12; st.transform[5] = M._22; st.transform[6]  = M._32; st.transform[7]  = M._42;
                    st.transform[8] = M._13; st.transform[9] = M._23; st.transform[10] = M._33; st.transform[11] = M._43;
                    if (resetBuildPos) st.buildPos = { M._41, M._42, M._43 };
                }
                st.owner = inst.owner;
                ++idx;
            }
        }

        // 4. Instance descriptors:
        //    - Large scenes (>= kGpuInstanceDescThreshold): persistent VRAM RT.InstanceDescs.
        //      Full compute build on layout change; sparse compute patch of only the K dirty
        //      instances on steady-state frames (0 dispatches if K == 0!).
        //    - Small scenes (< kGpuInstanceDescThreshold): direct inline frame upload (< 16 KiB)
        //      to avoid an extra pass/barrier overhead on 10-50 instance scenes.
        RGBuffer gpuDescsRg{};
        const bool gpuDescsReady = opt.instanceSrv != kInvalidIndex &&
                                   count >= kGpuInstanceDescThreshold &&
                                   m_instanceDescsPso.isValid() && m_patchDescsPso.isValid() &&
                                   m_device.pipelines().get(m_instanceDescsPso) != nullptr &&
                                   m_device.pipelines().get(m_patchDescsPso) != nullptr;
        m_usedGpuDescs = gpuDescsReady;

        if (gpuDescsReady)
        {
            ensureGpuInstanceBuffers(count);
            const RGBuffer descRg = graph.importBuffer(m_gpuInstanceDescs);
            const u32 instanceSrv = opt.instanceSrv;

            if (!sameLayout || !m_gpuDescsValid || opt.originChanged)
            {
                // Full build from StructuredBuffer<Instance> + frame-uploaded binds (runs only on layout/origin change).
                const u32 bindSrv = m_device.uploadFrameStructured(m_curBinds.data(), count);
                struct DescBuildData { RGBuffer descs; };
                gpuDescsRg = graph.addPass<DescBuildData>("RT Instance Descs", RGQueue::Graphics,
                    [&](RGBuilder& b, DescBuildData& d) {
                        b.computePass();
                        d.descs = b.write(descRg, RGAccess::UnorderedAccess);
                    },
                    [this, instanceSrv, bindSrv, count](const DescBuildData& d, RGContext& ctx) {
                        CommandList& cmd = ctx.cmd;
                        cmd.setPipeline(m_instanceDescsPso);
                        if (!cmd.hasValidPipeline()) return;
                        const u32 push[4] = { instanceSrv, bindSrv, ctx.uav(d.descs), count };
                        cmd.setPushConstants(push, 4);
                        cmd.dispatch((count + 63u) / 64u, 1, 1);
                    }).descs;
                m_gpuDescsValid = true;
            }
            else if (!m_dirtyPatches.empty())
            {
                // Sparse patch: only upload + touch the K instances that actually moved or rotated BLAS slot!
                const u32 patchCount = static_cast<u32>(m_dirtyPatches.size());
                const u32 patchSrv = m_device.uploadFrameStructured(m_dirtyPatches.data(), patchCount);
                struct DescPatchData { RGBuffer descs; };
                gpuDescsRg = graph.addPass<DescPatchData>("RT Instance Descs", RGQueue::Graphics,
                    [&](RGBuilder& b, DescPatchData& d) {
                        b.computePass();
                        d.descs = b.write(descRg, RGAccess::UnorderedAccess);
                    },
                    [this, instanceSrv, patchSrv, patchCount](const DescPatchData& d, RGContext& ctx) {
                        CommandList& cmd = ctx.cmd;
                        cmd.setPipeline(m_patchDescsPso);
                        if (!cmd.hasValidPipeline()) return;
                        const u32 push[4] = { instanceSrv, patchSrv, ctx.uav(d.descs), patchCount };
                        cmd.setPushConstants(push, 4);
                        cmd.dispatch((patchCount + 63u) / 64u, 1, 1);
                    }).descs;
            }
            else
            {
                // K == 0: persistent VRAM descriptor buffer is already 100% up to date!
                gpuDescsRg = descRg;
            }
            tlasInputs.InstanceDescs = m_device.get(m_gpuInstanceDescs).gpuAddress;
        }
        else
        {
            m_gpuDescsValid = false;  // not kept up to date meanwhile
            m_scratchDescs.resize(count);
            for (u32 i = 0; i < count; ++i)
            {
                D3D12_RAYTRACING_INSTANCE_DESC& d = m_scratchDescs[i];
                const PrevInstanceState& st = m_prevState[i];
                std::memcpy(d.Transform, st.transform, sizeof(d.Transform));
                d.InstanceID                          = st.instanceIndex & 0x00FFFFFFu;
                d.InstanceMask                        = st.flagsAndMask & 0xFFu;
                d.InstanceContributionToHitGroupIndex = 0;
                d.Flags                               = (st.flagsAndMask >> 8) & 0xFFu;
                d.AccelerationStructure               = st.blasGpu;
            }
            const u64 descBytes = static_cast<u64>(count) * sizeof(D3D12_RAYTRACING_INSTANCE_DESC);
            const TransientAllocation instUpload = m_device.allocateFrameMemory(descBytes, D3D12_RAYTRACING_INSTANCE_DESCS_BYTE_ALIGNMENT);
            std::memcpy(instUpload.cpu, m_scratchDescs.data(), static_cast<usize>(descBytes));
            tlasInputs.InstanceDescs = instUpload.gpu;
        }

        // 5. Compaction postbuild-info buffers if any static BLAS is built this frame.
        RGBuffer compUavRg{};
        D3D12_GPU_VIRTUAL_ADDRESS compUavGpu = 0;
        if (compactionQueryCount > 0)
        {
            ensureCompactionBuffers(frameSlot, compactionQueryCount);
            compUavRg  = graph.importBuffer(m_compactionUav[frameSlot]);
            compUavGpu = m_device.get(m_compactionUav[frameSlot]).gpuAddress;
        }

        const D3D12_GPU_VIRTUAL_ADDRESS srcTlasGpu = useUpdate ? m_device.get(m_tlasSlots[srcSlot]).gpuAddress : 0;

        const RGBuffer tlasRg    = graph.importBuffer(m_tlasSlots[dstSlot]);
        const RGBuffer scratchRg = graph.importBuffer(m_scratch);
        const RGBuffer srcTlasRg = (useUpdate && srcSlot != dstSlot) ? graph.importBuffer(m_tlasSlots[srcSlot]) : RGBuffer{};

        m_activeTlasSlot            = dstSlot;
        m_tlasSlotLastRead[dstSlot] = gpuFrame;
        m_tlasValid                 = true;

        // Computed before addPass: the execute lambda below moves toBuild.
        const bool hasBlas = !toBuild.empty();
        struct RtBuildData { RGBuffer tlas, scratch, srcTlas, gpuDescs, compUav; };
        const RtBuildData& built = graph.addPass<RtBuildData>("RT Acceleration Structures", RGQueue::Graphics,
            [&, hasBlas](RGBuilder& b, RtBuildData& d) {
                b.computePass();
                if (hasBlas)
                {
                    b.read(vertices);
                    b.read(indices);
                }
                if (srcTlasRg.isValid())  d.srcTlas  = b.read(srcTlasRg, RGAccess::AccelerationStructure);
                if (gpuDescsRg.isValid()) d.gpuDescs = b.read(gpuDescsRg, RGAccess::ShaderRead);
                if (compUavRg.isValid())  d.compUav  = b.write(compUavRg, RGAccess::UnorderedAccess);
                d.scratch = b.write(scratchRg, RGAccess::UnorderedAccess);
                d.tlas    = b.write(tlasRg, RGAccess::AccelerationStructure);
            },
            [toBuild = std::move(toBuild), toCompact = std::move(toCompact), tlasInputs, srcTlasGpu,
             tlasScratchOffset, tlasScratchWait, compUavGpu](const RtBuildData& d, RGContext& ctx) mutable {
                CommandList& cmd = ctx.cmd;
                cmd.flushBarriers();
                ID3D12GraphicsCommandList6* cl = cmd.native6();
                if (!cl) return;
                const D3D12_GPU_VIRTUAL_ADDRESS scratchGpu = ctx.buffer(d.scratch).gpuAddress;
                ID3D12Resource* scratchRes = ctx.buffer(d.scratch).resource.Get();

                // A. Static BLAS compaction copies (from previous frames' postbuild size queries).
                for (const auto& pc : toCompact)
                {
                    cl->CopyRaytracingAccelerationStructure(
                        pc.dstGpu, pc.srcGpu, D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_COMPACT);
                    cmd.uavBarrier(pc.dstRes);
                }

                // B. Static BLAS builds (+ postbuild compacted size query) and dirty dynamic BLAS
                //    refits in place or builds.
                for (auto& pb : toBuild)
                {
                    if (pb.wait)
                    {
                        cmd.uavBarrier(scratchRes);
                        cmd.flushBarriers();
                    }
                    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC bd{};
                    bd.DestAccelerationStructureData    = pb.dstGpu;
                    bd.SourceAccelerationStructureData  = pb.srcGpu;
                    bd.ScratchAccelerationStructureData = scratchGpu + pb.scratchOffset;
                    bd.Inputs.Type                      = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
                    bd.Inputs.Flags                     = pb.flags;
                    bd.Inputs.NumDescs                  = 1;
                    bd.Inputs.DescsLayout               = D3D12_ELEMENTS_LAYOUT_ARRAY;
                    bd.Inputs.pGeometryDescs            = &pb.geom;

                    if (pb.querySlot != kInvalidIndex && compUavGpu != 0)
                    {
                        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC post{};
                        post.DestBuffer = compUavGpu + static_cast<u64>(pb.querySlot) * sizeof(u64);
                        post.InfoType   = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE;
                        cl->BuildRaytracingAccelerationStructure(&bd, 1, &post);
                    }
                    else
                    {
                        cl->BuildRaytracingAccelerationStructure(&bd, 0, nullptr);
                    }
                    cmd.uavBarrier(pb.dstRes);
                }

                if (tlasScratchWait) cmd.uavBarrier(scratchRes);
                if (!toBuild.empty() || !toCompact.empty() || tlasScratchWait) cmd.flushBarriers();

                // C. Incremental TLAS update (out-of-place into free ring slot) or full rebuild.
                D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC td{};
                td.DestAccelerationStructureData    = ctx.buffer(d.tlas).gpuAddress;
                td.SourceAccelerationStructureData  = srcTlasGpu;
                td.ScratchAccelerationStructureData = scratchGpu + tlasScratchOffset;
                td.Inputs                           = tlasInputs;
                cl->BuildRaytracingAccelerationStructure(&td, 0, nullptr);
            });

        // 6. Copy compaction query results to this frame slot's readback buffer (runs only when new static BLASes were built).
        if (compactionQueryCount > 0)
        {
            const RGBuffer compRbRg = graph.importBuffer(m_compactionReadback[frameSlot]);
            const u64 copyBytes = static_cast<u64>(compactionQueryCount) * sizeof(u64);
            struct CompReadbackData { RGBuffer src, dst; };
            graph.addPass<CompReadbackData>("RT Compaction Query", RGQueue::Graphics,
                [&](RGBuilder& b, CompReadbackData& d) {
                    d.src = b.read(built.compUav, RGAccess::CopySource);
                    d.dst = b.write(compRbRg, RGAccess::CopyDest);
                    b.sideEffect();
                },
                [copyBytes](const CompReadbackData& d, RGContext& ctx) {
                    ctx.cmd.flushBarriers();
                    ctx.cmd.copyBuffer(ctx.buffer(d.dst), 0, ctx.buffer(d.src), 0, copyBytes);
                });
        }

        return built.tlas;
    }

    // =================================================================================
    // Pre-T18.4 legacy path (--no-incremental-rt): uncompacted static BLASes, CPU
    // instance descriptor build + upload, single-buffered TLAS.
    // =================================================================================
    RGBuffer RaytracingWorld::buildPassesLegacy(RenderGraph& graph, RGBuffer vertices, RGBuffer indices,
                                                const std::vector<RtInstanceDesc>& instances, bool refit)
    {
        m_lastInstanceCount = 0;
        m_usedGpuDescs      = false;
        ++m_frame;
        if (!m_supported || instances.empty()) return {};

        ID3D12Device5* dev5 = m_device.native5();
        const Buffer& vb    = m_device.get(m_assets.vertexBuffer());
        const Buffer& ib    = m_device.get(m_assets.indexBuffer());

        struct PendingBlas
        {
            D3D12_RAYTRACING_GEOMETRY_DESC geom{};
            D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS flags{ D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE };
            BufferHandle dst{};
            u64 scratchOffset{ 0 };
            bool update{ false };
            bool wait{ false };
        };
        std::vector<PendingBlas> toBuild;
        u64 maxScratch = 0, scratchAt = 0;
        constexpr u64 kScratchBudget = 48ull << 20;

        auto makeGeomDesc = [&](u32 firstVert, u32 vertCount, u32 firstIdx, u32 idxCount) {
            D3D12_RAYTRACING_GEOMETRY_DESC gd{};
            gd.Type                                 = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
            gd.Flags                                = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
            gd.Triangles.VertexBuffer.StartAddress  = vb.gpuAddress + static_cast<u64>(firstVert) * sizeof(content::Vertex);
            gd.Triangles.VertexBuffer.StrideInBytes = sizeof(content::Vertex);
            gd.Triangles.VertexCount                = vertCount;
            gd.Triangles.VertexFormat               = DXGI_FORMAT_R32G32B32_FLOAT;
            gd.Triangles.IndexBuffer                = ib.gpuAddress + static_cast<u64>(firstIdx) * sizeof(u32);
            gd.Triangles.IndexCount                 = idxCount;
            gd.Triangles.IndexFormat                = DXGI_FORMAT_R32_UINT;
            return gd;
        };

        std::vector<D3D12_RAYTRACING_INSTANCE_DESC> rtDescs;
        rtDescs.reserve(instances.size());

        for (const RtInstanceDesc& inst : instances)
        {
            const content::MeshAsset* mesh = m_assets.mesh(inst.meshId);
            if (!mesh || mesh->vertexCount == 0 || mesh->indexCount == 0) continue;

            const bool dynamic = (inst.dynamicVertexOffset != kInvalidIndex);
            const u32 firstVert = dynamic ? inst.dynamicVertexOffset : mesh->firstVertex;
            const content::MeshLod* level = dynamic && inst.lod < mesh->lods.size() ? &mesh->lods[inst.lod] : nullptr;
            const u32 vertCount = level ? level->vertexCount : mesh->vertexCount;
            const u32 firstIdx = level ? level->firstIndex : mesh->firstIndex, idxCount = level ? level->indexCount : mesh->indexCount;
            auto& table = dynamic ? m_dynamicBlas : m_blas;
            const u64 key = dynamic ? inst.dynamicKey : mesh->id;

            auto it = table.find(key);
            const bool stale = (it == table.end()) || (it->second.revision != mesh->revision) || (it->second.firstVertex != firstVert) ||
                               (it->second.vertexCount != vertCount) || (it->second.firstIndex != firstIdx) || (it->second.indexCount != idxCount);
            // T13.7: a character keeps its hierarchy and only moves its boxes. They grow loose, so each is built anew
            // now and then, not all in one frame.
            const bool update = dynamic && refit && !stale && it->second.refittable && it->second.refits < 120u + static_cast<u32>((key * 0x9E3779B97F4A7C15ull) >> 58);
            const bool needsBuild = stale || (dynamic && (!refit || inst.moved));
            if (needsBuild)
            {
                D3D12_RAYTRACING_GEOMETRY_DESC gd = makeGeomDesc(firstVert, vertCount, firstIdx, idxCount);
                D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
                inputs.Type           = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
                inputs.Flags          = dynamic ? D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD
                                                : D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
                if (dynamic && refit) inputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE;
                inputs.NumDescs       = 1;
                inputs.DescsLayout    = D3D12_ELEMENTS_LAYOUT_ARRAY;
                inputs.pGeometryDescs = &gd;

                D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO info{};
                dev5->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &info);

                BlasEntry& entry = table[key];
                const u64 needBytes = alignUp((std::max<u64>)(info.ResultDataMaxSizeInBytes, 256), 256);
                if (!entry.buffer.isValid() || m_device.get(entry.buffer).desc.size < needBytes)
                {
                    if (entry.buffer.isValid()) m_device.destroy(entry.buffer);
                    BufferDesc bd{};
                    bd.size  = needBytes;
                    bd.usage = BufferUsage::AccelerationStructure;
                    bd.name  = std::format("RT.BLAS.{}", mesh->name);
                    entry.buffer = m_device.createBuffer(bd);
                }
                entry.revision    = mesh->revision;
                entry.firstVertex = firstVert;
                entry.vertexCount = vertCount;
                entry.firstIndex  = firstIdx;
                entry.indexCount  = idxCount;
                entry.refittable  = dynamic && refit;
                entry.refits      = update ? entry.refits + 1 : 0;

                const u64 need = alignUp((std::max<u64>)(update ? info.UpdateScratchDataSizeInBytes : info.ScratchDataSizeInBytes, 256), 256);
                const bool wait = scratchAt > 0 && scratchAt + need > kScratchBudget;
                if (wait) scratchAt = 0;
                toBuild.push_back({ gd, inputs.Flags | (update ? D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE : D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_NONE), entry.buffer, scratchAt, update, wait });
                scratchAt += need;
                maxScratch = (std::max)(maxScratch, scratchAt);
                it = table.find(key);
            }
            it->second.lastFrame = m_frame;

            D3D12_RAYTRACING_INSTANCE_DESC d{};
            const auto& M = inst.world.m;
            d.Transform[0][0] = M._11; d.Transform[0][1] = M._21; d.Transform[0][2] = M._31; d.Transform[0][3] = M._41;
            d.Transform[1][0] = M._12; d.Transform[1][1] = M._22; d.Transform[1][2] = M._32; d.Transform[1][3] = M._42;
            d.Transform[2][0] = M._13; d.Transform[2][1] = M._23; d.Transform[2][2] = M._33; d.Transform[2][3] = M._43;
            d.InstanceID                          = inst.instanceIndex & 0x00FFFFFFu;
            d.InstanceMask                        = inst.shadows ? 0xFFu : 0xFDu;
            d.InstanceContributionToHitGroupIndex = 0;
            d.Flags                               = inst.cutout ? static_cast<UINT>(D3D12_RAYTRACING_INSTANCE_FLAG_FORCE_NON_OPAQUE) : 0u;
            d.AccelerationStructure               = m_device.get(it->second.buffer).gpuAddress;
            rtDescs.push_back(d);
        }

        for (auto it = m_dynamicBlas.begin(); it != m_dynamicBlas.end();)
        {
            if (it->second.lastFrame + 30 < m_frame)
            {
                if (it->second.buffer.isValid()) m_device.destroy(it->second.buffer);
                it = m_dynamicBlas.erase(it);
            }
            else ++it;
        }
        if (rtDescs.empty()) return {};
        m_lastInstanceCount = static_cast<u32>(rtDescs.size());

        // skip: nothing changed. update: same instances, moved or refitted, in place. rebuild: another set of instances, or
        // now and then to keep the hierarchy good.
        bool sameLayout = m_tlasValid && rtDescs.size() == m_prevDescs.size();
        bool identical  = sameLayout && toBuild.empty();
        for (usize i = 0; sameLayout && i < rtDescs.size(); ++i)
        {
            const D3D12_RAYTRACING_INSTANCE_DESC& a = rtDescs[i];
            const D3D12_RAYTRACING_INSTANCE_DESC& b = m_prevDescs[i];
            if (a.AccelerationStructure != b.AccelerationStructure || a.InstanceID != b.InstanceID) sameLayout = false;
            else if (identical && std::memcmp(a.Transform, b.Transform, sizeof(a.Transform)) != 0) identical = false;
        }
        if (!sameLayout) identical = false;
        m_layoutChanged = !sameLayout;
        if (identical)
        {
            ++m_tlasSkips;
            return graph.importBuffer(m_tlasSlots[0]);
        }
        constexpr u32 kRebuildInterval = 240;
        const bool update = sameLayout && m_updatesSinceRebuild < kRebuildInterval;

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS tlasInputs{};
        tlasInputs.Type        = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
        tlasInputs.Flags       = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE |
                                 D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE;
        tlasInputs.NumDescs    = static_cast<UINT>(rtDescs.size());
        tlasInputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;

        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO tlasInfo{};
        dev5->GetRaytracingAccelerationStructurePrebuildInfo(&tlasInputs, &tlasInfo);
        maxScratch = (std::max)({ maxScratch, static_cast<u64>(tlasInfo.ScratchDataSizeInBytes),
                                  static_cast<u64>(tlasInfo.UpdateScratchDataSizeInBytes) });
        ensureScratch(maxScratch);
        m_activeTlasSlot = 0;
        ensureTlasSlot(0, tlasInfo.ResultDataMaxSizeInBytes);
        const bool inPlace = update && m_tlasValid;
        if (inPlace)
        {
            tlasInputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
            ++m_updatesSinceRebuild;
            ++m_tlasUpdates;
        }
        else
        {
            m_updatesSinceRebuild = 0;
            ++m_tlasBuilds;
        }
        m_prevDescs = rtDescs;
        m_tlasValid = true;

        const TransientAllocation instUpload = m_device.allocateFrameMemory(
            rtDescs.size() * sizeof(D3D12_RAYTRACING_INSTANCE_DESC), D3D12_RAYTRACING_INSTANCE_DESCS_BYTE_ALIGNMENT);
        std::memcpy(instUpload.cpu, rtDescs.data(), rtDescs.size() * sizeof(D3D12_RAYTRACING_INSTANCE_DESC));
        tlasInputs.InstanceDescs = instUpload.gpu;

        const RGBuffer tlasRg    = graph.importBuffer(m_tlasSlots[0]);
        const RGBuffer scratchRg = graph.importBuffer(m_scratch);

        // Computed before addPass: the execute lambda below moves toBuild, and the two lambda
        // arguments may be constructed in either order.
        const bool hasBlas = !toBuild.empty();
        struct RtBuildData { RGBuffer tlas, scratch; };
        const RtBuildData& built = graph.addPass<RtBuildData>("RT Acceleration Structures", RGQueue::Graphics,
            [&, hasBlas](RGBuilder& b, RtBuildData& d) {
                if (hasBlas)
                {
                    b.read(vertices);
                    b.read(indices);
                }
                d.scratch = b.write(scratchRg, RGAccess::UnorderedAccess);
                d.tlas    = b.write(tlasRg, RGAccess::AccelerationStructure);
            },
            [this, toBuild = std::move(toBuild), tlasInputs, inPlace](const RtBuildData& d, RGContext& ctx) mutable {
                CommandList& cmd = ctx.cmd;
                cmd.flushBarriers();
                ID3D12GraphicsCommandList6* cl = cmd.native6();
                if (!cl) return;
                const D3D12_GPU_VIRTUAL_ADDRESS scratchGpu = ctx.buffer(d.scratch).gpuAddress;
                ID3D12Resource* scratchRes = ctx.buffer(d.scratch).resource.Get();

                for (auto& pb : toBuild)
                {
                    if (pb.wait)
                    {
                        cmd.uavBarrier(scratchRes);
                        cmd.flushBarriers();
                    }
                    Buffer& blasBuf = m_device.get(pb.dst);
                    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC bd{};
                    bd.DestAccelerationStructureData    = blasBuf.gpuAddress;
                    bd.SourceAccelerationStructureData  = pb.update ? blasBuf.gpuAddress : 0;
                    bd.ScratchAccelerationStructureData = scratchGpu + pb.scratchOffset;
                    bd.Inputs.Type                      = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
                    bd.Inputs.Flags                     = pb.flags;
                    bd.Inputs.NumDescs                  = 1;
                    bd.Inputs.DescsLayout               = D3D12_ELEMENTS_LAYOUT_ARRAY;
                    bd.Inputs.pGeometryDescs            = &pb.geom;
                    cl->BuildRaytracingAccelerationStructure(&bd, 0, nullptr);
                    cmd.uavBarrier(blasBuf.resource.Get());
                }
                cmd.uavBarrier(scratchRes);
                cmd.flushBarriers();

                D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC td{};
                td.DestAccelerationStructureData    = ctx.buffer(d.tlas).gpuAddress;
                td.SourceAccelerationStructureData  = inPlace ? td.DestAccelerationStructureData : 0;
                td.ScratchAccelerationStructureData = scratchGpu;
                td.Inputs                           = tlasInputs;
                cl->BuildRaytracingAccelerationStructure(&td, 0, nullptr);
            });

        return built.tlas;
    }
}
