#include <Acheron/RHI/D3D12PipelineState.h>

namespace acheron::rhi
{
    ComPtr<ID3D12RootSignature> createRootSignature(
        ID3D12Device* device,
        const D3D12_VERSIONED_ROOT_SIGNATURE_DESC& desc,
        std::wstring_view debugName)
    {
        ComPtr<ID3DBlob> serialized;
        ComPtr<ID3DBlob> errorBlob;
        const HRESULT hr = D3D12SerializeVersionedRootSignature(&desc, &serialized, &errorBlob);
        if (FAILED(hr))
        {
            std::string errMsg = hrToString(hr);
            if (errorBlob)
            {
                errMsg += " | ";
                errMsg.append(static_cast<const char*>(errorBlob->GetBufferPointer()), errorBlob->GetBufferSize());
            }
            ACH_LOG_CRIT("D3D12", "RootSignature serialization failed: {}", errMsg);
            throw EngineException(errMsg);
        }

        ComPtr<ID3D12RootSignature> rs;
        checkHr(device->CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
            IID_PPV_ARGS(&rs)), "CreateRootSignature");
        setDebugName(rs.Get(), debugName);
        return rs;
    }

    ComPtr<ID3D12PipelineState> createGraphicsPso(ID3D12Device* device, const GraphicsPsoDesc& desc)
    {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
        pso.pRootSignature = desc.rootSignature;
        pso.VS             = desc.vs.view();
        pso.PS             = desc.ps.view();

        pso.InputLayout.pInputElementDescs = desc.inputLayout.empty() ? nullptr : desc.inputLayout.data();
        pso.InputLayout.NumElements        = static_cast<UINT>(desc.inputLayout.size());

        pso.RasterizerState.FillMode              = desc.fillMode;
        pso.RasterizerState.CullMode              = desc.cullMode;
        pso.RasterizerState.FrontCounterClockwise = desc.frontCounterClockwise ? TRUE : FALSE;
        pso.RasterizerState.DepthBias             = desc.depthBias;
        pso.RasterizerState.DepthBiasClamp        = 0.0f;
        pso.RasterizerState.SlopeScaledDepthBias  = desc.slopeScaledDepthBias;
        pso.RasterizerState.DepthClipEnable       = TRUE;
        pso.RasterizerState.MultisampleEnable     = FALSE;
        pso.RasterizerState.AntialiasedLineEnable = FALSE;
        pso.RasterizerState.ForcedSampleCount     = 0;
        pso.RasterizerState.ConservativeRaster    = D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF;

        pso.BlendState.AlphaToCoverageEnable  = FALSE;
        pso.BlendState.IndependentBlendEnable = FALSE;
        for (auto& rt : pso.BlendState.RenderTarget)
        {
            rt.BlendEnable           = (desc.alphaBlend || desc.additiveBlend) ? TRUE : FALSE;
            rt.LogicOpEnable         = FALSE;
            rt.SrcBlend              = D3D12_BLEND_SRC_ALPHA;
            rt.DestBlend             = desc.additiveBlend ? D3D12_BLEND_ONE : D3D12_BLEND_INV_SRC_ALPHA;
            rt.BlendOp               = D3D12_BLEND_OP_ADD;
            rt.SrcBlendAlpha         = D3D12_BLEND_ONE;
            rt.DestBlendAlpha        = desc.additiveBlend ? D3D12_BLEND_ONE : D3D12_BLEND_INV_SRC_ALPHA;
            rt.BlendOpAlpha          = D3D12_BLEND_OP_ADD;
            rt.RenderTargetWriteMask = desc.preserveAlphaWrite
                ? (D3D12_COLOR_WRITE_ENABLE_RED | D3D12_COLOR_WRITE_ENABLE_GREEN | D3D12_COLOR_WRITE_ENABLE_BLUE)
                : D3D12_COLOR_WRITE_ENABLE_ALL;
        }

        pso.DepthStencilState.DepthEnable    = desc.depthEnable ? TRUE : FALSE;
        pso.DepthStencilState.DepthWriteMask = desc.depthWrite ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
        pso.DepthStencilState.DepthFunc      = desc.depthFunc;
        pso.DepthStencilState.StencilEnable  = FALSE;

        pso.SampleMask            = UINT_MAX;
        pso.PrimitiveTopologyType = desc.topologyType;
        pso.NumRenderTargets      = desc.numRenderTargets;
        for (u32 i = 0; i < desc.numRenderTargets && i < 8; ++i)
        {
            pso.RTVFormats[i] = desc.rtvFormats[i];
        }
        pso.DSVFormat          = desc.dsvFormat;
        pso.SampleDesc.Count   = 1;
        pso.SampleDesc.Quality = 0;

        ComPtr<ID3D12PipelineState> out;
        checkHr(device->CreateGraphicsPipelineState(&pso, IID_PPV_ARGS(&out)), "CreateGraphicsPipelineState");
        setDebugName(out.Get(), desc.debugName);
        return out;
    }

    ComPtr<ID3D12PipelineState> createComputePso(
        ID3D12Device* device,
        ID3D12RootSignature* rootSignature,
        const ShaderBytecode& cs,
        std::wstring_view debugName)
    {
        D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = rootSignature;
        desc.CS             = cs.view();

        ComPtr<ID3D12PipelineState> out;
        checkHr(device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&out)), "CreateComputePipelineState");
        setDebugName(out.Get(), debugName);
        return out;
    }
}
