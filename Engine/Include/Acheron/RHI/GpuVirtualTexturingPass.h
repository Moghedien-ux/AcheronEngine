#pragma once

#include <Acheron/RHI/D3D12Buffer.h>
#include <Acheron/RHI/D3D12DescriptorHeap.h>
#include <Acheron/RHI/D3D12Device.h>
#include <Acheron/RHI/D3D12ShaderCompiler.h>
#include <Acheron/RHI/D3D12Texture.h>
#include <expected>
#include <string>

namespace acheron
{
    // ---------------------------------------------------------------------------
    // Acheron 12.0 — GPU Virtual Texturing Pass
    //
    // Owns the real GPU virtual-texture resources used by the G-Buffer pass:
    //   * a page table (StructuredBuffer<uint4>: tileX, tileY, atlasPage, valid)
    //   * a page atlas (Texture2D) that resident tiles are cached into
    //   * a feedback buffer (RWByteAddressBuffer UAV) the G-Buffer PS appends
    //     missing tile ids to for the streaming system to fault in.
    // The sampling itself happens inside GBufferPass.hlsl; this class owns the
    // resources and the per-frame feedback clear.
    // ---------------------------------------------------------------------------

    class GpuVirtualTexturingPass final
    {
    public:
        // Compile the standalone VT sampling shader (validated by self-tests).
        bool compile(rhi::D3D12ShaderCompiler& compiler);

        // Create the page table, atlas and feedback buffer. tilesX*tilesY is the
        // virtual tile grid; atlasTilesX/Y is the resident atlas page grid.
        // When totalFeedbackSlots > 0, sizes the lock-free feedback buffer for the full mip pyramid.
        bool createResources(rhi::D3D12Device& device, u32 tilesX, u32 tilesY,
                             u32 atlasTilesX, u32 atlasTilesY, u32 totalFeedbackSlots = 0u);

        // Upload a CPU page-table mirror (tileCount*4 u32) to the GPU buffer.
        void uploadPageTable(rhi::D3D12Device& device, const std::vector<u32>& cpuTable);

        [[nodiscard]] bool isValid() const noexcept
        {
            return m_ps.has_value() && m_ps->isValid() && m_pageTable.isValid() && m_atlas.isValid();
        }
        [[nodiscard]] bool resourcesReady() const noexcept { return m_pageTable.isValid() && m_atlas.isValid(); }

        // Bindings for the G-Buffer root signature.
        [[nodiscard]] D3D12_GPU_VIRTUAL_ADDRESS pageTableGpuAddress() const noexcept { return m_pageTable.gpuAddress(); }
        [[nodiscard]] const rhi::DescriptorHandle& atlasSrv() const noexcept { return m_atlas.srv(); }
        [[nodiscard]] const rhi::DescriptorHandle& atlasUav() const noexcept { return m_atlas.uav(); }
        [[nodiscard]] const rhi::DescriptorHandle& feedbackUav() const noexcept { return m_feedbackUav; }
        [[nodiscard]] u32 tileCount() const noexcept { return m_tilesX * m_tilesY; }

        rhi::GpuTexture& atlas() noexcept { return m_atlas; }
        rhi::GpuBuffer& pageTable() noexcept { return m_pageTable; }
        ID3D12Resource* feedbackBuffer() const noexcept { return m_feedback.Get(); }
        [[nodiscard]] u64 feedbackBytes() const noexcept { return m_feedbackBytes; }
        [[nodiscard]] u32 tileTexels() const noexcept { return kTileTexels; }

        void clear() noexcept
        {
            m_atlas = rhi::GpuTexture{};
            m_feedback.Reset();
            m_feedbackUav = rhi::DescriptorHandle{};
        }

    private:
        static constexpr u32 kTileTexels = 128u;
        std::expected<rhi::ShaderBytecode, std::string> m_ps;
        rhi::GpuBuffer m_pageTable;
        rhi::GpuTexture m_atlas;
        rhi::ComPtr<ID3D12Resource> m_feedback;
        rhi::DescriptorHandle m_feedbackUav;
        u64 m_feedbackBytes{ 0 };
        u32 m_tilesX{ 0 };
        u32 m_tilesY{ 0 };
    };
}