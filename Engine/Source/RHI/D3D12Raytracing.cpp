#include <Acheron/RHI/D3D12Raytracing.h>
#include <Acheron/Core/Logger.h>
#include <algorithm>
#include <cstring>

namespace acheron::rhi
{
    namespace
    {
        ComPtr<ID3D12Resource> createAsBuffer(
            ID3D12Device* dev,
            u64 sizeBytes,
            D3D12_RESOURCE_STATES initialState,
            std::wstring_view debugName)
        {
            const u64 aligned = alignUp((std::max)(sizeBytes, 256ull), 256ull);
            const auto hp = heapProps(D3D12_HEAP_TYPE_DEFAULT);
            const auto rd = bufferResourceDesc(aligned, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            ComPtr<ID3D12Resource> res;
            checkHr(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, initialState, nullptr, IID_PPV_ARGS(&res)),
                "CreateASBuffer");
            setDebugName(res.Get(), debugName);
            return res;
        }
    }

    RaytracingScene::RaytracingScene(D3D12Device& device)
        : m_device(device)
    {
        m_supported = m_device.adapterInfo().supportsInlineRaytracing && (m_device.device5() != nullptr);
        if (m_supported)
        {
            for (u32 i = 0; i < kFramesInFlight; ++i)
            {
                m_tlasSlots[i].srv = m_device.srvHeap().allocate();
            }
            ACH_LOG_INFO("DXR", "Hardware DirectX Raytracing (DXR 1.1 Inline RayQuery) initialized on {}.",
                m_device.adapterInfo().name);
        }
        else
        {
            ACH_LOG_INFO("DXR", "DXR 1.1 not available on adapter; using high-speed CSM + GTAO fallback.");
        }
    }

    RaytracingScene::~RaytracingScene()
    {
        m_device.waitForGpuIdle();
        for (auto& slot : m_tlasSlots)
        {
            if (slot.instanceBuffer && slot.mappedInstances)
            {
                D3D12_RANGE written{ 0, 0 };
                slot.instanceBuffer->Unmap(0, &written);
                slot.mappedInstances = nullptr;
            }
            if (slot.srv.isValid())
            {
                m_device.srvHeap().free(slot.srv);
                slot.srv = {};
            }
        }
        m_blasCache.clear();
        m_dynamicBlasCache.clear();
    }

    void RaytracingScene::clearCache()
    {
        m_device.waitForGpuIdle();
        m_blasCache.clear();
        m_dynamicBlasCache.clear();
    }

    D3D12_GPU_VIRTUAL_ADDRESS RaytracingScene::getOrBuildBlas(const Mesh& mesh)
    {
        if (!m_supported || !mesh.isUploaded() || mesh.indexCount() == 0) return 0;

        const auto vbv = mesh.vertexBufferView();
        const auto ibv = mesh.indexBufferView();

        auto it = m_blasCache.find(&mesh);
        if (it != m_blasCache.end() &&
            it->second.vbAddress == vbv.BufferLocation &&
            it->second.indexCount == mesh.indexCount() &&
            it->second.resultBuffer)
        {
            return it->second.resultBuffer->GetGPUVirtualAddress();
        }

        if (it != m_blasCache.end())
        {
            // Replacing an existing BLAS (e.g. sculpted landscape): ensure previous TLAS frames finished reading it
            m_device.waitForGpuIdle();
        }

        // Build Hardware BLAS synchronously once per mesh
        D3D12_RAYTRACING_GEOMETRY_DESC geomDesc{};
        geomDesc.Type                                 = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        geomDesc.Flags                                = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
        geomDesc.Triangles.Transform3x4               = 0;
        geomDesc.Triangles.IndexFormat                = DXGI_FORMAT_R32_UINT;
        geomDesc.Triangles.VertexFormat               = DXGI_FORMAT_R32G32B32_FLOAT;
        geomDesc.Triangles.IndexCount                 = mesh.indexCount();
        geomDesc.Triangles.VertexCount                = mesh.vertexCount();
        geomDesc.Triangles.IndexBuffer                = ibv.BufferLocation;
        geomDesc.Triangles.VertexBuffer.StartAddress  = vbv.BufferLocation;
        geomDesc.Triangles.VertexBuffer.StrideInBytes = sizeof(Vertex);

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
        inputs.Type           = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        inputs.Flags          = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
        inputs.NumDescs       = 1;
        inputs.DescsLayout    = D3D12_ELEMENTS_LAYOUT_ARRAY;
        inputs.pGeometryDescs = &geomDesc;

        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO prebuild{};
        m_device.device5()->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &prebuild);
        if (prebuild.ResultDataMaxSizeInBytes == 0) return 0;

