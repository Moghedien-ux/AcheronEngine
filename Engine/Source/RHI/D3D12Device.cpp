#include <Acheron/RHI/D3D12Device.h>
#include <Acheron/Core/Logger.h>
#include <algorithm>

namespace acheron::rhi
{
    namespace
    {
        std::string wideToUtf8(const wchar_t* w)
        {
            if (!w || !*w) return {};
            const int len = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
            if (len <= 1) return {};
            std::string s(static_cast<usize>(len - 1), '\0');
            WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), len - 1, nullptr, nullptr);
            return s;
        }

        const char* shaderModelName(D3D_SHADER_MODEL sm)
        {
            switch (sm)
            {
                case D3D_SHADER_MODEL_6_7: return "SM 6.7";
                case D3D_SHADER_MODEL_6_6: return "SM 6.6";
                case D3D_SHADER_MODEL_6_5: return "SM 6.5";
                case D3D_SHADER_MODEL_6_4: return "SM 6.4";
                case D3D_SHADER_MODEL_6_3: return "SM 6.3";
                case D3D_SHADER_MODEL_6_2: return "SM 6.2";
                case D3D_SHADER_MODEL_6_1: return "SM 6.1";
                case D3D_SHADER_MODEL_6_0: return "SM 6.0";
                default:                   return "SM 5.1";
            }
        }
    }

    D3D12Device::D3D12Device(const DeviceDesc& desc)
    {
        UINT factoryFlags = 0;
        if (desc.enableDebugLayer)
        {
            ComPtr<ID3D12Debug> debugController;
            if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debugController))))
            {
                debugController->EnableDebugLayer();
                m_debugLayerEnabled = true;
                factoryFlags |= DXGI_CREATE_FACTORY_DEBUG;

                if (desc.enableGpuValidation)
                {
                    ComPtr<ID3D12Debug1> debug1;
                    if (SUCCEEDED(debugController.As(&debug1)))
                    {
                        debug1->SetEnableGPUBasedValidation(TRUE);
                    }
                }
                ACH_LOG_INFO("D3D12", "D3D12 Debug Layer enabled (GPU validation: {}).",
                    desc.enableGpuValidation ? "ON" : "OFF");
            }
            else
            {
                ACH_LOG_WARN("D3D12", "D3D12 Debug Layer requested but Graphics Tools not installed.");
            }
        }

        checkHr(CreateDXGIFactory2(factoryFlags, IID_PPV_ARGS(&m_factory)), "CreateDXGIFactory2");

        // Check tearing support for VRR / unlocked frame rates
        BOOL tearing = FALSE;
        if (SUCCEEDED(m_factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing))))
        {
            m_adapterInfo.supportsTearing = (tearing == TRUE);
        }

        // Select highest-performance discrete GPU adapter
        for (UINT idx = 0;
             m_factory->EnumAdapterByGpuPreference(idx, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&m_adapter)) != DXGI_ERROR_NOT_FOUND;
             ++idx)
        {
            DXGI_ADAPTER_DESC3 ad{};
            m_adapter->GetDesc3(&ad);
            if (ad.Flags & DXGI_ADAPTER_FLAG3_SOFTWARE)
            {
                m_adapter.Reset();
                continue;
            }
            if (SUCCEEDED(D3D12CreateDevice(m_adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&m_device))))
            {
                m_adapterInfo.name = wideToUtf8(ad.Description);
                m_adapterInfo.dedicatedVramMB = ad.DedicatedVideoMemory / (1024ull * 1024ull);
                m_adapterInfo.sharedMemMB     = ad.SharedSystemMemory / (1024ull * 1024ull);
                break;
            }
            m_adapter.Reset();
        }

        // WARP fallback if no hardware DX12 adapter succeeded
        if (!m_device)
        {
            ACH_LOG_WARN("D3D12", "No hardware D3D12 adapter found; falling back to WARP.");
            checkHr(m_factory->EnumWarpAdapter(IID_PPV_ARGS(&m_adapter)), "EnumWarpAdapter");
            checkHr(D3D12CreateDevice(m_adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&m_device)), "D3D12CreateDevice(WARP)");
            m_adapterInfo.name = "Microsoft Basic Render Driver (WARP)";
        }

        setDebugName(m_device.Get(), L"Acheron_D3D12Device");

        // Query GPU feature capabilities
        D3D12_FEATURE_DATA_SHADER_MODEL sm{ D3D_SHADER_MODEL_6_7 };
        if (SUCCEEDED(m_device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm))))
        {
            m_adapterInfo.maxShaderModel = shaderModelName(sm.HighestShaderModel);
        }
        else
        {
            sm.HighestShaderModel = D3D_SHADER_MODEL_6_0;
            m_adapterInfo.maxShaderModel = "SM 6.0";
        }

        D3D12_FEATURE_DATA_D3D12_OPTIONS1 opt1{};
        if (SUCCEEDED(m_device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1, &opt1, sizeof(opt1))))
        {
            m_adapterInfo.supportsAtomic64 = (sm.HighestShaderModel >= D3D_SHADER_MODEL_6_6) && (opt1.Int64ShaderOps == TRUE);
        }

        D3D12_FEATURE_DATA_D3D12_OPTIONS5 opt5{};
        if (SUCCEEDED(m_device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &opt5, sizeof(opt5))))
        {
            m_adapterInfo.supportsRaytracing       = (opt5.RaytracingTier >= D3D12_RAYTRACING_TIER_1_0);
            m_adapterInfo.supportsInlineRaytracing = (opt5.RaytracingTier >= D3D12_RAYTRACING_TIER_1_1);
        }
        (void)m_device.As(&m_device5);
        if (!m_device5)
        {
            m_adapterInfo.supportsRaytracing = false;
            m_adapterInfo.supportsInlineRaytracing = false;
        }

        D3D12_FEATURE_DATA_D3D12_OPTIONS7 opt7{};
        if (SUCCEEDED(m_device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS7, &opt7, sizeof(opt7))))
        {
            m_adapterInfo.supportsMeshShaders = (opt7.MeshShaderTier >= D3D12_MESH_SHADER_TIER_1);
        }

        D3D12_FEATURE_DATA_D3D12_OPTIONS6 opt6{};
        if (SUCCEEDED(m_device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS6, &opt6, sizeof(opt6))))
        {
            m_adapterInfo.supportsVrsTier2 = (opt6.VariableShadingRateTier >= D3D12_VARIABLE_SHADING_RATE_TIER_2) &&
                                             (opt6.ShadingRateImageTileSize > 0);
            if (opt6.ShadingRateImageTileSize > 0)
                m_adapterInfo.vrsTileSize = opt6.ShadingRateImageTileSize;
        }

        if (m_debugLayerEnabled && SUCCEEDED(m_device.As(&m_infoQueue)))
        {
            m_infoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_CORRUPTION, FALSE);
            m_infoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_ERROR, FALSE);

            // Suppress harmless noisy info messages if any
            D3D12_MESSAGE_SEVERITY severities[] = { D3D12_MESSAGE_SEVERITY_INFO };
            D3D12_INFO_QUEUE_FILTER filter{};
            filter.DenyList.NumSeverities = _countof(severities);
            filter.DenyList.pSeverityList = severities;
            m_infoQueue->PushStorageFilter(&filter);
        }

        // Create Direct Graphics Command Queue
        D3D12_COMMAND_QUEUE_DESC qDesc{};
        qDesc.Type     = D3D12_COMMAND_LIST_TYPE_DIRECT;
        qDesc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
        qDesc.Flags    = D3D12_COMMAND_QUEUE_FLAG_NONE;
        checkHr(m_device->CreateCommandQueue(&qDesc, IID_PPV_ARGS(&m_graphicsQueue)), "CreateCommandQueue");
        setDebugName(m_graphicsQueue.Get(), L"Acheron_GraphicsQueue");

        m_graphicsQueue->GetTimestampFrequency(&m_timestampFreq);
        if (m_timestampFreq == 0) m_timestampFreq = 1;

        // Acheron 24.0 — Dedicated Hardware Async Compute Queue
        {
            D3D12_COMMAND_QUEUE_DESC cqDesc{};
            cqDesc.Type     = D3D12_COMMAND_LIST_TYPE_COMPUTE;
            cqDesc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
            cqDesc.Flags    = D3D12_COMMAND_QUEUE_FLAG_NONE;
            if (SUCCEEDED(m_device->CreateCommandQueue(&cqDesc, IID_PPV_ARGS(&m_computeQueue))) && m_computeQueue)
            {
                setDebugName(m_computeQueue.Get(), L"Acheron_AsyncComputeQueue");
                m_adapterInfo.supportsAsyncCompute = true;
                if (FAILED(m_computeQueue->GetTimestampFrequency(&m_computeTimestampFreq)) || m_computeTimestampFreq == 0)
                {
                    m_computeTimestampFreq = m_timestampFreq;
                }
            }
            else
            {
                m_computeTimestampFreq = m_timestampFreq;
            }
        }

        // Descriptor Heaps
        m_rtvHeap.initialize(m_device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kRtvHeapCapacity, false, 0, L"Acheron_RtvHeap");
        m_dsvHeap.initialize(m_device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_DSV, kDsvHeapCapacity, false, 0, L"Acheron_DsvHeap");
        m_srvHeap.initialize(m_device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kTotalSrvHeapCapacity, true,
            kBindlessTextureCapacity, L"Acheron_SrvUavHeap");

        // Initialize bindless texture free-list [0..kBindlessTextureCapacity)
        m_freeBindlessSlots.reserve(kBindlessTextureCapacity);
        for (u32 i = kBindlessTextureCapacity; i > 0; --i)
        {
            m_freeBindlessSlots.push_back(i - 1);
        }
        populateNullBindlessDescriptors();

        // Immediate Upload Command Allocator / List / Fence
        checkHr(m_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&m_uploadAllocator)), "CreateUploadAllocator");
        checkHr(m_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_uploadAllocator.Get(), nullptr, IID_PPV_ARGS(&m_uploadCmdList)), "CreateUploadCmdList");
        checkHr(m_uploadCmdList->Close(), "CloseInitialUploadCmdList");
        checkHr(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_uploadFence)), "CreateUploadFence");
        m_uploadFenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);

        // Idle wait fence
        checkHr(m_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_idleFence)), "CreateIdleFence");
        m_idleFenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);

        ACH_LOG_INFO("D3D12", "Adapter: {} ({} MB VRAM, {}, DXR: {}, MeshShaders: {}, AsyncCompute: {}, Tearing: {})",
            m_adapterInfo.name, m_adapterInfo.dedicatedVramMB, m_adapterInfo.maxShaderModel,
            m_adapterInfo.supportsRaytracing ? "Yes" : "No",
            m_adapterInfo.supportsMeshShaders ? "Yes" : "No",
            m_adapterInfo.supportsAsyncCompute ? "Yes" : "No",
            m_adapterInfo.supportsTearing ? "Yes" : "No");
    }

    D3D12Device::~D3D12Device()
    {
        waitForGpuIdle();
        pollDebugMessages();
        if (m_uploadFenceEvent) CloseHandle(m_uploadFenceEvent);
        if (m_idleFenceEvent)   CloseHandle(m_idleFenceEvent);
    }

    void D3D12Device::populateNullBindlessDescriptors()
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC nullSrv{};
        nullSrv.Format                  = DXGI_FORMAT_R8G8B8A8_UNORM;
        nullSrv.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D;
        nullSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        nullSrv.Texture2D.MipLevels     = 1;

        for (u32 i = 0; i < kBindlessTextureCapacity; ++i)
        {
            m_device->CreateShaderResourceView(nullptr, &nullSrv, m_srvHeap.handleAt(i).cpu);
        }
    }

    u32 D3D12Device::allocateBindlessTextureSlot()
    {
        std::scoped_lock lock(m_bindlessMutex);
        if (m_freeBindlessSlots.empty())
        {
            throw EngineException("Bindless texture table capacity exceeded!");
        }
        const u32 slot = m_freeBindlessSlots.back();
        m_freeBindlessSlots.pop_back();
        return slot;
    }

    void D3D12Device::freeBindlessTextureSlot(u32 slot)
    {
        if (slot >= kBindlessTextureCapacity) return;
        std::scoped_lock lock(m_bindlessMutex);

        D3D12_SHADER_RESOURCE_VIEW_DESC nullSrv{};
        nullSrv.Format                  = DXGI_FORMAT_R8G8B8A8_UNORM;
        nullSrv.ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D;
        nullSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        nullSrv.Texture2D.MipLevels     = 1;
        m_device->CreateShaderResourceView(nullptr, &nullSrv, m_srvHeap.handleAt(slot).cpu);

        m_freeBindlessSlots.push_back(slot);
    }

    void D3D12Device::waitForGpuIdle()
    {
        if (!m_idleFence) return;
        if (m_graphicsQueue)
        {
            ++m_idleFenceValue;
            if (SUCCEEDED(m_graphicsQueue->Signal(m_idleFence.Get(), m_idleFenceValue)))
            {
                if (m_idleFence->GetCompletedValue() < m_idleFenceValue)
                {
                    m_idleFence->SetEventOnCompletion(m_idleFenceValue, m_idleFenceEvent);
                    WaitForSingleObject(m_idleFenceEvent, INFINITE);
                }
            }
        }
        if (m_computeQueue)
        {
            ++m_idleFenceValue;
            if (SUCCEEDED(m_computeQueue->Signal(m_idleFence.Get(), m_idleFenceValue)))
            {
                if (m_idleFence->GetCompletedValue() < m_idleFenceValue)
                {
                    m_idleFence->SetEventOnCompletion(m_idleFenceValue, m_idleFenceEvent);
                    WaitForSingleObject(m_idleFenceEvent, INFINITE);
                }
            }
        }
    }

    void D3D12Device::executeImmediate(const std::function<void(ID3D12GraphicsCommandList*)>& recordFn)
    {
        std::scoped_lock lock(m_uploadMutex);
        checkHr(m_uploadAllocator->Reset(), "UploadAllocator::Reset");
        checkHr(m_uploadCmdList->Reset(m_uploadAllocator.Get(), nullptr), "UploadCmdList::Reset");

        recordFn(m_uploadCmdList.Get());

        checkHr(m_uploadCmdList->Close(), "UploadCmdList::Close");
        ID3D12CommandList* lists[] = { m_uploadCmdList.Get() };
        m_graphicsQueue->ExecuteCommandLists(1, lists);

        ++m_uploadFenceValue;
        checkHr(m_graphicsQueue->Signal(m_uploadFence.Get(), m_uploadFenceValue), "UploadQueue::Signal");
        if (m_uploadFence->GetCompletedValue() < m_uploadFenceValue)
        {
            checkHr(m_uploadFence->SetEventOnCompletion(m_uploadFenceValue, m_uploadFenceEvent), "UploadFence::SetEvent");
            WaitForSingleObject(m_uploadFenceEvent, INFINITE);
        }
    }

    u32 D3D12Device::pollDebugMessages()
    {
        if (!m_infoQueue) return 0;

        u32 errorsThisPoll = 0;
        const UINT64 count = m_infoQueue->GetNumStoredMessages();
        for (UINT64 i = 0; i < count; ++i)
        {
            SIZE_T msgLen = 0;
            if (FAILED(m_infoQueue->GetMessage(i, nullptr, &msgLen)) || msgLen == 0) continue;

            std::vector<u8> buf(msgLen);
            auto* msg = reinterpret_cast<D3D12_MESSAGE*>(buf.data());
            if (FAILED(m_infoQueue->GetMessage(i, msg, &msgLen))) continue;

            if (msg->Severity == D3D12_MESSAGE_SEVERITY_CORRUPTION || msg->Severity == D3D12_MESSAGE_SEVERITY_ERROR)
            {
                ++errorsThisPoll;
                ++m_validationErrors;
                ACH_LOG_ERROR("D3D12Debug", "{}", msg->pDescription);
            }
            else if (msg->Severity == D3D12_MESSAGE_SEVERITY_WARNING)
            {
                ACH_LOG_WARN("D3D12Debug", "{}", msg->pDescription);
            }
        }
        m_infoQueue->ClearStoredMessages();
        return errorsThisPoll;
    }
}
