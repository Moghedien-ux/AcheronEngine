#include <Acheron/RHI/D3D12SwapChain.h>
#include <algorithm>

namespace acheron::rhi
{
    D3D12SwapChain::D3D12SwapChain(
        D3D12Device& device,
        HWND hwnd,
        u32 width,
        u32 height,
        bool vsync,
        bool preferHdr10)
        : m_device(device)
        , m_extent{ (std::max)(width, 1u), (std::max)(height, 1u) }
        , m_vsync(vsync)
        , m_tearingSupported(device.adapterInfo().supportsTearing)
    {
        m_format = preferHdr10 ? kHdr10BackBufferFormat : kBackBufferFormat;

        DXGI_SWAP_CHAIN_DESC1 scDesc{};
        scDesc.Width              = m_extent.width;
        scDesc.Height             = m_extent.height;
        scDesc.Format             = m_format;
        scDesc.Stereo             = FALSE;
        scDesc.SampleDesc.Count   = 1;
        scDesc.SampleDesc.Quality = 0;
        scDesc.BufferUsage        = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        scDesc.BufferCount        = kFramesInFlight;
        scDesc.Scaling            = DXGI_SCALING_STRETCH;
        scDesc.SwapEffect         = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        scDesc.AlphaMode          = DXGI_ALPHA_MODE_UNSPECIFIED;
        scDesc.Flags              = m_tearingSupported ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;

        ComPtr<IDXGISwapChain1> sc1;
        HRESULT scHr = m_device.factory()->CreateSwapChainForHwnd(
            m_device.graphicsQueue(),
            hwnd,
            &scDesc,
            nullptr,
            nullptr,
            &sc1);
        if (FAILED(scHr) && m_format != kBackBufferFormat)
        {
            ACH_LOG_WARN("D3D12", "HDR10 R10G10B10A2 SwapChain creation failed; falling back to RGBA8 SDR.");
            m_format      = kBackBufferFormat;
            scDesc.Format = m_format;
            scHr = m_device.factory()->CreateSwapChainForHwnd(
                m_device.graphicsQueue(),
                hwnd,
                &scDesc,
                nullptr,
                nullptr,
                &sc1);
        }
        checkHr(scHr, "CreateSwapChainForHwnd");

        // Disable DXGI Alt+Enter interception; Window handles borderless fullscreen cleanly
        m_device.factory()->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);

        checkHr(sc1.As(&m_swapChain), "QueryInterface IDXGISwapChain4");

        // Query attached monitor HDR10 (ST.2084 / Rec.2020) capability & peak luminance
        {
            ComPtr<IDXGIOutput> output;
            if (SUCCEEDED(m_swapChain->GetContainingOutput(&output)))
            {
                ComPtr<IDXGIOutput6> output6;
                if (SUCCEEDED(output.As(&output6)))
                {
                    DXGI_OUTPUT_DESC1 od{};
                    if (SUCCEEDED(output6->GetDesc1(&od)))
                    {
                        m_hdrDisplaySupported = (od.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020);
                        if (od.MaxLuminance > 100.0f)
                        {
                            m_hdrPeakNits = std::clamp(od.MaxLuminance, 400.0f, 4000.0f);
                        }
                    }
                }
            }
        }

        if (preferHdr10 && m_format == kHdr10BackBufferFormat)
        {
            UINT csSupport = 0;
            if (SUCCEEDED(m_swapChain->CheckColorSpaceSupport(DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020, &csSupport)) &&
                (csSupport & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) != 0)
            {
                if (SUCCEEDED(m_swapChain->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020)))
                {
                    DXGI_HDR_METADATA_HDR10 meta{};
                    // Rec.2020 primaries + D65 white point (0.00002 scaled integers)
                    meta.RedPrimary[0]            = 35400; meta.RedPrimary[1]   = 14600;
                    meta.GreenPrimary[0]          = 8500;  meta.GreenPrimary[1] = 39850;
                    meta.BluePrimary[0]           = 6550;  meta.BluePrimary[1]  = 2300;
                    meta.WhitePoint[0]            = 15635; meta.WhitePoint[1]   = 16450;
                    meta.MaxMasteringLuminance    = static_cast<UINT>(m_hdrPeakNits * 10000.0f);
                    meta.MinMasteringLuminance    = 50u; // 0.005 nits
                    meta.MaxContentLightLevel     = static_cast<UINT16>(m_hdrPeakNits);
                    meta.MaxFrameAverageLightLevel= 400u;
                    (void)m_swapChain->SetHDRMetaData(DXGI_HDR_METADATA_TYPE_HDR10, sizeof(meta), &meta);
                    m_hdr10Active = true;
                }
            }
        }

        for (u32 i = 0; i < kFramesInFlight; ++i)
        {
            m_rtvs[i] = m_device.rtvHeap().allocate();
        }

        acquireBackBuffers();
        ACH_LOG_INFO("D3D12", "SwapChain created ({}x{}, {} backbuffers, FLIP_DISCARD, HDR10: {}, Peak: {:.0f} nits).",
            m_extent.width, m_extent.height, kFramesInFlight, m_hdr10Active ? "ON" : "OFF", m_hdrPeakNits);
    }

    D3D12SwapChain::~D3D12SwapChain()
    {
        m_device.waitForGpuIdle();
        releaseBackBuffers();
        for (auto& rtv : m_rtvs)
        {
            m_device.rtvHeap().free(rtv);
        }
    }

    void D3D12SwapChain::acquireBackBuffers()
    {
        D3D12_RENDER_TARGET_VIEW_DESC rtvDesc{};
        rtvDesc.Format        = m_format;
        rtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;

        for (u32 i = 0; i < kFramesInFlight; ++i)
        {
            checkHr(m_swapChain->GetBuffer(i, IID_PPV_ARGS(&m_backBuffers[i])), "SwapChain::GetBuffer");
            setDebugName(m_backBuffers[i].Get(), std::format(L"Acheron_BackBuffer_{}", i));
            m_device.device()->CreateRenderTargetView(m_backBuffers[i].Get(), &rtvDesc, m_rtvs[i].cpu);
            m_states[i] = D3D12_RESOURCE_STATE_PRESENT;
        }
    }

    void D3D12SwapChain::releaseBackBuffers()
    {
        for (auto& bb : m_backBuffers)
        {
            bb.Reset();
        }
    }

    void D3D12SwapChain::resize(u32 width, u32 height)
    {
        width  = (std::max)(width, 1u);
        height = (std::max)(height, 1u);
        if (width == m_extent.width && height == m_extent.height) return;

        m_device.waitForGpuIdle();
        releaseBackBuffers();

        const UINT flags = m_tearingSupported ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
        checkHr(m_swapChain->ResizeBuffers(kFramesInFlight, width, height, m_format, flags), "SwapChain::ResizeBuffers");

        m_extent = { width, height };
        acquireBackBuffers();
        ACH_LOG_INFO("D3D12", "SwapChain resized to {}x{}.", width, height);
    }

    void D3D12SwapChain::present()
    {
        const UINT syncInterval = m_vsync ? 1 : 0;
        const UINT flags = (!m_vsync && m_tearingSupported) ? DXGI_PRESENT_ALLOW_TEARING : 0;
        const HRESULT hr = m_swapChain->Present(syncInterval, flags);
        if (FAILED(hr))
        {
            if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET)
            {
                const HRESULT reason = m_device.device()->GetDeviceRemovedReason();
                ACH_LOG_CRIT("D3D12", "GPU Device Removed! Reason: {}", hrToString(reason));
            }
            checkHr(hr, "SwapChain::Present");
        }
    }
}
