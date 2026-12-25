#pragma once

#include <Acheron/Gfx/GfxTypes.h>
#include <vector>

namespace acheron::gfx
{
    class GfxDevice;

    enum class OutputColorSpace : u8
    {
        SdrSrgb = 0,  // R8G8B8A8, sRGB-encoded via an _SRGB render target view
        Hdr10,        // R10G10B10A2, ST.2084 (PQ) / Rec.2020 — write PQ-encoded values
        ScRgb,        // R16G16B16A16_FLOAT, linear Rec.709, 1.0 = 80 nits
    };

    struct SwapChainDesc
    {
        HWND window{ nullptr };
        u32 width{ 1280 };
        u32 height{ 720 };
        u32 bufferCount{ 3 };
        bool vsync{ true };
        OutputColorSpace preferredColorSpace{ OutputColorSpace::SdrSrgb };
        u32 maxFrameLatency{ 2 };  // lower = less input latency
        bool srgbRenderTarget{ true };  // false: SDR RTV is UNORM (shaders write display-encoded values, e.g. UI)
    };

    // ---------------------------------------------------------------------------------
    // SwapChain — flip-model swap chain with:
    //   * frame-latency waitable object (CPU never runs more than N frames ahead of display)
    //   * tearing / VRR support when vsync is off
    //   * HDR10 and scRGB output when the monitor supports it (falls back to SDR)
    // Back buffers are exposed as regular TextureHandles for the render graph.
    // ---------------------------------------------------------------------------------
    class SwapChain : NonCopyable
    {
    public:
        SwapChain(GfxDevice& device, const SwapChainDesc& desc);
        ~SwapChain();

        // Blocks until DXGI is ready to accept a new frame (call before device.beginFrame()).
        // A second call before present() returns at once.
        void waitForNextFrame();
        // syncInterval: refreshes this picture stays, with vsync. Returns the number of the present, for lastShown().
        u32 present(u32 syncInterval = 1);
        void resize(u32 width, u32 height);

        void setVSync(bool enabled) noexcept { m_desc.vsync = enabled; }
        [[nodiscard]] bool vsync() const noexcept { return m_desc.vsync; }

        // T15.6: the newest picture that reached the display, and when (performance counter; 0 = DXGI does not say).
        struct Shown { u32 presentId{ 0 }; i64 time{ 0 }; };
        [[nodiscard]] Shown lastShown() const;
        [[nodiscard]] f64 refreshRate() const noexcept { return m_refreshRate; }  // of the monitor the window is on

        [[nodiscard]] TextureHandle currentBackBuffer() const;
        [[nodiscard]] DXGI_FORMAT renderTargetFormat() const noexcept { return m_rtvFormat; }
        [[nodiscard]] OutputColorSpace colorSpace() const noexcept { return m_colorSpace; }
        [[nodiscard]] bool isHdrDisplay() const noexcept { return m_hdrDisplay; }
        [[nodiscard]] Extent2u extent() const noexcept { return { m_desc.width, m_desc.height }; }

        // Mastering metadata for HDR10 (luminance in nits).
        void setHdrMetadata(f32 maxOutputNits, f32 minOutputNits, f32 maxContentLightLevel, f32 maxFrameAverageLightLevel);

    private:
        void createBackBufferHandles();
        void releaseBackBufferHandles();
        void updateColorSpace();
        void updateRefreshRate();
        [[nodiscard]] DXGI_FORMAT bufferFormat() const noexcept;

        GfxDevice& m_device;
        SwapChainDesc m_desc;
        ComPtr<IDXGISwapChain4> m_swapChain;
        HANDLE m_frameLatencyWaitable{ nullptr };
        std::vector<TextureHandle> m_backBuffers;
        DXGI_FORMAT m_rtvFormat{ DXGI_FORMAT_R8G8B8A8_UNORM_SRGB };
        OutputColorSpace m_colorSpace{ OutputColorSpace::SdrSrgb };
        bool m_hdrDisplay{ false };
        bool m_tearing{ false };
        bool m_waited{ false };
        f64 m_refreshRate{ 60.0 };
    };
}
