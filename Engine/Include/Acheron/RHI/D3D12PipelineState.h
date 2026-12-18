#pragma once

#include <Acheron/RHI/D3D12Common.h>
#include <Acheron/RHI/D3D12ShaderCompiler.h>
#include <span>

namespace acheron::rhi
{
    struct GraphicsPsoDesc
    {
        ID3D12RootSignature* rootSignature{ nullptr };
        ShaderBytecode vs;
        ShaderBytecode ps;
        std::span<const D3D12_INPUT_ELEMENT_DESC> inputLayout;
        D3D12_PRIMITIVE_TOPOLOGY_TYPE topologyType{ D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE };
        D3D12_FILL_MODE fillMode{ D3D12_FILL_MODE_SOLID };
        D3D12_CULL_MODE cullMode{ D3D12_CULL_MODE_BACK };
        bool frontCounterClockwise{ false };
        i32 depthBias{ 0 };
        f32 slopeScaledDepthBias{ 0.0f };
        bool depthEnable{ true };
        bool depthWrite{ true };
        D3D12_COMPARISON_FUNC depthFunc{ D3D12_COMPARISON_FUNC_LESS };
        bool alphaBlend{ false };
        bool additiveBlend{ false };
        bool oitDualBlend{ false };
        bool preserveAlphaWrite{ false };
        u32 numRenderTargets{ 1 };
        DXGI_FORMAT rtvFormats[8]{ DXGI_FORMAT_R16G16B16A16_FLOAT };
        DXGI_FORMAT dsvFormat{ DXGI_FORMAT_D32_FLOAT };
        std::wstring debugName{ L"GraphicsPSO" };
    };

    struct MeshPsoDesc
    {
        ID3D12RootSignature* rootSignature{ nullptr };
        ShaderBytecode as;
        ShaderBytecode ms;
        ShaderBytecode ps;
        D3D12_FILL_MODE fillMode{ D3D12_FILL_MODE_SOLID };
        D3D12_CULL_MODE cullMode{ D3D12_CULL_MODE_BACK };
        bool frontCounterClockwise{ false };
        bool depthEnable{ true };
        bool depthWrite{ true };
        D3D12_COMPARISON_FUNC depthFunc{ D3D12_COMPARISON_FUNC_LESS_EQUAL };
        bool alphaBlend{ false };
        u32 numRenderTargets{ 1 };
        DXGI_FORMAT rtvFormats[8]{ DXGI_FORMAT_R16G16B16A16_FLOAT };
        DXGI_FORMAT dsvFormat{ DXGI_FORMAT_D32_FLOAT };
        std::wstring debugName{ L"MeshPSO" };
    };

    ComPtr<ID3D12RootSignature> createRootSignature(
        ID3D12Device* device,
        const D3D12_VERSIONED_ROOT_SIGNATURE_DESC& desc,
        std::wstring_view debugName = L"RootSignature");

    ComPtr<ID3D12PipelineState> createGraphicsPso(
        ID3D12Device* device,
        const GraphicsPsoDesc& desc);

    ComPtr<ID3D12PipelineState> createComputePso(
        ID3D12Device* device,
        ID3D12RootSignature* rootSignature,
        const ShaderBytecode& cs,
        std::wstring_view debugName = L"ComputePSO");

    ComPtr<ID3D12PipelineState> createMeshPso(
        ID3D12Device2* device2,
        const MeshPsoDesc& desc);
}
