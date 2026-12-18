#pragma once

#include <Acheron/RHI/D3D12Buffer.h>
#include <Acheron/RHI/D3D12DescriptorHeap.h>
#include <Acheron/RHI/D3D12Device.h>
#include <Acheron/RHI/D3D12PipelineState.h>
#include <Acheron/RHI/D3D12ShaderCompiler.h>
#include <Acheron/RHI/D3D12Texture.h>
#include <expected>
#include <string>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — GPU Virtual Shadow Map Pass
    //
    // Owns the real GPU virtual-shadow-map resources and PSOs:
    //   * a light-space page table (StructuredBuffer<uint4>)
    //   * a virtual shadow atlas (depth texture) resident pages are rendered into
    //   * a request compute PSO (writes page requests) and a raster PSO
    // The deferred lighting pass samples the atlas through the page table.
    // ---------------------------------------------------------------------------

    class GpuVsmPass final
    {
    public:
        bool compile(rhi::D3D12ShaderCompiler& compiler);

        bool createResources(rhi::D3D12Device& device, u32 tilesX, u32 tilesY,
                             u32 atlasTilesX, u32 atlasTilesY, u32 pageTexels = 256u);

        // computeRS: b0 CBV + u0 UAV (request). rasterRS: shadow caster RS.
        bool createPSOs(rhi::D3D12Device& device, ID3D12RootSignature* computeRS,
                        ID3D12RootSignature* rasterRS);

        [[nodiscard]] bool isValid() const noexcept
        {
            return m_request.has_value() && m_request->isValid() &&
                   m_vs.has_value() && m_vs->isValid() &&
                   m_ps.has_value() && m_ps->isValid();
        }
        [[nodiscard]] bool resourcesReady() const noexcept { return m_pageTable.isValid() && m_atlas.isValid(); }
        [[nodiscard]] bool psoReady() const noexcept { return m_requestPso != nullptr; }

        [[nodiscard]] D3D12_GPU_VIRTUAL_ADDRESS pageTableGpuAddress() const noexcept { return m_pageTable.gpuAddress(); }
        [[nodiscard]] const rhi::DescriptorHandle& atlasDsv() const noexcept { return m_atlas.dsv(); }
        [[nodiscard]] const rhi::DescriptorHandle& atlasSrv() const noexcept { return m_atlas.srv(); }
        [[nodiscard]] const rhi::DescriptorHandle& requestUav() const noexcept { return m_requestUav; }
        [[nodiscard]] const rhi::DescriptorHandle& requestCounterUav() const noexcept { return m_requestCounterUav; }
        [[nodiscard]] ID3D12PipelineState* requestPso() const noexcept { return m_requestPso.Get(); }
        [[nodiscard]] ID3D12PipelineState* rasterPso() const noexcept { return m_rasterPso.Get(); }
        [[nodiscard]] u32 tileCount() const noexcept { return m_tilesX * m_tilesY; }
        [[nodiscard]] u32 pageTexels() const noexcept { return m_pageTexels; }
        [[nodiscard]] u32 atlasTilesX() const noexcept { return m_atlasTilesX; }
        [[nodiscard]] u32 atlasTilesY() const noexcept { return m_atlasTilesY; }

        rhi::GpuTexture& atlas() noexcept { return m_atlas; }
        rhi::GpuBuffer& pageTable() noexcept { return m_pageTable; }
        ID3D12Resource* requestBuffer() const noexcept { return m_requestBuf.Get(); }
        ID3D12Resource* requestCounterBuffer() const noexcept { return m_counter.Get(); }

        void clear() noexcept
        {
            m_atlas = rhi::GpuTexture{};
            m_requestBuf.Reset();
            m_requestUav = rhi::DescriptorHandle{};
            m_requestCounterUav = rhi::DescriptorHandle{};
            m_counter.Reset();
            m_requestPso.Reset();
            m_rasterPso.Reset();
        }

    private:
        std::expected<rhi::ShaderBytecode, std::string> m_request;
        std::expected<rhi::ShaderBytecode, std::string> m_vs;
        std::expected<rhi::ShaderBytecode, std::string> m_ps;
        rhi::GpuBuffer m_pageTable;
        rhi::GpuTexture m_atlas;
        rhi::ComPtr<ID3D12Resource> m_requestBuf;
        rhi::ComPtr<ID3D12Resource> m_counter;
        rhi::DescriptorHandle m_requestUav;
        rhi::DescriptorHandle m_requestCounterUav;
        rhi::ComPtr<ID3D12PipelineState> m_requestPso;
        rhi::ComPtr<ID3D12PipelineState> m_rasterPso;
        u32 m_tilesX{ 0 };
        u32 m_tilesY{ 0 };
        u32 m_atlasTilesX{ 0 };
        u32 m_atlasTilesY{ 0 };
        u32 m_pageTexels{ 256 };
    };
}