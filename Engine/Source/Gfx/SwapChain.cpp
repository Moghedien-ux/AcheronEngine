#include <Acheron/Gfx/SwapChain.h>
#include <Acheron/Gfx/GfxDevice.h>
#include <algorithm>

namespace acheron::gfx
{
    namespace
    {
        // Does the monitor the window mostly sits on currently run in HDR mode?
        bool queryHdrOutput(IDXGIFactory6* factory, IDXGIAdapter4* adapter, HWND hwnd)
        {
            RECT wr{};
            GetWindowRect(hwnd, &wr);
            ComPtr<IDXGIOutput> best;
            LONG bestArea = -1;
            (void)factory;
            for (UINT i = 0;; ++i)
            {
                ComPtr<IDXGIOutput> out;
                if (adapter->EnumOutputs(i, &out) == DXGI_ERROR_NOT_FOUND) break;
                DXGI_OUTPUT_DESC od{};
                out->GetDesc(&od);
                const RECT& r = od.DesktopCoordinates;
                const LONG w = (std::max)(0L, (std::min)(wr.right, r.right) - (std::max)(wr.left, r.left));
                const LONG h = (std::max)(0L, (std::min)(wr.bottom, r.bottom) - (std::max)(wr.top, r.top));
                if (w * h > bestArea) { bestArea = w * h; best = out; }
            }
            if (!best) return false;
            ComPtr<IDXGIOutput6> out6;
            if (FAILED(best.As(&out6))) return false;
            DXGI_OUTPUT_DESC1 d1{};
            if (FAILED(out6->GetDesc1(&d1))) return false;
            return d1.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
        }
    }

    SwapChain::SwapChain(GfxDevice& device, const SwapChainDesc& desc)
        : m_device(device), m_desc(desc)
    {
        m_desc.width       = (std::max)(desc.width, 1u);
        m_desc.height      = (std::max)(desc.height, 1u);
        m_desc.bufferCount = std::clamp(desc.bufferCount, 2u, 4u);
        m_tearing          = device.caps().tearing;
        m_hdrDisplay       = queryHdrOutput(device.factory(), device.adapter(), desc.window);
        m_colorSpace       = m_hdrDisplay ? desc.preferredColorSpace : OutputColorSpace::SdrSrgb;

        DXGI_SWAP_CHAIN_DESC1 sd{};
        sd.Width       = m_desc.width;
        sd.Height      = m_desc.height;
        sd.Format      = bufferFormat();
        sd.SampleDesc  = { 1, 0 };
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.BufferCount = m_desc.bufferCount;
        sd.Scaling     = DXGI_SCALING_STRETCH;
        sd.SwapEffect  = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        sd.AlphaMode   = DXGI_ALPHA_MODE_IGNORE;
        sd.Flags       = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT |
                         (m_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);

        ComPtr<IDXGISwapChain1> sc1;
        checkHr(device.factory()->CreateSwapChainForHwnd(device.graphicsQueue().native(), desc.window, &sd, nullptr, nullptr, &sc1),
            "CreateSwapChainForHwnd");
        device.factory()->MakeWindowAssociation(desc.window, DXGI_MWA_NO_ALT_ENTER);
        checkHr(sc1.As(&m_swapChain), "IDXGISwapChain4");

        m_desc.maxFrameLatency = std::clamp(desc.maxFrameLatency, 1u, 16u);
        checkHr(m_swapChain->SetMaximumFrameLatency(m_desc.maxFrameLatency), "SetMaximumFrameLatency");
        m_frameLatencyWaitable = m_swapChain->GetFrameLatencyWaitableObject();

        updateColorSpace();
        updateRefreshRate();
        createBackBufferHandles();

        GFX_LOG_INFO("SwapChain {}x{} x{} buffers, {}, tearing {}, HDR display {}.", m_desc.width, m_desc.height,
            m_desc.bufferCount,
            m_colorSpace == OutputColorSpace::Hdr10 ? "HDR10 (PQ)" : (m_colorSpace == OutputColorSpace::ScRgb ? "scRGB" : "SDR sRGB"),
            m_tearing ? "yes" : "no", m_hdrDisplay ? "yes" : "no");
    }

    SwapChain::~SwapChain()
    {
        m_device.waitIdle();
        releaseBackBufferHandles();
        if (m_frameLatencyWaitable) CloseHandle(m_frameLatencyWaitable);
    }

    DXGI_FORMAT SwapChain::bufferFormat() const noexcept
    {
        switch (m_colorSpace)
        {
            case OutputColorSpace::Hdr10: return DXGI_FORMAT_R10G10B10A2_UNORM;
            case OutputColorSpace::ScRgb: return DXGI_FORMAT_R16G16B16A16_FLOAT;
            default:                      return DXGI_FORMAT_R8G8B8A8_UNORM;
        }
    }

    void SwapChain::updateColorSpace()
    {
        DXGI_COLOR_SPACE_TYPE cs = DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
        switch (m_colorSpace)
        {
            case OutputColorSpace::Hdr10:
                cs = DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
                m_rtvFormat = DXGI_FORMAT_R10G10B10A2_UNORM;
                break;
            case OutputColorSpace::ScRgb:
                cs = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
                m_rtvFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
                break;
            default:
                // Flip-model buffers cannot be _SRGB, but their RTVs can: free hardware sRGB encode.
                m_rtvFormat = m_desc.srgbRenderTarget ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
                break;
        }
        UINT support = 0;
        if (SUCCEEDED(m_swapChain->CheckColorSpaceSupport(cs, &support)) && (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT))
        {
            m_swapChain->SetColorSpace1(cs);
        }
        if (m_colorSpace == OutputColorSpace::Hdr10) setHdrMetadata(1000.0f, 0.001f, 1000.0f, 400.0f);
    }

