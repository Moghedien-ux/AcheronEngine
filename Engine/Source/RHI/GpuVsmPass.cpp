#include <Acheron/RHI/GpuVsmPass.h>

#include <algorithm>
#include <vector>

namespace acheron
{
    bool GpuVsmPass::compile(rhi::D3D12ShaderCompiler& compiler)
    {
        m_request = compiler.compileFromFile(L"VirtualShadowMap.hlsl", L"CSMain", L"cs_6_0");
        m_vs = compiler.compileFromFile(L"VirtualShadowMapRast.hlsl", L"VSMain", L"vs_6_0");
        m_ps = compiler.compileFromFile(L"VirtualShadowMapRast.hlsl", L"PSMain", L"ps_6_0");
        return isValid();
    }

    bool GpuVsmPass::createResources(rhi::D3D12Device& device, u32 tilesX, u32 tilesY,
                                     u32 atlasTilesX, u32 atlasTilesY, u32 pageTexels)
    {
        tilesX = (std::max)(tilesX, 1u);
        tilesY = (std::max)(tilesY, 1u);
        atlasTilesX = (std::max)(atlasTilesX, 1u);
        atlasTilesY = (std::max)(atlasTilesY, 1u);
        pageTexels = (std::max)(pageTexels, 32u);
        m_tilesX = tilesX;
        m_tilesY = tilesY;
        m_atlasTilesX = atlasTilesX;
        m_atlasTilesY = atlasTilesY;
        m_pageTexels = pageTexels;

        const u32 tileCount = tilesX * tilesY;
        const std::vector<u32> pageTable(static_cast<size_t>(tileCount) * 4u, 0u);
        m_pageTable.createStatic(device, pageTable.data(),
            static_cast<u64>(pageTable.size()) * sizeof(u32),
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, L"Acheron_VsmPageTable");

        m_atlas = rhi::GpuTexture::createDepthStencil(
            device, atlasTilesX * pageTexels, atlasTilesY * pageTexels,
            DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_R32_FLOAT,
            L"Acheron_VsmAtlas");

        const u64 requestBytes = 16ull + static_cast<u64>(tileCount) * 4ull;
        D3D12_HEAP_PROPERTIES hp{ D3D12_HEAP_TYPE_DEFAULT };
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width            = requestBytes;
        rd.Height           = 1;
        rd.DepthOrArraySize = 1;
        rd.MipLevels        = 1;
        rd.SampleDesc.Count = 1;
        rd.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        rd.Flags            = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        rhi::checkHr(device.device()->CreateCommittedResource(
            &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&m_requestBuf)),
            "CreateCommittedResource VsmRequest");
        m_requestBuf->SetName(L"Acheron_VsmRequest");

        m_requestUav = device.srvHeap().allocate();
        D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
        uav.Format             = DXGI_FORMAT_R32_TYPELESS;
        uav.ViewDimension      = D3D12_UAV_DIMENSION_BUFFER;
        uav.Buffer.Flags       = D3D12_BUFFER_UAV_FLAG_RAW;
        uav.Buffer.NumElements = static_cast<u32>(requestBytes / 4u);
        device.device()->CreateUnorderedAccessView(m_requestBuf.Get(), nullptr, &uav, m_requestUav.cpu);

        // Separate atomic page-counter buffer (u1).
        D3D12_RESOURCE_DESC crd{};
        crd.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
        crd.Width            = 16ull;
        crd.Height           = 1;
        crd.DepthOrArraySize = 1;
        crd.MipLevels        = 1;
        crd.SampleDesc.Count = 1;
        crd.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        crd.Flags            = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        rhi::checkHr(device.device()->CreateCommittedResource(
            &hp, D3D12_HEAP_FLAG_NONE, &crd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&m_counter)),
            "CreateCommittedResource VsmCounter");
        m_counter->SetName(L"Acheron_VsmCounter");
        m_requestCounterUav = device.srvHeap().allocate();
        D3D12_UNORDERED_ACCESS_VIEW_DESC cuav{};
        cuav.Format             = DXGI_FORMAT_R32_TYPELESS;
        cuav.ViewDimension      = D3D12_UAV_DIMENSION_BUFFER;
        cuav.Buffer.Flags       = D3D12_BUFFER_UAV_FLAG_RAW;
        cuav.Buffer.NumElements = 4u;
        device.device()->CreateUnorderedAccessView(m_counter.Get(), nullptr, &cuav, m_requestCounterUav.cpu);

        return resourcesReady();
    }

    bool GpuVsmPass::createPSOs(rhi::D3D12Device& device, ID3D12RootSignature* computeRS,
                                ID3D12RootSignature* rasterRS)
    {
        if (!isValid()) return false;

        m_requestPso = rhi::createComputePso(device.device(), computeRS, *m_request, L"Acheron_VsmRequestPso");

        static const D3D12_INPUT_ELEMENT_DESC kPosLayout[] = {
            { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 }
        };
        rhi::GraphicsPsoDesc d{};
        d.rootSignature    = rasterRS;
        d.vs               = *m_vs;
        d.ps               = *m_ps;
        d.inputLayout      = kPosLayout;
        d.topologyType     = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        d.numRenderTargets = 0;
        d.dsvFormat        = DXGI_FORMAT_D32_FLOAT;
        d.depthEnable      = true;
        d.depthWrite       = true;
        d.depthFunc        = D3D12_COMPARISON_FUNC_LESS;
        d.debugName        = L"Acheron_VsmRasterPso";
        m_rasterPso = rhi::createGraphicsPso(device.device(), d);

        return psoReady();
    }
}