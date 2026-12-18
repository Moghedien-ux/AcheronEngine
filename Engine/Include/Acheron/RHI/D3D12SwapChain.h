#pragma once

#include <Acheron/RHI/D3D12Device.h>
#include <array>

namespace acheron::rhi
{
    class D3D12SwapChain final : NonCopyable
    {
    public:
        static constexpr DXGI_FORMAT kBackBufferFormat      = DXGI_FORMAT_R8G8B8A8_UNORM;
        static constexpr DXGI_FORMAT kHdr10BackBufferFormat = DXGI_FORMAT_R10G10B10A2_UNORM;

        D3D12SwapChain(D3D12Device& device, HWND hwnd, u32 width, u32 height,
                       bool vsync = true, bool preferHdr10 = false);
        ~D3D12SwapChain();

        void resize(u32 width, u32 height);
        void present();

        void setVSync(bool enabled) noexcept { m_vsync = enabled; }
        [[nodiscard]] bool isVSync() const noexcept { return m_vsync; }

        [[nodiscard]] DXGI_FORMAT format() const noexcept { return m_format; }
        [[nodiscard]] bool isHdr10Active() const noexcept { return m_hdr10Active; }
        [[nodiscard]] bool supportsHdrDisplay() const noexcept { return m_hdrDisplaySupported; }
        [[nodiscard]] f32 hdrPeakNits() const noexcept { return m_hdrPeakNits; }

        [[nodiscard]] u32 currentBackBufferIndex() const noexcept { return m_swapChain->GetCurrentBackBufferIndex(); }
        [[nodiscard]] ID3D12Resource* currentBackBuffer() const noexcept { return m_backBuffers[currentBackBufferIndex()].Get(); }
        [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE currentRtv() const noexcept { return m_rtvs[currentBackBufferIndex()].cpu; }
        [[nodiscard]] D3D12_RESOURCE_STATES& currentState() noexcept { return m_states[currentBackBufferIndex()]; }
        [[nodiscard]] Extent2u extent() const noexcept { return m_extent; }

    private:
        void acquireBackBuffers();
        void releaseBackBuffers();

        D3D12Device& m_device;
        ComPtr<IDXGISwapChain4> m_swapChain;
        std::array<ComPtr<ID3D12Resource>, kFramesInFlight> m_backBuffers{};
        std::array<DescriptorHandle, kFramesInFlight> m_rtvs{};
        std::array<D3D12_RESOURCE_STATES, kFramesInFlight> m_states{};
        Extent2u m_extent{};
        DXGI_FORMAT m_format{ kBackBufferFormat };
        bool m_vsync{ true };
        bool m_tearingSupported{ false };
        bool m_hdrDisplaySupported{ false };
        bool m_hdr10Active{ false };
        f32  m_hdrPeakNits{ 1000.0f };
    };
}