        const std::wstring wName(mesh.name().begin(), mesh.name().end());
        auto resultBuf  = createAsBuffer(m_device.device(), prebuild.ResultDataMaxSizeInBytes,
            D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE, L"BLAS_" + wName);
        auto scratchBuf = createAsBuffer(m_device.device(), prebuild.ScratchDataSizeInBytes,
            D3D12_RESOURCE_STATE_COMMON, L"BLAS_Scratch_" + wName);

        m_device.executeImmediate([&](ID3D12GraphicsCommandList* cmd) {
            ComPtr<ID3D12GraphicsCommandList4> cmd4;
            if (FAILED(cmd->QueryInterface(IID_PPV_ARGS(&cmd4)))) return;

            D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC buildDesc{};
            buildDesc.Inputs                           = inputs;
            buildDesc.DestAccelerationStructureData    = resultBuf->GetGPUVirtualAddress();
            buildDesc.ScratchAccelerationStructureData = scratchBuf->GetGPUVirtualAddress();
            cmd4->BuildRaytracingAccelerationStructure(&buildDesc, 0, nullptr);

            D3D12_RESOURCE_BARRIER uav{};
            uav.Type          = D3D12_RESOURCE_BARRIER_TYPE_UAV;
            uav.UAV.pResource = resultBuf.Get();
            cmd->ResourceBarrier(1, &uav);
        });

