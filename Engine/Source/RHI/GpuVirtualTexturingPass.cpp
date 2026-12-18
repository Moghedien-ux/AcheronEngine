#include <Acheron/RHI/GpuVirtualTexturingPass.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace acheron
{
    bool GpuVirtualTexturingPass::compile(rhi::D3D12ShaderCompiler& compiler)
    {
        m_ps = compiler.compileFromFile(L"VirtualTexture.hlsl", L"PSMain", L"ps_6_0");
        return m_ps.has_value() && m_ps->isValid();
    }

    bool GpuVirtualTexturingPass::createResources(rhi::D3D12Device& device, u32 tilesX, u32 tilesY,
                                                  u32 atlasTilesX, u32 atlasTilesY, u32 totalFeedbackSlots)
    {
        tilesX = (std::max)(tilesX, 1u);
        tilesY = (std::max)(tilesY, 1u);
        atlasTilesX = (std::max)(atlasTilesX, 1u);
        atlasTilesY = (std::max)(atlasTilesY, 1u);
        m_tilesX = tilesX;
        m_tilesY = tilesY;

        const u32 tileCount = tilesX * tilesY;

        // Page table: one uint4 per virtual tile, all zero => non-resident.
        const std::vector<u32> pageTable(static_cast<size_t>(tileCount) * 4u, 0u);
        m_pageTable.createStatic(device, pageTable.data(),
            static_cast<u64>(pageTable.size()) * sizeof(u32),
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, L"Acheron_VtPageTable");

        // Resident page atlas (fixed tile size, UAV enabled for GPU tile baking).
        m_atlas = rhi::GpuTexture::createRenderTarget(
            device, atlasTilesX * kTileTexels, atlasTilesY * kTileTexels,
            DXGI_FORMAT_R8G8B8A8_UNORM, { 0.0f, 0.0f, 0.0f, 1.0f }, true, L"Acheron_VtAtlas");

        // Feedback buffer: either lock-free mip pyramid flags (totalFeedbackSlots * 4 aligned to 16)
        // or legacy 16-byte counter header + one uint per tile slot.
        const u64 feedbackBytes = (totalFeedbackSlots > 0u)
            ? alignUp(static_cast<u64>(totalFeedbackSlots) * 4ull, 16ull)
            : (16ull + static_cast<u64>(tileCount) * 4ull);
        m_feedbackBytes = feedbackBytes;
        D3D12_HEAP_PROPERTIES hp{ D3D12_HEAP_TYPE_DEFAULT };
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width            = feedbackBytes;
        rd.Height           = 1;
        rd.DepthOrArraySize = 1;
        rd.MipLevels        = 1;
        rd.SampleDesc.Count = 1;
        rd.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        rd.Flags            = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        rhi::checkHr(device.device()->CreateCommittedResource(
            &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&m_feedback)),
            "CreateCommittedResource VtFeedback");
        m_feedback->SetName(L"Acheron_VtFeedback");

        m_feedbackUav = device.srvHeap().allocate();
        D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
        uav.Format             = DXGI_FORMAT_R32_TYPELESS;
        uav.ViewDimension      = D3D12_UAV_DIMENSION_BUFFER;
        uav.Buffer.Flags       = D3D12_BUFFER_UAV_FLAG_RAW;
        uav.Buffer.NumElements = static_cast<u32>(feedbackBytes / 4u);
        device.device()->CreateUnorderedAccessView(m_feedback.Get(), nullptr, &uav, m_feedbackUav.cpu);

        return resourcesReady();
    }

    void GpuVirtualTexturingPass::uploadPageTable(rhi::D3D12Device& device, const std::vector<u32>& cpuTable)
    {
        if (!m_pageTable.isValid() || cpuTable.empty()) return;
        const u64 byteSize = static_cast<u64>(cpuTable.size()) * sizeof(u32);

        rhi::ComPtr<ID3D12Resource> staging;
        const auto upHeap = rhi::heapProps(D3D12_HEAP_TYPE_UPLOAD);
        const auto bufDesc = rhi::bufferResourceDesc(byteSize);
        rhi::checkHr(device.device()->CreateCommittedResource(
            &upHeap, D3D12_HEAP_FLAG_NONE, &bufDesc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&staging)),
            "CreateStagingBuffer VtPageTable");

        void* mapped = nullptr;
        D3D12_RANGE emptyRead{ 0, 0 };
        rhi::checkHr(staging->Map(0, &emptyRead, &mapped), "StagingBuffer::Map VtPageTable");
        std::memcpy(mapped, cpuTable.data(), static_cast<usize>(byteSize));
        staging->Unmap(0, nullptr);

        device.executeImmediate([&](ID3D12GraphicsCommandList* cmd) {
            constexpr D3D12_RESOURCE_STATES kSrvState =
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            const auto toCopy = rhi::makeTransitionBarrier(m_pageTable.native(), kSrvState, D3D12_RESOURCE_STATE_COPY_DEST);
            cmd->ResourceBarrier(1, &toCopy);
            cmd->CopyBufferRegion(m_pageTable.native(), 0, staging.Get(), 0, byteSize);
            const auto toFinal = rhi::makeTransitionBarrier(m_pageTable.native(), D3D12_RESOURCE_STATE_COPY_DEST, kSrvState);
            cmd->ResourceBarrier(1, &toFinal);
        });
    }
}