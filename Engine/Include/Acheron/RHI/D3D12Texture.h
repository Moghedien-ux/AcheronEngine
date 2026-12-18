#pragma once

#include <Acheron/RHI/D3D12Device.h>
#include <array>
#include <string>
#include <vector>

namespace acheron::rhi
{
    class GpuTexture final : NonCopyable
    {
    public:
        GpuTexture() = default;
        ~GpuTexture();

        GpuTexture(GpuTexture&& other) noexcept;
        GpuTexture& operator=(GpuTexture&& other) noexcept;

        void reset();

        static GpuTexture createRenderTarget(
            D3D12Device& device,
            u32 width, u32 height,
            DXGI_FORMAT format,
            const std::array<f32, 4>& clearColor = { 0.0f, 0.0f, 0.0f, 1.0f },
            bool allowUav = false,
            std::wstring_view debugName = L"RenderTarget");

        static GpuTexture createStorage2D(
            D3D12Device& device,
            u32 width, u32 height,
            DXGI_FORMAT format,
            std::wstring_view debugName = L"Storage2D");

        static GpuTexture createVolume3D(
            D3D12Device& device,
            u32 width, u32 height, u32 depth,
            DXGI_FORMAT format,
            bool allowUav = true,
            std::wstring_view debugName = L"Volume3D");

        static GpuTexture createDepthStencil(
            D3D12Device& device,
            u32 width, u32 height,
            DXGI_FORMAT resourceFormat = DXGI_FORMAT_R32_TYPELESS,
            DXGI_FORMAT dsvFormat = DXGI_FORMAT_D32_FLOAT,
            DXGI_FORMAT srvFormat = DXGI_FORMAT_R32_FLOAT,
            std::wstring_view debugName = L"DepthStencil");

        static GpuTexture createTexture2D(
            D3D12Device& device,
            u32 width, u32 height,
            const u8* rgba8Pixels,
            bool srgb,
            bool generateMips,
            std::wstring_view debugName = L"Texture2D");

        static Result<GpuTexture> loadFromFileWIC(
            D3D12Device& device,
            const std::string& filePath,
            bool srgb);

        static Result<GpuTexture> loadFromMemoryWIC(
            D3D12Device& device,
            const u8* imageBytes,
            usize byteCount,
            bool srgb,
            std::wstring_view debugName = L"EmbeddedTex");

        static Result<std::vector<u8>> decodeMemoryWIC(
            const u8* imageBytes,
            usize byteCount,
            u32& outWidth,
            u32& outHeight);

        static Result<std::vector<u8>> decodeFileWIC(
            const std::string& filePath,
            u32& outWidth,
            u32& outHeight);

        [[nodiscard]] ID3D12Resource* native() const noexcept { return m_resource.Get(); }
        [[nodiscard]] D3D12_RESOURCE_STATES& state() noexcept { return m_state; }
        [[nodiscard]] D3D12_RESOURCE_STATES state() const noexcept { return m_state; }
        [[nodiscard]] Extent2u extent() const noexcept { return m_extent; }
        [[nodiscard]] DXGI_FORMAT format() const noexcept { return m_format; }
        [[nodiscard]] u16 mipLevels() const noexcept { return m_mipLevels; }

        [[nodiscard]] const DescriptorHandle& rtv() const noexcept { return m_rtv; }
        [[nodiscard]] const DescriptorHandle& dsv() const noexcept { return m_dsv; }
        [[nodiscard]] const DescriptorHandle& srv() const noexcept { return m_srv; }
        [[nodiscard]] const DescriptorHandle& uav() const noexcept { return m_uav; }
        [[nodiscard]] u32 bindlessIndex() const noexcept { return m_bindlessIndex; }
        [[nodiscard]] bool isValid() const noexcept { return m_resource != nullptr; }

    private:
        D3D12Device* m_device{ nullptr };
        ComPtr<ID3D12Resource> m_resource;
        D3D12_RESOURCE_STATES m_state{ D3D12_RESOURCE_STATE_COMMON };
        Extent2u m_extent{};
        DXGI_FORMAT m_format{ DXGI_FORMAT_UNKNOWN };
        u16 m_mipLevels{ 1 };

        DescriptorHandle m_rtv{};
        DescriptorHandle m_dsv{};
        DescriptorHandle m_srv{};
        DescriptorHandle m_uav{};
        u32 m_bindlessIndex{ kInvalidIndex };
    };

    // Readback an R8G8B8A8_UNORM GPU texture (e.g., SwapChain backbuffer) to a 24-bit BMP on disk
    bool saveTextureToBmp(
        D3D12Device& device,
        ID3D12Resource* resource,
        D3D12_RESOURCE_STATES currentState,
        u32 width, u32 height,
        const std::string& outBmpPath);
}