        BlasEntry entry{};
        entry.vbAddress    = vbv.BufferLocation;
        entry.indexCount   = mesh.indexCount();
        entry.resultBuffer = std::move(resultBuf);
        const D3D12_GPU_VIRTUAL_ADDRESS addr = entry.resultBuffer->GetGPUVirtualAddress();
        m_blasCache[&mesh] = std::move(entry);
        return addr;
    }

    void RaytracingScene::ensureTlasCapacity(
        TlasSlot& slot,
        u32 instanceCount,
        u64 reqResultBytes,
        u64 reqScratchBytes,
        u32 frameSlot)
    {
        if (instanceCount > slot.instanceCapacity)
        {
            if (slot.instanceBuffer && slot.mappedInstances)
            {
                D3D12_RANGE written{ 0, 0 };
                slot.instanceBuffer->Unmap(0, &written);
                slot.mappedInstances = nullptr;
            }
            const u32 newCap = (std::max)(instanceCount + 64u, 256u);
            const auto hp = heapProps(D3D12_HEAP_TYPE_UPLOAD);
            const auto rd = bufferResourceDesc(static_cast<u64>(newCap) * sizeof(D3D12_RAYTRACING_INSTANCE_DESC));
            checkHr(m_device.device()->CreateCommittedResource(
                &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_GENERIC_READ,
                nullptr, IID_PPV_ARGS(&slot.instanceBuffer)), "CreateTlasInstanceBuffer");
            setDebugName(slot.instanceBuffer.Get(), std::format(L"TLAS_Instances_{}", frameSlot));

            D3D12_RANGE readNone{ 0, 0 };
            checkHr(slot.instanceBuffer->Map(0, &readNone, reinterpret_cast<void**>(&slot.mappedInstances)), "MapTlasInstances");
            slot.instanceCapacity = newCap;
        }

        if (reqResultBytes > slot.resultBytes)
        {
            const u64 allocBytes = alignUp(reqResultBytes + reqResultBytes / 2 + 4096ull, 256ull);
            slot.resultBuffer = createAsBuffer(m_device.device(), allocBytes,
                D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,
                std::format(L"TLAS_Result_{}", frameSlot));
            slot.resultBytes = allocBytes;

            // Update RTAS SRV descriptor (pResource MUST be nullptr for acceleration structures!)
            D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
            srvDesc.Shader4ComponentMapping                  = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            srvDesc.ViewDimension                            = D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE;
            srvDesc.RaytracingAccelerationStructure.Location = slot.resultBuffer->GetGPUVirtualAddress();
            m_device.device()->CreateShaderResourceView(nullptr, &srvDesc, slot.srv.cpu);
        }

        if (reqScratchBytes > slot.scratchBytes)
        {
            const u64 allocBytes = alignUp(reqScratchBytes + reqScratchBytes / 2 + 4096ull, 256ull);
            slot.scratchBuffer = createAsBuffer(m_device.device(), allocBytes,
                D3D12_RESOURCE_STATE_COMMON,
                std::format(L"TLAS_Scratch_{}", frameSlot));
            slot.scratchBytes = allocBytes;
        }
    }

    bool RaytracingScene::buildTlas(
        D3D12CommandContext& cmdCtx,
        u32 frameSlot,
        const std::vector<RtInstanceInput>& instances)
    {
        if (!m_supported || !cmdCtx.cmdList4()) return false;
        auto& slot = m_tlasSlots[frameSlot % kFramesInFlight];
        slot.valid = false;
        m_lastInstanceCount = 0;

        // Gather valid instances (build any missing BLASes first!)
        std::vector<D3D12_RAYTRACING_INSTANCE_DESC> descs;
        descs.reserve(instances.size());

        for (const auto& inst : instances)
        {
            if (!inst.mesh && inst.customBlasAddress == 0) continue;
            const D3D12_GPU_VIRTUAL_ADDRESS blasAddr =
                (inst.customBlasAddress != 0) ? inst.customBlasAddress : getOrBuildBlas(*inst.mesh);
            if (blasAddr == 0) continue;

            D3D12_RAYTRACING_INSTANCE_DESC d{};
            const auto& m = inst.worldMatrix.m;
            // Transpose DirectXMath row-vector Mat4 into DXR row-major 3x4 affine matrix
            d.Transform[0][0] = m._11; d.Transform[0][1] = m._21; d.Transform[0][2] = m._31; d.Transform[0][3] = m._41;
            d.Transform[1][0] = m._12; d.Transform[1][1] = m._22; d.Transform[1][2] = m._32; d.Transform[1][3] = m._42;
            d.Transform[2][0] = m._13; d.Transform[2][1] = m._23; d.Transform[2][2] = m._33; d.Transform[2][3] = m._43;
            d.InstanceID                          = inst.instanceId & 0x00FFFFFFu;
            d.InstanceMask                        = inst.instanceMask;
            d.InstanceContributionToHitGroupIndex = 0;
            d.Flags                               = inst.isOpaque ? D3D12_RAYTRACING_INSTANCE_FLAG_FORCE_OPAQUE
                                                                  : D3D12_RAYTRACING_INSTANCE_FLAG_NONE;
            d.AccelerationStructure               = blasAddr;
            descs.push_back(d);
        }

        if (descs.empty()) return false;

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS tlasInputs{};
        tlasInputs.Type        = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
        tlasInputs.Flags       = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
        tlasInputs.NumDescs    = static_cast<UINT>(descs.size());
        tlasInputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;

        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO prebuild{};
        m_device.device5()->GetRaytracingAccelerationStructurePrebuildInfo(&tlasInputs, &prebuild);
        if (prebuild.ResultDataMaxSizeInBytes == 0) return false;

        ensureTlasCapacity(slot, static_cast<u32>(descs.size()),
            prebuild.ResultDataMaxSizeInBytes, prebuild.ScratchDataSizeInBytes, frameSlot);

        std::memcpy(slot.mappedInstances, descs.data(), descs.size() * sizeof(D3D12_RAYTRACING_INSTANCE_DESC));
        tlasInputs.InstanceDescs = slot.instanceBuffer->GetGPUVirtualAddress();

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC buildDesc{};
        buildDesc.Inputs                           = tlasInputs;
        buildDesc.DestAccelerationStructureData    = slot.resultBuffer->GetGPUVirtualAddress();
        buildDesc.ScratchAccelerationStructureData = slot.scratchBuffer->GetGPUVirtualAddress();

        cmdCtx.cmdList4()->BuildRaytracingAccelerationStructure(&buildDesc, 0, nullptr);
        cmdCtx.uavBarrier(slot.resultBuffer.Get());
        cmdCtx.flushBarriers();

        slot.valid = true;
        m_lastInstanceCount = static_cast<u32>(descs.size());
        return true;
    }

    D3D12_GPU_VIRTUAL_ADDRESS RaytracingScene::refitDynamicBlas(
        D3D12CommandContext& cmdCtx,
        u64 entityKey,
        u32 frameSlot,
        const Mesh& mesh,
        D3D12_GPU_VIRTUAL_ADDRESS skinnedPositionsVA)
    {
        if (!m_supported || !cmdCtx.cmdList4() || !mesh.isUploaded() || mesh.indexCount() == 0 || skinnedPositionsVA == 0)
        {
            return 0;
        }

        const auto ibv = mesh.indexBufferView();
        const u32 vCount = mesh.vertexCount();
        const u32 iCount = mesh.indexCount();
        auto& slot = m_dynamicBlasCache[entityKey][frameSlot % kFramesInFlight];

        D3D12_RAYTRACING_GEOMETRY_DESC geomDesc{};
        geomDesc.Type                                 = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        geomDesc.Flags                                = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
        geomDesc.Triangles.Transform3x4               = 0;
        geomDesc.Triangles.IndexFormat                = DXGI_FORMAT_R32_UINT;
        geomDesc.Triangles.VertexFormat               = DXGI_FORMAT_R32G32B32_FLOAT;
        geomDesc.Triangles.IndexCount                 = iCount;
        geomDesc.Triangles.VertexCount                = vCount;
        geomDesc.Triangles.IndexBuffer                = ibv.BufferLocation;
        geomDesc.Triangles.VertexBuffer.StartAddress  = skinnedPositionsVA;
        geomDesc.Triangles.VertexBuffer.StrideInBytes = 12; // packed float3

        const bool canRefit = slot.builtOnce &&
                              slot.vertexCount == vCount &&
                              slot.indexCount == iCount &&
                              slot.ibAddress == ibv.BufferLocation &&
                              slot.resultBuffer &&
                              slot.scratchBuffer;

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs{};
        inputs.Type           = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        inputs.Flags          = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE |
                                D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
        inputs.NumDescs       = 1;
        inputs.DescsLayout    = D3D12_ELEMENTS_LAYOUT_ARRAY;
        inputs.pGeometryDescs = &geomDesc;

        if (!canRefit)
        {
            D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO prebuild{};
            m_device.device5()->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &prebuild);
            if (prebuild.ResultDataMaxSizeInBytes == 0) return 0;

            const u64 reqRes = alignUp(prebuild.ResultDataMaxSizeInBytes, 256ull);
            const u64 reqScr = alignUp((std::max)(prebuild.ScratchDataSizeInBytes, prebuild.UpdateScratchDataSizeInBytes) + 4096ull, 256ull);

            if (!slot.resultBuffer || slot.resultBytes < reqRes)
            {
                slot.resultBuffer = createAsBuffer(m_device.device(), reqRes,
                    D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE,
                    std::format(L"DynBLAS_{}_{}", entityKey, frameSlot));
                slot.resultBytes = reqRes;
            }
            if (!slot.scratchBuffer || slot.scratchBytes < reqScr)
            {
                slot.scratchBuffer = createAsBuffer(m_device.device(), reqScr,
                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                    std::format(L"DynBLAS_Scratch_{}_{}", entityKey, frameSlot));
                slot.scratchBytes = reqScr;
            }
            slot.vertexCount = vCount;
            slot.indexCount  = iCount;
            slot.ibAddress   = ibv.BufferLocation;
            slot.builtOnce   = true;
        }
        else
        {
            inputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
        }

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC buildDesc{};
        buildDesc.Inputs                           = inputs;
        buildDesc.DestAccelerationStructureData    = slot.resultBuffer->GetGPUVirtualAddress();
        buildDesc.SourceAccelerationStructureData  = canRefit ? slot.resultBuffer->GetGPUVirtualAddress() : 0;
        buildDesc.ScratchAccelerationStructureData = slot.scratchBuffer->GetGPUVirtualAddress();

        cmdCtx.cmdList4()->BuildRaytracingAccelerationStructure(&buildDesc, 0, nullptr);
        cmdCtx.uavBarrier(slot.resultBuffer.Get());
        cmdCtx.uavBarrier(slot.scratchBuffer.Get());
        cmdCtx.flushBarriers();

        return slot.resultBuffer->GetGPUVirtualAddress();
    }

    bool RaytracingScene::hasValidTlas(u32 frameSlot) const noexcept
    {
        return m_supported && m_tlasSlots[frameSlot % kFramesInFlight].valid;
    }

    D3D12_GPU_VIRTUAL_ADDRESS RaytracingScene::tlasGpuAddress(u32 frameSlot) const noexcept
    {
        const auto& s = m_tlasSlots[frameSlot % kFramesInFlight];
        return (m_supported && s.valid && s.resultBuffer) ? s.resultBuffer->GetGPUVirtualAddress() : 0;
    }

    DescriptorHandle RaytracingScene::tlasSrv(u32 frameSlot) const noexcept
    {
        return m_tlasSlots[frameSlot % kFramesInFlight].srv;
    }
}
