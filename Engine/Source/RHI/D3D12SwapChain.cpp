#include <Acheron/RHI/D3D12SwapChain.h>
#include <algorithm>

namespace acheron::rhi
{
    D3D12SwapChain::D3D12SwapChain(D3D12Device& device, HWND hwnd, u32 width, u32 height, bool vsync)
        : m_device(device)
        , m_extent{ (std::max)(width, 1u), (std::max)(height, 1u) }
        , m_vsync(vsync)
        , m_tearingSupported(device.adapterInfo().supportsTearing)
    {
        DXGI_SWAP_CHAIN_DESC1 scDesc{};
        scDesc.Width              = m_extent.width;
        scDesc.Height             = m_extent.height;
        scDesc.Format             = kBackBufferFormat;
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
        checkHr(m_device.factory()->CreateSwapChainForHwnd(
            m_device.graphicsQueue(),
            hwnd,
            &scDesc,
            nullptr,
            nullptr,
            &sc1), "CreateSwapChainForHwnd");

        // Disable DXGI Alt+Enter interception; Window handles borderless fullscreen cleanly
        m_device.factory()->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);

        checkHr(sc1.As(&m_swapChain), "QueryInterface IDXGISwapChain4");

        for (u32 i = 0; i < kFramesInFlight; ++i)
        {
            m_rtvs[i] = m_device.rtvHeap().allocate();
        }

        acquireBackBuffers();
        ACH_LOG_INFO("D3D12", "SwapChain created ({}x{}, {} backbuffers, FLIP_DISCARD).",
            m_extent.width, m_extent.height, kFramesInFlight);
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
        rtvDesc.Format        = kBackBufferFormat;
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
        checkHr(m_swapChain->ResizeBuffers(kFramesInFlight, width, height, kBackBufferFormat, flags), "SwapChain::ResizeBuffers");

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
