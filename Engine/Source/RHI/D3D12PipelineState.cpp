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
        pso.BlendState.IndependentBlendEnable = desc.oitDualBlend ? TRUE : FALSE;
        if (desc.oitDualBlend)
        {
            for (auto& rt : pso.BlendState.RenderTarget)
            {
                rt.BlendEnable           = FALSE;
                rt.LogicOpEnable         = FALSE;
                rt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
            }
            // RT0: WBOIT Premultiplied Accumulation (ONE, ONE)
            auto& rt0 = pso.BlendState.RenderTarget[0];
            rt0.BlendEnable           = TRUE;
            rt0.SrcBlend              = D3D12_BLEND_ONE;
            rt0.DestBlend             = D3D12_BLEND_ONE;
            rt0.BlendOp               = D3D12_BLEND_OP_ADD;
            rt0.SrcBlendAlpha         = D3D12_BLEND_ONE;
            rt0.DestBlendAlpha        = D3D12_BLEND_ONE;
            rt0.BlendOpAlpha          = D3D12_BLEND_OP_ADD;
            rt0.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
            // RT1: WBOIT Revealage Product (ZERO, INV_SRC_COLOR)
            auto& rt1 = pso.BlendState.RenderTarget[1];
            rt1.BlendEnable           = TRUE;
            rt1.SrcBlend              = D3D12_BLEND_ZERO;
            rt1.DestBlend             = D3D12_BLEND_INV_SRC_COLOR;
            rt1.BlendOp               = D3D12_BLEND_OP_ADD;
            rt1.SrcBlendAlpha         = D3D12_BLEND_ZERO;
            rt1.DestBlendAlpha        = D3D12_BLEND_INV_SRC_ALPHA;
            rt1.BlendOpAlpha          = D3D12_BLEND_OP_ADD;
            rt1.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_RED;
        }
        else
        {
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

    namespace
    {
        template<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE Type, typename T>
        struct alignas(void*) PsoSubobject
        {
            D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type{ Type };
            T data{};
        };

        struct MeshStreamBase
        {
            PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE, ID3D12RootSignature*> rootSig{};
            PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS, D3D12_SHADER_BYTECODE> ms{};
            PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS, D3D12_SHADER_BYTECODE> ps{};
            PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND, D3D12_BLEND_DESC> blend{};
            PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK, UINT> sampleMask{};
            PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER, D3D12_RASTERIZER_DESC> rasterizer{};
            PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL, D3D12_DEPTH_STENCIL_DESC> depthStencil{};
            PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS, D3D12_RT_FORMAT_ARRAY> rtFormats{};
            PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT, DXGI_FORMAT> dsvFormat{};
            PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC, DXGI_SAMPLE_DESC> sampleDesc{};
        };

        struct MeshStreamWithAS
        {
            PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE, ID3D12RootSignature*> rootSig{};
            PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS, D3D12_SHADER_BYTECODE> as{};
            PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS, D3D12_SHADER_BYTECODE> ms{};
            PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS, D3D12_SHADER_BYTECODE> ps{};
            PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND, D3D12_BLEND_DESC> blend{};
            PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK, UINT> sampleMask{};
            PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER, D3D12_RASTERIZER_DESC> rasterizer{};
            PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL, D3D12_DEPTH_STENCIL_DESC> depthStencil{};
            PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS, D3D12_RT_FORMAT_ARRAY> rtFormats{};
            PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT, DXGI_FORMAT> dsvFormat{};
            PsoSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC, DXGI_SAMPLE_DESC> sampleDesc{};
        };

        template<typename StreamT>
        void populateCommonMeshStream(StreamT& s, const MeshPsoDesc& desc)
        {
            s.rootSig.data = desc.rootSignature;
            s.ms.data      = desc.ms.view();
            s.ps.data      = desc.ps.view();

            D3D12_BLEND_DESC blend{};
            blend.AlphaToCoverageEnable  = FALSE;
            blend.IndependentBlendEnable = FALSE;
            for (auto& rt : blend.RenderTarget)
            {
                rt.BlendEnable           = desc.alphaBlend ? TRUE : FALSE;
                rt.LogicOpEnable         = FALSE;
                rt.SrcBlend              = D3D12_BLEND_SRC_ALPHA;
                rt.DestBlend             = D3D12_BLEND_INV_SRC_ALPHA;
                rt.BlendOp               = D3D12_BLEND_OP_ADD;
                rt.SrcBlendAlpha         = D3D12_BLEND_ONE;
                rt.DestBlendAlpha        = D3D12_BLEND_INV_SRC_ALPHA;
                rt.BlendOpAlpha          = D3D12_BLEND_OP_ADD;
                rt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
            }
            s.blend.data      = blend;
            s.sampleMask.data = UINT_MAX;

            D3D12_RASTERIZER_DESC rast{};
            rast.FillMode              = desc.fillMode;
            rast.CullMode              = desc.cullMode;
            rast.FrontCounterClockwise = desc.frontCounterClockwise ? TRUE : FALSE;
            rast.DepthClipEnable       = TRUE;
            rast.ConservativeRaster    = D3D12_CONSERVATIVE_RASTERIZATION_MODE_OFF;
            s.rasterizer.data = rast;

            D3D12_DEPTH_STENCIL_DESC ds{};
            ds.DepthEnable    = desc.depthEnable ? TRUE : FALSE;
            ds.DepthWriteMask = desc.depthWrite ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
            ds.DepthFunc      = desc.depthFunc;
            ds.StencilEnable  = FALSE;
            s.depthStencil.data = ds;

            D3D12_RT_FORMAT_ARRAY rts{};
            rts.NumRenderTargets = (std::min)(desc.numRenderTargets, 8u);
            for (u32 i = 0; i < rts.NumRenderTargets; ++i) rts.RTFormats[i] = desc.rtvFormats[i];
            s.rtFormats.data = rts;

            s.dsvFormat.data         = desc.dsvFormat;
            s.sampleDesc.data.Count  = 1;
            s.sampleDesc.data.Quality = 0;
        }
    }

    ComPtr<ID3D12PipelineState> createMeshPso(ID3D12Device2* device2, const MeshPsoDesc& desc)
    {
        if (!device2 || !desc.rootSignature || !desc.ms.isValid() || !desc.ps.isValid())
        {
            throw EngineException("createMeshPso: invalid device2, rootSignature, ms, or ps");
        }

        ComPtr<ID3D12PipelineState> out;
        if (desc.as.isValid())
        {
            MeshStreamWithAS stream{};
            populateCommonMeshStream(stream, desc);
            stream.as.data = desc.as.view();
            D3D12_PIPELINE_STATE_STREAM_DESC sd{ sizeof(stream), &stream };
            checkHr(device2->CreatePipelineState(&sd, IID_PPV_ARGS(&out)), "CreatePipelineState(MeshWithAS)");
        }
        else
        {
            MeshStreamBase stream{};
            populateCommonMeshStream(stream, desc);
            D3D12_PIPELINE_STATE_STREAM_DESC sd{ sizeof(stream), &stream };
            checkHr(device2->CreatePipelineState(&sd, IID_PPV_ARGS(&out)), "CreatePipelineState(MeshNoAS)");
        }
        setDebugName(out.Get(), desc.debugName);
        return out;
    }
}