    void SwapChain::setHdrMetadata(f32 maxOutputNits, f32 minOutputNits, f32 maxCll, f32 maxFall)
    {
        if (m_colorSpace != OutputColorSpace::Hdr10) return;
        // Rec.2020 primaries and D65 white point, in units of 0.00002.
        DXGI_HDR_METADATA_HDR10 md{};
        md.RedPrimary[0]   = static_cast<UINT16>(0.708f * 50000.0f);
        md.RedPrimary[1]   = static_cast<UINT16>(0.292f * 50000.0f);
        md.GreenPrimary[0] = static_cast<UINT16>(0.170f * 50000.0f);
        md.GreenPrimary[1] = static_cast<UINT16>(0.797f * 50000.0f);
        md.BluePrimary[0]  = static_cast<UINT16>(0.131f * 50000.0f);
        md.BluePrimary[1]  = static_cast<UINT16>(0.046f * 50000.0f);
        md.WhitePoint[0]   = static_cast<UINT16>(0.3127f * 50000.0f);
        md.WhitePoint[1]   = static_cast<UINT16>(0.3290f * 50000.0f);
        md.MaxMasteringLuminance     = static_cast<UINT>(maxOutputNits * 10000.0f);
        md.MinMasteringLuminance     = static_cast<UINT>(minOutputNits * 10000.0f);
        md.MaxContentLightLevel      = static_cast<UINT16>(maxCll);
        md.MaxFrameAverageLightLevel = static_cast<UINT16>(maxFall);
        m_swapChain->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(md), &md);
    }

    void SwapChain::createBackBufferHandles()
    {
        m_backBuffers.clear();
        for (u32 i = 0; i < m_desc.bufferCount; ++i)
        {
            ComPtr<ID3D12Resource> bb;
            checkHr(m_swapChain->GetBuffer(i, IID_PPV_ARGS(&bb)), "SwapChain::GetBuffer");
            setDebugName(bb.Get(), std::format("Acheron_BackBuffer{}", i));

            TextureDesc td{};
            td.width  = m_desc.width;
            td.height = m_desc.height;
            td.format = m_rtvFormat;
            td.usage  = TextureUsage::RenderTarget;
            td.name   = std::format("BackBuffer{}", i);
            m_backBuffers.push_back(m_device.registerExternalTexture(std::move(bb), td, D3D12_RESOURCE_STATE_PRESENT));
        }
    }

    void SwapChain::releaseBackBufferHandles()
    {
        for (TextureHandle h : m_backBuffers) m_device.destroyImmediate(h);
        m_backBuffers.clear();
    }

    TextureHandle SwapChain::currentBackBuffer() const
    {
        return m_backBuffers[m_swapChain->GetCurrentBackBufferIndex()];
    }

    void SwapChain::updateRefreshRate()
    {
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        DEVMODEW mode{};
        mode.dmSize = sizeof(mode);
        if (GetMonitorInfoW(MonitorFromWindow(m_desc.window, MONITOR_DEFAULTTONEAREST), &info) &&
            EnumDisplaySettingsW(info.szDevice, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1)
        {
            m_refreshRate = static_cast<f64>(mode.dmDisplayFrequency);
        }
    }

    void SwapChain::waitForNextFrame()
    {
        if (m_frameLatencyWaitable && !m_waited) WaitForSingleObjectEx(m_frameLatencyWaitable, 1000, TRUE);
        m_waited = true;
    }

    u32 SwapChain::present(u32 syncInterval)
    {
        const UINT interval = m_desc.vsync ? std::clamp(syncInterval, 1u, 4u) : 0;
        const UINT flags    = (!m_desc.vsync && m_tearing) ? DXGI_PRESENT_ALLOW_TEARING : 0;
        checkHr(m_swapChain->Present(interval, flags), "SwapChain::Present");
        m_waited = false;
        UINT id = 0;
        m_swapChain->GetLastPresentCount(&id);
        return id;
    }

    SwapChain::Shown SwapChain::lastShown() const
    {
        DXGI_FRAME_STATISTICS fs{};
        if (FAILED(m_swapChain->GetFrameStatistics(&fs)) || fs.SyncQPCTime.QuadPart == 0) return {};
        // SyncQPCTime belongs to refresh SyncRefreshCount; the picture came up at PresentRefreshCount.
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        const f64 back = static_cast<f64>(fs.SyncRefreshCount - fs.PresentRefreshCount) * static_cast<f64>(f.QuadPart) / m_refreshRate;
        return { fs.PresentCount, fs.SyncQPCTime.QuadPart - static_cast<i64>(back) };
    }

    void SwapChain::resize(u32 width, u32 height)
    {
        width  = (std::max)(width, 1u);
        height = (std::max)(height, 1u);
        if (width == m_desc.width && height == m_desc.height) return;

        m_device.waitIdle();
        releaseBackBufferHandles();
        m_desc.width  = width;
        m_desc.height = height;

        // The window may have moved to another monitor: re-evaluate HDR and the refresh rate.
        updateRefreshRate();
        m_hdrDisplay = queryHdrOutput(m_device.factory(), m_device.adapter(), m_desc.window);
        m_colorSpace = m_hdrDisplay ? m_desc.preferredColorSpace : OutputColorSpace::SdrSrgb;

        const UINT flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT | (m_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0);
        checkHr(m_swapChain->ResizeBuffers(m_desc.bufferCount, width, height, bufferFormat(), flags), "SwapChain::ResizeBuffers");
        updateColorSpace();
        createBackBufferHandles();
    }
}
