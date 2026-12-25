#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Gfx/GpuProfiler.h>
#include <Acheron/Gfx/PipelineCache.h>
#include <Acheron/Gfx/ShaderCompiler.h>
#include <Acheron/Gfx/UploadManager.h>
#include <Acheron/Core/Profiler.h>
#include <algorithm>
#include <cstring>
#include <iterator>

namespace acheron::gfx
{
    extern std::atomic<void (*)(void*)> g_deviceRemovedHook;
    extern std::atomic<void*> g_deviceRemovedUser;

    namespace
    {
        std::string narrow(const wchar_t* w)
        {
            if (!w) return {};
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
                case D3D_SHADER_MODEL_6_7: return "6.7";
                case D3D_SHADER_MODEL_6_6: return "6.6";
                case D3D_SHADER_MODEL_6_5: return "6.5";
                case D3D_SHADER_MODEL_6_4: return "6.4";
                case D3D_SHADER_MODEL_6_3: return "6.3";
                case D3D_SHADER_MODEL_6_2: return "6.2";
                case D3D_SHADER_MODEL_6_1: return "6.1";
                case D3D_SHADER_MODEL_6_0: return "6.0";
                default:                   return "5.1";
            }
        }

        DXGI_FORMAT typelessColorFormat(DXGI_FORMAT f) noexcept
        {
            switch (f)
            {
                case DXGI_FORMAT_R8G8B8A8_UNORM:
                case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return DXGI_FORMAT_R8G8B8A8_TYPELESS;
                case DXGI_FORMAT_B8G8R8A8_UNORM:
                case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8A8_TYPELESS;
                default: return f;
            }
        }
    }

    // =================================================================================
    // Description translation
    // =================================================================================
    D3D12_RESOURCE_DESC describeBuffer(const BufferDesc& desc)
    {
        D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE;
        if (any(desc.usage & (BufferUsage::UnorderedAccess | BufferUsage::AccelerationStructure)))
        {
            flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        }
        return bufferDesc(desc.size, flags);
    }

    D3D12_RESOURCE_DESC describeTexture(const TextureDesc& desc, D3D12_CLEAR_VALUE& clear, bool& hasClear)
    {
        const bool isDepth = isDepthFormat(desc.format);
        const bool hasUav  = any(desc.usage & TextureUsage::UnorderedAccess);
        const bool hasSrv  = any(desc.usage & TextureUsage::ShaderResource);

        D3D12_RESOURCE_DESC rd{};
        rd.Dimension        = desc.dimension == TextureDimension::Texture3D ? D3D12_RESOURCE_DIMENSION_TEXTURE3D : D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rd.Width            = desc.width;
        rd.Height           = desc.height;
        rd.DepthOrArraySize = static_cast<UINT16>(desc.depthOrArraySize);
        rd.MipLevels        = desc.mipLevels;
        rd.Format           = desc.format;
        rd.SampleDesc.Count = desc.sampleCount;
        rd.Layout           = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        rd.Flags            = D3D12_RESOURCE_FLAG_NONE;

        if (isDepth && hasSrv)                   rd.Format = depthResourceFormat(desc.format);
        if (hasUav && isSrgbFormat(desc.format)) rd.Format = typelessColorFormat(desc.format);

        if (any(desc.usage & TextureUsage::RenderTarget)) rd.Flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        if (any(desc.usage & TextureUsage::DepthStencil))
        {
            rd.Flags |= D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
            if (!hasSrv) rd.Flags |= D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
        }
        if (hasUav) rd.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

        clear    = D3D12_CLEAR_VALUE{};
        hasClear = false;
        if (any(desc.usage & TextureUsage::DepthStencil))
        {
            clear.Format               = desc.format;
            clear.DepthStencil.Depth   = desc.clearDepth;
            clear.DepthStencil.Stencil = desc.clearStencil;
            hasClear = true;
        }
        else if (any(desc.usage & TextureUsage::RenderTarget))
        {
            clear.Format = desc.format;
            std::memcpy(clear.Color, desc.clearColor.data(), sizeof(clear.Color));
            hasClear = true;
        }
        return rd;
    }

    // =================================================================================
    // Construction
    // =================================================================================
    GfxDevice::GfxDevice(const GfxDeviceDesc& desc)
        : m_desc(desc)
    {
        createDevice();
        queryCaps();

        g_deviceRemovedUser.store(this);
        g_deviceRemovedHook.store([](void* self) { static_cast<GfxDevice*>(self)->reportDeviceRemoved(); });

        for (u32 q = 0; q < kQueueCount; ++q)
        {
            m_queues[q] = std::make_unique<CommandQueue>(*this, static_cast<QueueType>(q));
        }

        m_resourceHeap.initialize(m_device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
            desc.persistentDescriptors, desc.transientDescriptorsPerFrame, "Acheron_BindlessResources");
        m_samplerHeap.initialize(m_device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER,
            (std::min)(desc.samplerDescriptors, 2048u), 0, "Acheron_BindlessSamplers");
        m_rtvHeap.initialize(m_device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, desc.rtvDescriptors, "Acheron_RTVs");
        m_dsvHeap.initialize(m_device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_DSV, desc.dsvDescriptors, "Acheron_DSVs");

        ComPtr<IDXGIAdapter3> adapter3;
        (void)m_adapter.As(&adapter3);
        // T15.5: with little memory, half-empty blocks of 256 MiB would be a large share of it.
        u64 vramBudget = static_cast<u64>(desc.vramBudgetMB) << 20;
        if (DXGI_QUERY_VIDEO_MEMORY_INFO vi{}; adapter3 && SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &vi)) && vi.Budget > 0)
            vramBudget = vramBudget > 0 ? (std::min<u64>)(vramBudget, vi.Budget) : vi.Budget;
        const u64 blockSize = vramBudget > 0 && vramBudget < (3ull << 30) ? (std::min<u64>)(desc.vramBlockSize, 64ull << 20) : desc.vramBlockSize;
        m_memory.initialize(m_device.Get(), adapter3.Get(), m_caps.heapTier, blockSize);
        m_vram.setForced(static_cast<u64>(desc.vramBudgetMB) << 20);

        createRootSignature();
        createCommandSignatures();

        // Per-frame linear upload memory (one slice per frame in flight).
        {
            const auto hp = heapProperties(D3D12_HEAP_TYPE_UPLOAD);
            const auto bd = bufferDesc(desc.frameUploadSize * kMaxFramesInFlight);
            checkHr(m_device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ,
                nullptr, IID_PPV_ARGS(&m_frameUploadBuffer)), "CreateCommittedResource(FrameUpload)");
            setDebugName(m_frameUploadBuffer.Get(), "Acheron_FrameUploadMemory");
            const D3D12_RANGE none{ 0, 0 };
            checkHr(m_frameUploadBuffer->Map(0, &none, reinterpret_cast<void**>(&m_frameUploadCpu)), "Map(FrameUpload)");
            m_frameUploadGpu = m_frameUploadBuffer->GetGPUVirtualAddress();
        }

        m_profiler  = std::make_unique<GpuProfiler>(*this, desc.maxGpuTimers);
        m_uploads   = std::make_unique<UploadManager>(*this, desc.uploadRingSize);
        m_shaders   = std::make_unique<ShaderCompiler>(desc.shaderDirectories, desc.shaderCacheDirectory, desc.shaderDebugInfo);
        m_pipelines = std::make_unique<PipelineCache>(*this, desc.pipelineCachePath, desc.psoWarmUp);

        GFX_LOG_INFO("GfxDevice ready: {} | {} MiB VRAM | FL {:X} | SM {} | bindless {} | heap tier {} | DXR tier {:X} | "
                     "mesh shaders {} | VRS tier {} | enhanced barriers {} | waves {}-{} | tearing {}",
            m_caps.adapterName, m_caps.dedicatedVideoMemory >> 20, static_cast<u32>(m_caps.featureLevel),
            shaderModelName(m_caps.shaderModel), m_caps.bindless ? "yes" : "NO", static_cast<u32>(m_caps.heapTier),
            static_cast<u32>(m_caps.raytracingTier), m_caps.supportsMeshShaders() ? "yes" : "no",
            static_cast<u32>(m_caps.vrsTier), m_caps.enhancedBarriers ? "yes" : "no",
            m_caps.waveLaneCountMin, m_caps.waveLaneCountMax, m_caps.tearing ? "yes" : "no");
    }

    void GfxDevice::endsProcess(int code)
    {
        m_endCode     = code;
        m_endsProcess = true;
        if (m_pipelines) m_pipelines->stopBackground();
    }

    GfxDevice::~GfxDevice()
    {
        try
        {
            waitIdle();
        }
        catch (const std::exception& e)
        {
            GFX_LOG_ERROR("waitIdle during shutdown failed: {}", e.what());
        }

        // Not with an exception on its way (its report comes later), and not with the debug layer (it lists what was left behind).
        if (m_pipelines && m_endsProcess && !m_desc.enableDebugLayer && std::uncaught_exceptions() == 0 && m_pipelines->stillBusyAtEnd())
        {
            m_pipelines->saveLibrary(false);
            GFX_LOG_INFO("The graphics driver is still busy with pipelines for later: ending without them.");
            TerminateProcess(GetCurrentProcess(), static_cast<UINT>(m_endCode));
        }
        if (m_pipelines) m_pipelines->saveLibrary();
        m_pipelines.reset();
        m_uploads.reset();
        m_profiler.reset();
        m_shaders.reset();

        u32 leakedBuffers = 0, leakedTextures = 0;
        std::vector<BufferHandle> bufs;
        std::vector<TextureHandle> texs;
        m_buffers.forEach([&](BufferHandle h, Buffer&) { bufs.push_back(h); });
        m_textures.forEach([&](TextureHandle h, Texture&) { texs.push_back(h); });
        for (auto h : bufs) { destroy(h); ++leakedBuffers; }
        for (auto h : texs) { destroy(h); ++leakedTextures; }
        if (leakedBuffers + leakedTextures > 0)
        {
            GFX_LOG_WARN("Shutdown released {} buffers / {} textures that were never destroyed.", leakedBuffers, leakedTextures);
        }
        processDeferredReleases(true);

        if (m_frameUploadBuffer && m_frameUploadCpu) m_frameUploadBuffer->Unmap(0, nullptr);
        for (auto& q : m_queues) q.reset();
        m_memory.shutdown();
        pollDebugMessages();

        g_deviceRemovedHook.store(nullptr);
        g_deviceRemovedUser.store(nullptr);
    }

    void GfxDevice::createDevice()
    {
        UINT factoryFlags = 0;
        if (m_desc.enableDebugLayer)
        {
            ComPtr<ID3D12Debug> debug;
            if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug))))
            {
                debug->EnableDebugLayer();
                factoryFlags |= DXGI_CREATE_FACTORY_DEBUG;
                if (m_desc.enableGpuValidation)
                {
                    ComPtr<ID3D12Debug1> debug1;
                    if (SUCCEEDED(debug.As(&debug1))) debug1->SetEnableGPUBasedValidation(TRUE);
                }
            }
            else
            {
                GFX_LOG_WARN("D3D12 debug layer requested but 'Graphics Tools' are not installed.");
            }
        }

        if (m_desc.enableDred)
        {
            ComPtr<ID3D12DeviceRemovedExtendedDataSettings> dred;
            if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dred))))
            {
                dred->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
                dred->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
                m_dredEnabled = true;
            }
        }

        checkHr(CreateDXGIFactory2(factoryFlags, IID_PPV_ARGS(&m_factory)), "CreateDXGIFactory2");

        for (UINT i = 0;; ++i)
        {
            ComPtr<IDXGIAdapter4> candidate;
            if (m_factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&candidate)) == DXGI_ERROR_NOT_FOUND)
            {
                break;
            }
            DXGI_ADAPTER_DESC3 ad{};
            candidate->GetDesc3(&ad);
            if (ad.Flags & DXGI_ADAPTER_FLAG3_SOFTWARE) continue;
            if (SUCCEEDED(D3D12CreateDevice(candidate.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&m_device))))
            {
                m_adapter = candidate;
                m_caps.adapterName          = narrow(ad.Description);
                m_caps.vendorId             = ad.VendorId;
                m_caps.dedicatedVideoMemory = ad.DedicatedVideoMemory;
                break;
            }
        }

        if (!m_device)
        {
            GFX_LOG_WARN("No hardware D3D12 adapter with FL 12_0; using WARP (software).");
            checkHr(m_factory->EnumWarpAdapter(IID_PPV_ARGS(&m_adapter)), "EnumWarpAdapter");
            checkHr(D3D12CreateDevice(m_adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&m_device)), "D3D12CreateDevice(WARP)");
            m_caps.adapterName = "WARP";
        }
        setDebugName(m_device.Get(), "Acheron_Device");

        checkHr(m_device.As(&m_device2), "QueryInterface(ID3D12Device2) — Windows 10 1703+ required");
        (void)m_device.As(&m_device5);

        if (m_desc.enableDebugLayer && SUCCEEDED(m_device.As(&m_infoQueue)))
        {
            D3D12_MESSAGE_SEVERITY denySeverities[] = { D3D12_MESSAGE_SEVERITY_INFO };
            D3D12_MESSAGE_ID denyIds[] = {
                // Transient render-graph targets are cleared with per-pass colours.
                D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE,
                D3D12_MESSAGE_ID_CLEARDEPTHSTENCILVIEW_MISMATCHINGCLEARVALUE,
                // Expected on a pipeline-library miss; we then compile and store the PSO.
                D3D12_MESSAGE_ID_LOADPIPELINE_NAMENOTFOUND,
            };
            D3D12_INFO_QUEUE_FILTER filter{};
            filter.DenyList.NumSeverities = static_cast<UINT>(std::size(denySeverities));
            filter.DenyList.pSeverityList = denySeverities;
            filter.DenyList.NumIDs        = static_cast<UINT>(std::size(denyIds));
            filter.DenyList.pIDList       = denyIds;
            m_infoQueue->PushStorageFilter(&filter);
        }
    }

    void GfxDevice::queryCaps()
    {
        ID3D12Device* d = m_device.Get();

        {
            const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_12_2, D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_0 };
            D3D12_FEATURE_DATA_FEATURE_LEVELS fl{};
            fl.NumFeatureLevels        = static_cast<UINT>(std::size(levels));
            fl.pFeatureLevelsRequested = levels;
            if (SUCCEEDED(d->CheckFeatureSupport(D3D12_FEATURE_FEATURE_LEVELS, &fl, sizeof(fl))))
            {
                m_caps.featureLevel = fl.MaxSupportedFeatureLevel;
            }
        }

        // Ask for the highest model this runtime knows about, stepping down on E_INVALIDARG.
        for (D3D_SHADER_MODEL sm : { D3D_SHADER_MODEL_6_7, D3D_SHADER_MODEL_6_6, D3D_SHADER_MODEL_6_5, D3D_SHADER_MODEL_6_0 })
        {
            D3D12_FEATURE_DATA_SHADER_MODEL data{ sm };
            if (SUCCEEDED(d->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &data, sizeof(data))))
            {
                m_caps.shaderModel = data.HighestShaderModel;
                break;
            }
        }

        D3D12_FEATURE_DATA_D3D12_OPTIONS o{};
        if (SUCCEEDED(d->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &o, sizeof(o))))
        {
            m_caps.bindingTier = o.ResourceBindingTier;
            m_caps.heapTier    = o.ResourceHeapTier;
        }
        D3D12_FEATURE_DATA_D3D12_OPTIONS1 o1{};
        if (SUCCEEDED(d->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1, &o1, sizeof(o1))))
        {
            m_caps.waveLaneCountMin = o1.WaveLaneCountMin;
            m_caps.waveLaneCountMax = o1.WaveLaneCountMax;
        }
        D3D12_FEATURE_DATA_D3D12_OPTIONS3 o3{};
        if (SUCCEEDED(d->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS3, &o3, sizeof(o3))))
        {
            m_caps.copyQueueTimestamps = o3.CopyQueueTimestampQueriesSupported != FALSE;
        }
        D3D12_FEATURE_DATA_D3D12_OPTIONS4 o4{};
        if (SUCCEEDED(d->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS4, &o4, sizeof(o4))))
        {
            m_caps.native16BitOps = o4.Native16BitShaderOpsSupported != FALSE;
        }
        D3D12_FEATURE_DATA_D3D12_OPTIONS5 o5{};
        if (SUCCEEDED(d->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &o5, sizeof(o5))) && m_device5)
        {
            m_caps.raytracingTier = o5.RaytracingTier;
        }
        D3D12_FEATURE_DATA_D3D12_OPTIONS6 o6{};
        if (SUCCEEDED(d->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS6, &o6, sizeof(o6))))
        {
            m_caps.vrsTier = o6.VariableShadingRateTier;
            m_caps.vrsTileSize = o6.ShadingRateImageTileSize;
        }
        D3D12_FEATURE_DATA_D3D12_OPTIONS7 o7{};
        if (SUCCEEDED(d->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS7, &o7, sizeof(o7))))
        {
            m_caps.meshShaderTier      = o7.MeshShaderTier;
            m_caps.samplerFeedbackTier = o7.SamplerFeedbackTier;
        }
#if defined(__ID3D12Device10_INTERFACE_DEFINED__)
        D3D12_FEATURE_DATA_D3D12_OPTIONS12 o12{};
        if (SUCCEEDED(d->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS12, &o12, sizeof(o12))))
        {
            m_caps.enhancedBarriers = o12.EnhancedBarriersSupported != FALSE;
        }
#endif
#if defined(ACHERON_AGILITY_HEADERS)
        D3D12_FEATURE_DATA_D3D12_OPTIONS16 o16{};
        if (SUCCEEDED(d->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS16, &o16, sizeof(o16))))
        {
            m_caps.gpuUploadHeap = o16.GPUUploadHeapSupported != FALSE;
        }
#endif
        D3D12_FEATURE_DATA_ARCHITECTURE1 arch{};
        if (SUCCEEDED(d->CheckFeatureSupport(D3D12_FEATURE_ARCHITECTURE1, &arch, sizeof(arch))))
        {
            m_caps.uma = arch.UMA != FALSE;
        }

        ComPtr<IDXGIFactory5> f5;
        if (SUCCEEDED(m_factory.As(&f5)))
        {
            BOOL tearing = FALSE;
            if (SUCCEEDED(f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing))))
            {
                m_caps.tearing = tearing != FALSE;
            }
        }

        m_caps.bindless = m_caps.shaderModel >= D3D_SHADER_MODEL_6_6 && m_caps.bindingTier >= D3D12_RESOURCE_BINDING_TIER_3;
        if (m_desc.requireBindless && !m_caps.bindless)
        {
            throw EngineException(std::format(
                "GPU '{}' lacks Shader Model 6.6 bindless resources (SM {}, binding tier {}). "
                "Update the GPU driver, or install the D3D12 Agility SDK.",
                m_caps.adapterName, shaderModelName(m_caps.shaderModel), static_cast<u32>(m_caps.bindingTier)));
        }
    }

    void GfxDevice::createRootSignature()
    {
        D3D12_ROOT_PARAMETER1 params[root::kParameterCount]{};

        params[root::kPushConstants].ParameterType            = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[root::kPushConstants].Constants.ShaderRegister = 0;
        params[root::kPushConstants].Constants.RegisterSpace  = 0;
        params[root::kPushConstants].Constants.Num32BitValues = root::kPushConstantDwords;
        params[root::kPushConstants].ShaderVisibility         = D3D12_SHADER_VISIBILITY_ALL;

        for (u32 i : { root::kPassConstants, root::kViewConstants })
        {
            params[i].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
            params[i].Descriptor.ShaderRegister = i;  // b1, b2
            params[i].Descriptor.RegisterSpace  = 0;
            params[i].Descriptor.Flags          = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            params[i].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;
        }

        auto makeSampler = [](u32 reg, D3D12_FILTER filter, D3D12_TEXTURE_ADDRESS_MODE addr,
                              D3D12_COMPARISON_FUNC cmp = D3D12_COMPARISON_FUNC_NEVER, u32 aniso = 1) {
            D3D12_STATIC_SAMPLER_DESC s{};
            s.Filter           = filter;
            s.AddressU = s.AddressV = s.AddressW = addr;
            s.MipLODBias       = 0.0f;
            s.MaxAnisotropy    = aniso;
            s.ComparisonFunc   = cmp;
            s.BorderColor      = D3D12_STATIC_BORDER_COLOR_OPAQUE_BLACK;
            s.MinLOD           = 0.0f;
            s.MaxLOD           = D3D12_FLOAT32_MAX;
            s.ShaderRegister   = reg;
            s.RegisterSpace    = 0;
            s.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            return s;
        };

        const D3D12_STATIC_SAMPLER_DESC samplers[] = {
            makeSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_WRAP),
            makeSampler(1, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP),
            makeSampler(2, D3D12_FILTER_MIN_MAG_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_WRAP),
            makeSampler(3, D3D12_FILTER_MIN_MAG_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_CLAMP),
            makeSampler(4, D3D12_FILTER_ANISOTROPIC, D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_COMPARISON_FUNC_NEVER, 16),
            makeSampler(5, D3D12_FILTER_ANISOTROPIC, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_COMPARISON_FUNC_NEVER, 16),
            makeSampler(6, D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_BORDER,
                        D3D12_COMPARISON_FUNC_GREATER_EQUAL),
            makeSampler(7, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_MIRROR),
        };
        static_assert(std::size(samplers) == static_cast<usize>(StaticSampler::Count));

        D3D12_VERSIONED_ROOT_SIGNATURE_DESC rs{};
        rs.Version                    = D3D_ROOT_SIGNATURE_VERSION_1_1;
        rs.Desc_1_1.NumParameters     = root::kParameterCount;
        rs.Desc_1_1.pParameters       = params;
        rs.Desc_1_1.NumStaticSamplers = static_cast<UINT>(std::size(samplers));
        rs.Desc_1_1.pStaticSamplers   = samplers;
        rs.Desc_1_1.Flags             = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
        if (m_caps.bindless)
        {
            rs.Desc_1_1.Flags |= D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
                                 D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED;
        }

        ComPtr<ID3DBlob> blob, error;
        const HRESULT hr = D3D12SerializeVersionedRootSignature(&rs, &blob, &error);
        if (FAILED(hr))
        {
            const std::string msg = error ? std::string(static_cast<const char*>(error->GetBufferPointer()), error->GetBufferSize()) : "";
            throw EngineException("Root signature serialization failed: " + hrToString(hr) + " " + msg);
        }
        checkHr(m_device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&m_rootSignature)),
            "CreateRootSignature(global bindless)");
        setDebugName(m_rootSignature.Get(), "Acheron_BindlessRootSignature");
    }

    void GfxDevice::createCommandSignatures()
    {
        auto drawIdArg = [] {
            D3D12_INDIRECT_ARGUMENT_DESC a{};
            a.Type                             = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT;
            a.Constant.RootParameterIndex      = root::kPushConstants;
            a.Constant.DestOffsetIn32BitValues = 0;
            a.Constant.Num32BitValuesToSet     = 1;
            return a;
        };

        {
            D3D12_INDIRECT_ARGUMENT_DESC args[2] = { drawIdArg(), {} };
            args[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
            D3D12_COMMAND_SIGNATURE_DESC d{};
            d.ByteStride       = sizeof(u32) + sizeof(D3D12_DRAW_INDEXED_ARGUMENTS);
            d.NumArgumentDescs = 2;
            d.pArgumentDescs   = args;
            checkHr(m_device->CreateCommandSignature(&d, m_rootSignature.Get(), IID_PPV_ARGS(&m_sigDrawIndexed)), "CommandSignature(DrawIndexed)");
        }
        {
            D3D12_INDIRECT_ARGUMENT_DESC args[2] = { drawIdArg(), {} };
            args[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW;
            D3D12_COMMAND_SIGNATURE_DESC d{};
            d.ByteStride       = sizeof(u32) + sizeof(D3D12_DRAW_ARGUMENTS);
            d.NumArgumentDescs = 2;
            d.pArgumentDescs   = args;
            checkHr(m_device->CreateCommandSignature(&d, m_rootSignature.Get(), IID_PPV_ARGS(&m_sigDraw)), "CommandSignature(Draw)");
        }
        {
            D3D12_INDIRECT_ARGUMENT_DESC arg{};
            arg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
            D3D12_COMMAND_SIGNATURE_DESC d{};
            d.ByteStride       = sizeof(D3D12_DISPATCH_ARGUMENTS);
            d.NumArgumentDescs = 1;
            d.pArgumentDescs   = &arg;
            checkHr(m_device->CreateCommandSignature(&d, nullptr, IID_PPV_ARGS(&m_sigDispatch)), "CommandSignature(Dispatch)");
        }
        if (m_caps.supportsMeshShaders())
        {
            D3D12_INDIRECT_ARGUMENT_DESC args[2] = { drawIdArg(), {} };
            args[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH;
            D3D12_COMMAND_SIGNATURE_DESC d{};
            d.ByteStride       = sizeof(u32) + sizeof(D3D12_DISPATCH_MESH_ARGUMENTS);
            d.NumArgumentDescs = 2;
            d.pArgumentDescs   = args;
            checkHr(m_device->CreateCommandSignature(&d, m_rootSignature.Get(), IID_PPV_ARGS(&m_sigDispatchMesh)), "CommandSignature(DispatchMesh)");
        }
    }

    // =================================================================================
    // Frames
    // =================================================================================
    void GfxDevice::waitForFrameSlot()
    {
        const u32 slot = frameSlot();
        for (u32 q = 0; q < kQueueCount; ++q)
        {
            m_queues[q]->cpuWait(m_frameFences[slot][q]);
        }
    }

    void GfxDevice::beginFrame()
    {
        const u32 slot = frameSlot();
        waitForFrameSlot();

        processDeferredReleases(false);
        m_vram.update(m_memory, m_frameIndex);
        m_frameUploadOffset.store(0, std::memory_order_relaxed);
        std::erase_if(m_moreUpload[slot], [](const UploadBlock& b) { return b.used == 0; });  // the GPU is done with this slot
        for (UploadBlock& b : m_moreUpload[slot]) b.used = 0;
        m_resourceHeap.beginFrame(slot);
        m_profiler->beginFrame(slot);
        m_uploads->reclaim();
        {   // T17.5: blocking on in-flight uploads is a CPU frame hitch — attribute it
            ACH_PROFILE_SCOPE("Upload sync (GPU wait)");
            syncUploads();
        }
    }

    void GfxDevice::endFrame()
    {
        const u32 slot = frameSlot();
        (void)m_uploads->flush();
        m_profiler->endFrame();
        for (u32 q = 0; q < kQueueCount; ++q)
        {
            m_frameFences[slot][q] = m_queues[q]->signal().value;
        }
        if (m_infoQueue) pollDebugMessages();
        ++m_frameIndex;
        if (m_firstFrame == ~0ull && !m_loading)
        {
            m_firstFrame = m_frameIndex - 1;
            FILETIME created{}, unused{}, now{};
            GetProcessTimes(GetCurrentProcess(), &created, &unused, &unused, &unused);
            GetSystemTimeAsFileTime(&now);
            const auto ticks = [](FILETIME f) { return (static_cast<u64>(f.dwHighDateTime) << 32) | f.dwLowDateTime; };
            GFX_LOG_INFO("First frame submitted {:.0f} ms after process start (PSO warm-up hits {}, pipelines {}).",
                static_cast<f64>(ticks(now) - ticks(created)) / 1e4, m_pipelines->warmHits(), m_pipelines->pipelineCount());
            m_pipelines->endStartup();
        }
    }

    void GfxDevice::syncUploads()
    {
        const SyncPoint sp = m_uploads->flush();
        if (sp.isValid())
        {
            graphicsQueue().waitFor(sp);
            computeQueue().waitFor(sp);
        }
    }

    void GfxDevice::waitIdle()
    {
        if (m_uploads) (void)m_uploads->flush();
        for (auto& q : m_queues)
        {
            if (q) q->waitIdle();
        }
        processDeferredReleases(true);
    }

    TransientAllocation GfxDevice::allocateFrameMemory(u64 size, u64 alignment)
    {
        // Alignment is applied to the *buffer-global* offset so structured views with any
        // stride (FirstElement = offset / stride) stay exact.
        const u64 base = static_cast<u64>(frameSlot()) * m_desc.frameUploadSize;
        u64 cur = m_frameUploadOffset.load(std::memory_order_relaxed);
        u64 aligned;
        do
        {
            aligned = ((base + cur + alignment - 1) / alignment) * alignment - base;
            if (aligned + size > m_desc.frameUploadSize) return moreFrameMemory(size, alignment);
        } while (!m_frameUploadOffset.compare_exchange_weak(cur, aligned + size, std::memory_order_relaxed));

        const u64 offset = base + aligned;
        return TransientAllocation{ m_frameUploadCpu + offset, m_frameUploadGpu + offset, m_frameUploadBuffer.Get(), offset, size };
    }

    TransientAllocation GfxDevice::moreFrameMemory(u64 size, u64 alignment)
    {
        std::scoped_lock lock(m_moreUploadMutex);
        std::vector<UploadBlock>& blocks = m_moreUpload[frameSlot()];
        const auto from = [&](UploadBlock& b) -> std::optional<TransientAllocation> {
            const u64 at = ((b.used + alignment - 1) / alignment) * alignment;
            if (at + size > b.size) return std::nullopt;
            b.used = at + size;
            return TransientAllocation{ b.cpu + at, b.gpu + at, b.buffer.Get(), at, size };
        };
        for (UploadBlock& b : blocks) if (const auto a = from(b)) return *a;
        UploadBlock b;
        b.size = (std::max)(m_desc.frameUploadSize, (size + 0xFFFF) / 0x10000 * 0x10000);
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = D3D12_HEAP_TYPE_UPLOAD;
        const auto bd = bufferDesc(b.size);
        checkHr(m_device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&b.buffer)), "CreateCommittedResource(more FrameUpload)");
        setDebugName(b.buffer.Get(), "Acheron_FrameUploadMemory_More");
        const D3D12_RANGE none{ 0, 0 };
        checkHr(b.buffer->Map(0, &none, reinterpret_cast<void**>(&b.cpu)), "Map(more FrameUpload)");
        b.gpu = b.buffer->GetGPUVirtualAddress();
        GFX_LOG_INFO("A frame needs more than its {} MiB of upload memory: {} MiB more.", m_desc.frameUploadSize >> 20, b.size >> 20);
        blocks.push_back(std::move(b));
        return *from(blocks.back());
    }

    u32 GfxDevice::createTransientSrv(const TransientAllocation& a, u32 stride, u32 count)
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC s{};
        s.ViewDimension           = D3D12_SRV_DIMENSION_BUFFER;
        s.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        if (stride > 0)
        {
            s.Format                     = DXGI_FORMAT_UNKNOWN;
            s.Buffer.FirstElement        = a.offset / stride;
            s.Buffer.NumElements         = (std::max)(count, 1u);
            s.Buffer.StructureByteStride = stride;
        }
        else
        {
            s.Format             = DXGI_FORMAT_R32_TYPELESS;
            s.Buffer.FirstElement = a.offset / 4;
            s.Buffer.NumElements = (std::max)(count, 1u);
            s.Buffer.Flags       = D3D12_BUFFER_SRV_FLAG_RAW;
        }
        const u32 idx = m_resourceHeap.allocateTransient(1);
        m_device->CreateShaderResourceView(a.resource, &s, m_resourceHeap.cpu(idx));
        return idx;
    }

    // =================================================================================
    // Resources
    // =================================================================================
    BufferHandle GfxDevice::createBuffer(const BufferDesc& desc, const void* initialData)
    {
        Buffer b{};
        b.desc = desc;
        if (any(desc.usage & BufferUsage::Constant)) b.desc.size = alignUp(desc.size, 256);
        if (b.desc.size == 0) b.desc.size = 4;

        const D3D12_RESOURCE_DESC rd = describeBuffer(b.desc);

        switch (desc.memory)
        {
            case MemoryType::GpuOnly:
            {
                const D3D12_RESOURCE_STATES initial = any(desc.usage & BufferUsage::AccelerationStructure)
                    ? D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE
                    : D3D12_RESOURCE_STATE_COMMON;
                m_memory.createResource(rd, initial, nullptr, desc.name, b.resource, b.allocation);
                b.state = initial;
                break;
            }
            case MemoryType::Upload:
            case MemoryType::Readback:
            {
                const bool upload = desc.memory == MemoryType::Upload;
                const auto hp = heapProperties(upload ? D3D12_HEAP_TYPE_UPLOAD : D3D12_HEAP_TYPE_READBACK);
                b.state = upload ? D3D12_RESOURCE_STATE_GENERIC_READ : D3D12_RESOURCE_STATE_COPY_DEST;
                checkHr(m_device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, b.state, nullptr,
                    IID_PPV_ARGS(&b.resource)), "CreateCommittedResource(upload/readback buffer)");
                setDebugName(b.resource.Get(), desc.name);
                const D3D12_RANGE none{ 0, 0 };
                checkHr(b.resource->Map(0, upload ? &none : nullptr, reinterpret_cast<void**>(&b.mapped)), "Map(buffer)");
                b.allocation = GpuAllocation{};
                break;
            }
        }

        b.gpuAddress = b.resource->GetGPUVirtualAddress();
        createViews(b);

        const BufferHandle h = m_buffers.create(std::move(b));
        if (initialData)
        {
            Buffer& stored = get(h);
            if (stored.mapped) std::memcpy(stored.mapped, initialData, static_cast<usize>(desc.size));
            else               m_uploads->uploadBuffer(stored, 0, initialData, desc.size);
        }
        return h;
    }

    void GfxDevice::createViews(Buffer& b)
    {
        const BufferDesc& d = b.desc;
        const bool structured = d.stride > 0;

        if (any(d.usage & BufferUsage::AccelerationStructure))
        {
            D3D12_SHADER_RESOURCE_VIEW_DESC s{};
            s.ViewDimension                            = D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE;
            s.Shader4ComponentMapping                  = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            s.RaytracingAccelerationStructure.Location = b.gpuAddress;
            b.srv = m_resourceHeap.allocate();
            m_device->CreateShaderResourceView(nullptr, &s, m_resourceHeap.cpu(b.srv));
            return;
        }

        if (any(d.usage & BufferUsage::ShaderResource) && d.memory != MemoryType::Readback)
        {
            D3D12_SHADER_RESOURCE_VIEW_DESC s{};
            s.ViewDimension           = D3D12_SRV_DIMENSION_BUFFER;
            s.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            if (structured)
            {
                s.Format                     = DXGI_FORMAT_UNKNOWN;
                s.Buffer.NumElements         = static_cast<UINT>(d.size / d.stride);
                s.Buffer.StructureByteStride = d.stride;
            }
            else
            {
                s.Format             = DXGI_FORMAT_R32_TYPELESS;
                s.Buffer.NumElements = static_cast<UINT>(d.size / 4);
                s.Buffer.Flags       = D3D12_BUFFER_SRV_FLAG_RAW;
            }
            b.srv = m_resourceHeap.allocate();
            m_device->CreateShaderResourceView(b.resource.Get(), &s, m_resourceHeap.cpu(b.srv));
        }

        if (any(d.usage & BufferUsage::UnorderedAccess) && d.memory == MemoryType::GpuOnly)
        {
            D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
            u.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
            if (structured)
            {
                u.Format                     = DXGI_FORMAT_UNKNOWN;
                u.Buffer.NumElements         = static_cast<UINT>(d.size / d.stride);
                u.Buffer.StructureByteStride = d.stride;
            }
            else
            {
                u.Format             = DXGI_FORMAT_R32_TYPELESS;
                u.Buffer.NumElements = static_cast<UINT>(d.size / 4);
                u.Buffer.Flags       = D3D12_BUFFER_UAV_FLAG_RAW;
            }
            b.uav = m_resourceHeap.allocate();
            m_device->CreateUnorderedAccessView(b.resource.Get(), nullptr, &u, m_resourceHeap.cpu(b.uav));
        }

        if (any(d.usage & BufferUsage::Constant))
        {
            D3D12_CONSTANT_BUFFER_VIEW_DESC c{};
            c.BufferLocation = b.gpuAddress;
            c.SizeInBytes    = static_cast<UINT>(alignUp(d.size, 256));
            b.cbv = m_resourceHeap.allocate();
            m_device->CreateConstantBufferView(&c, m_resourceHeap.cpu(b.cbv));
        }
    }

    TextureHandle GfxDevice::createTexture(const TextureDesc& desc)
    {
        Texture t{};
        t.desc = desc;
        if (t.desc.mipLevels == 0)
        {
            t.desc.mipLevels = TextureDesc::fullMipCount(desc.width, desc.height,
                desc.dimension == TextureDimension::Texture3D ? desc.depthOrArraySize : 1);
        }

        D3D12_CLEAR_VALUE clear{};
        bool hasClear = false;
        const D3D12_RESOURCE_DESC rd = describeTexture(t.desc, clear, hasClear);
        const D3D12_CLEAR_VALUE* clearPtr = hasClear ? &clear : nullptr;

        m_memory.createResource(rd, D3D12_RESOURCE_STATE_COMMON, clearPtr, desc.name, t.resource, t.allocation);
        t.state = D3D12_RESOURCE_STATE_COMMON;
        t.needsInit = any(desc.usage & (TextureUsage::RenderTarget | TextureUsage::DepthStencil));
        createViews(t);
        return m_textures.create(std::move(t));
    }

    TextureHandle GfxDevice::registerExternalTexture(ComPtr<ID3D12Resource> resource, const TextureDesc& desc, D3D12_RESOURCE_STATES state)
    {
        Texture t{};
        t.desc         = desc;
        t.resource     = std::move(resource);
        t.state        = state;
        t.ownsResource = false;
        createViews(t);
        return m_textures.create(std::move(t));
    }

    void GfxDevice::createViews(Texture& t)
    {
        const TextureDesc& d = t.desc;
        const bool isDepth = isDepthFormat(d.format);
        const bool isArray = d.dimension == TextureDimension::Texture2D && d.depthOrArraySize > 1;
        const bool isCube  = d.dimension == TextureDimension::TextureCube;
        const bool is3D    = d.dimension == TextureDimension::Texture3D;
        const bool msaa    = d.sampleCount > 1;

        auto makeSrv = [&](u32 mostDetailedMip, u32 mipCount) {
            D3D12_SHADER_RESOURCE_VIEW_DESC s{};
            s.Format                  = isDepth ? depthSrvFormat(d.format) : d.format;
            s.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            if (is3D)
            {
                s.ViewDimension             = D3D12_SRV_DIMENSION_TEXTURE3D;
                s.Texture3D.MostDetailedMip = mostDetailedMip;
                s.Texture3D.MipLevels       = mipCount;
            }
            else if (isCube)
            {
                if (d.depthOrArraySize > 6)
                {
                    s.ViewDimension                 = D3D12_SRV_DIMENSION_TEXTURECUBEARRAY;
                    s.TextureCubeArray.MostDetailedMip = mostDetailedMip;
                    s.TextureCubeArray.MipLevels    = mipCount;
                    s.TextureCubeArray.NumCubes     = d.depthOrArraySize / 6;
                }
                else
                {
                    s.ViewDimension               = D3D12_SRV_DIMENSION_TEXTURECUBE;
                    s.TextureCube.MostDetailedMip = mostDetailedMip;
                    s.TextureCube.MipLevels       = mipCount;
                }
            }
            else if (msaa)
            {
                s.ViewDimension = isArray ? D3D12_SRV_DIMENSION_TEXTURE2DMSARRAY : D3D12_SRV_DIMENSION_TEXTURE2DMS;
                if (isArray) s.Texture2DMSArray.ArraySize = d.depthOrArraySize;
            }
            else if (isArray)
            {
                s.ViewDimension                    = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
                s.Texture2DArray.MostDetailedMip   = mostDetailedMip;
                s.Texture2DArray.MipLevels         = mipCount;
                s.Texture2DArray.ArraySize         = d.depthOrArraySize;
            }
            else
            {
                s.ViewDimension             = D3D12_SRV_DIMENSION_TEXTURE2D;
                s.Texture2D.MostDetailedMip = mostDetailedMip;
                s.Texture2D.MipLevels       = mipCount;
            }
            const u32 idx = m_resourceHeap.allocate();
            m_device->CreateShaderResourceView(t.resource.Get(), &s, m_resourceHeap.cpu(idx));
            return idx;
        };

        if (any(d.usage & TextureUsage::ShaderResource))
        {
            t.srv = makeSrv(0, d.mipLevels);
            if (d.mipLevels > 1 && any(d.usage & TextureUsage::UnorderedAccess))
            {
                t.mipSrvs.resize(d.mipLevels);
                for (u32 m = 0; m < d.mipLevels; ++m) t.mipSrvs[m] = makeSrv(m, 1);
            }
        }

        if (any(d.usage & TextureUsage::UnorderedAccess))
        {
            t.mipUavs.resize(d.mipLevels);
            for (u32 m = 0; m < d.mipLevels; ++m)
            {
                D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
                u.Format = linearFormat(d.format);
                if (is3D)
                {
                    u.ViewDimension      = D3D12_UAV_DIMENSION_TEXTURE3D;
                    u.Texture3D.MipSlice = m;
                    u.Texture3D.WSize    = static_cast<UINT>(-1);
                }
                else if (isArray || isCube)
                {
                    u.ViewDimension            = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
                    u.Texture2DArray.MipSlice  = m;
                    u.Texture2DArray.ArraySize = d.depthOrArraySize;
                }
                else
                {
                    u.ViewDimension      = D3D12_UAV_DIMENSION_TEXTURE2D;
                    u.Texture2D.MipSlice = m;
                }
                t.mipUavs[m] = m_resourceHeap.allocate();
                m_device->CreateUnorderedAccessView(t.resource.Get(), nullptr, &u, m_resourceHeap.cpu(t.mipUavs[m]));
            }
        }

        if (any(d.usage & TextureUsage::RenderTarget))
        {
            t.rtvs.resize(d.mipLevels);
            for (u32 m = 0; m < d.mipLevels; ++m)
            {
                D3D12_RENDER_TARGET_VIEW_DESC r{};
                r.Format = d.format;
                if (is3D)
                {
                    r.ViewDimension      = D3D12_RTV_DIMENSION_TEXTURE3D;
                    r.Texture3D.MipSlice = m;
                    r.Texture3D.WSize    = static_cast<UINT>(-1);
                }
                else if (msaa)
                {
                    r.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2DMS;
                }
                else if (isArray || isCube)
                {
                    r.ViewDimension            = D3D12_RTV_DIMENSION_TEXTURE2DARRAY;
                    r.Texture2DArray.MipSlice  = m;
                    r.Texture2DArray.ArraySize = d.depthOrArraySize;
                }
                else
                {
                    r.ViewDimension      = D3D12_RTV_DIMENSION_TEXTURE2D;
                    r.Texture2D.MipSlice = m;
                }
                const u32 idx = m_rtvHeap.allocate();
                t.rtvs[m] = m_rtvHeap.cpu(idx);
                m_device->CreateRenderTargetView(t.resource.Get(), &r, t.rtvs[m]);
            }
        }

        if (any(d.usage & TextureUsage::DepthStencil))
        {
            for (u32 readOnly = 0; readOnly < 2; ++readOnly)
            {
                D3D12_DEPTH_STENCIL_VIEW_DESC v{};
                v.Format = d.format;
                if (msaa)
                {
                    v.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DMS;
                }
                else if (isArray || isCube)
                {
                    v.ViewDimension            = D3D12_DSV_DIMENSION_TEXTURE2DARRAY;
                    v.Texture2DArray.ArraySize = d.depthOrArraySize;
                }
                else
                {
                    v.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
                }
                if (readOnly)
                {
                    v.Flags = D3D12_DSV_FLAG_READ_ONLY_DEPTH;
                    if (hasStencil(d.format)) v.Flags |= D3D12_DSV_FLAG_READ_ONLY_STENCIL;
                }
                const u32 idx = m_dsvHeap.allocate();
                const D3D12_CPU_DESCRIPTOR_HANDLE h = m_dsvHeap.cpu(idx);
                m_device->CreateDepthStencilView(t.resource.Get(), &v, h);
                (readOnly ? t.dsvReadOnly : t.dsv) = h;
            }
        }
    }

    void GfxDevice::releaseViewsNow(Texture& t)
    {
        if (t.srv != kInvalidIndex) m_resourceHeap.free(t.srv);
        for (u32 i : t.mipSrvs) m_resourceHeap.free(i);
        for (u32 i : t.mipUavs) m_resourceHeap.free(i);
        for (auto h : t.rtvs) m_rtvHeap.free(m_rtvHeap.indexOf(h));
        if (t.dsv.ptr) m_dsvHeap.free(m_dsvHeap.indexOf(t.dsv));
        if (t.dsvReadOnly.ptr) m_dsvHeap.free(m_dsvHeap.indexOf(t.dsvReadOnly));
        t.srv = kInvalidIndex;
        t.mipSrvs.clear();
        t.mipUavs.clear();
        t.rtvs.clear();
        t.dsv = t.dsvReadOnly = {};
    }

    void GfxDevice::releaseViewsNow(Buffer& b)
    {
        if (b.srv != kInvalidIndex) m_resourceHeap.free(b.srv);
        if (b.uav != kInvalidIndex) m_resourceHeap.free(b.uav);
        if (b.cbv != kInvalidIndex) m_resourceHeap.free(b.cbv);
        b.srv = b.uav = b.cbv = kInvalidIndex;
    }

    Buffer& GfxDevice::get(BufferHandle h)
    {
        Buffer* b = m_buffers.get(h);
        if (!b) throw EngineException("Invalid or stale BufferHandle");
        return *b;
    }

    Texture& GfxDevice::get(TextureHandle h)
    {
        Texture* t = m_textures.get(h);
        if (!t) throw EngineException("Invalid or stale TextureHandle");
        return *t;
    }

    void GfxDevice::destroy(BufferHandle h)
    {
        if (auto b = m_buffers.release(h)) deferReleaseBuffer(std::move(*b));
    }

    void GfxDevice::destroy(TextureHandle h)
    {
        if (auto t = m_textures.release(h)) deferReleaseTexture(std::move(*t));
    }

    void GfxDevice::destroyImmediate(TextureHandle h)
    {
        if (auto t = m_textures.release(h))
        {
            releaseViewsNow(*t);
            t->resource.Reset();
            if (t->allocation.isPlaced() || t->allocation.dedicated) m_memory.free(t->allocation);
        }
    }

    void GfxDevice::deferReleaseBuffer(Buffer&& b)
    {
        DeferredRelease r{};
        r.frame = m_frameIndex;
        if (b.mapped && b.resource) b.resource->Unmap(0, nullptr);
        r.object = b.resource;
        if (b.allocation.isPlaced() || b.allocation.dedicated)
        {
            r.allocation    = b.allocation;
            r.hasAllocation = true;
        }
        for (u32 i : { b.srv, b.uav, b.cbv })
        {
            if (i != kInvalidIndex) r.bindless.push_back(i);
        }
        enqueueRelease(std::move(r));
    }

    void GfxDevice::deferReleaseTexture(Texture&& t)
    {
        DeferredRelease r{};
        r.frame  = m_frameIndex;
        r.object = t.resource;
        if (t.allocation.isPlaced() || t.allocation.dedicated)
        {
            r.allocation    = t.allocation;
            r.hasAllocation = true;
        }
        if (t.srv != kInvalidIndex) r.bindless.push_back(t.srv);
        r.bindless.insert(r.bindless.end(), t.mipSrvs.begin(), t.mipSrvs.end());
        r.bindless.insert(r.bindless.end(), t.mipUavs.begin(), t.mipUavs.end());
        for (auto h : t.rtvs) r.rtvs.push_back(m_rtvHeap.indexOf(h));
        if (t.dsv.ptr) r.dsvs.push_back(m_dsvHeap.indexOf(t.dsv));
        if (t.dsvReadOnly.ptr) r.dsvs.push_back(m_dsvHeap.indexOf(t.dsvReadOnly));
        enqueueRelease(std::move(r));
    }

    void GfxDevice::deferRelease(ComPtr<IUnknown> object)
    {
        DeferredRelease r{};
        r.frame  = m_frameIndex;
        r.object = std::move(object);
        enqueueRelease(std::move(r));
    }

    void GfxDevice::deferRelease(ComPtr<IUnknown> object, const GpuAllocation& allocation)
    {
        DeferredRelease r{};
        r.frame         = m_frameIndex;
        r.object        = std::move(object);
        r.allocation    = allocation;
        r.hasAllocation = allocation.isPlaced() || allocation.dedicated;
        enqueueRelease(std::move(r));
    }

    void GfxDevice::deferReleaseBindless(u32 index)
    {
        DeferredRelease r{};
        r.frame = m_frameIndex;
        r.bindless.push_back(index);
        enqueueRelease(std::move(r));
    }

    void GfxDevice::enqueueRelease(DeferredRelease&& r)
    {
        std::scoped_lock lock(m_releaseMutex);
        m_releases.push_back(std::move(r));
    }

    void GfxDevice::processDeferredReleases(bool force)
    {
        std::vector<DeferredRelease> ready;
        {
            std::scoped_lock lock(m_releaseMutex);
            auto it = std::stable_partition(m_releases.begin(), m_releases.end(), [&](const DeferredRelease& r) {
                // Frame F's GPU work is known complete once beginFrame(F + N) waited on its slot.
                return !(force || r.frame + kMaxFramesInFlight <= m_frameIndex);
            });
            ready.assign(std::make_move_iterator(it), std::make_move_iterator(m_releases.end()));
            m_releases.erase(it, m_releases.end());
        }
        for (DeferredRelease& r : ready)
        {
            for (u32 i : r.bindless) m_resourceHeap.free(i);
            for (u32 i : r.rtvs) m_rtvHeap.free(i);
            for (u32 i : r.dsvs) m_dsvHeap.free(i);
            r.object.Reset();
            if (r.hasAllocation) m_memory.free(r.allocation);
        }
    }

    // =================================================================================
    // Diagnostics
    // =================================================================================
    u32 GfxDevice::pollDebugMessages()
    {
        if (!m_infoQueue) return 0;
        u32 errors = 0;
        const UINT64 count = m_infoQueue->GetNumStoredMessages();
        for (UINT64 i = 0; i < count; ++i)
        {
            SIZE_T len = 0;
            if (FAILED(m_infoQueue->GetMessage(i, nullptr, &len)) || len == 0) continue;
            std::vector<u8> buf(len);
            auto* msg = reinterpret_cast<D3D12_MESSAGE*>(buf.data());
            if (FAILED(m_infoQueue->GetMessage(i, msg, &len))) continue;
            if (msg->Severity <= D3D12_MESSAGE_SEVERITY_ERROR)
            {
                ++errors;
                ACH_LOG_ERROR("D3D12", "{}", msg->pDescription);
            }
            else if (msg->Severity == D3D12_MESSAGE_SEVERITY_WARNING)
            {
                ACH_LOG_WARN("D3D12", "{}", msg->pDescription);
            }
        }
        m_infoQueue->ClearStoredMessages();
        m_validationErrors += errors;
        return errors;
    }

    void GfxDevice::reportDeviceRemoved()
    {
        static std::atomic<bool> reported{ false };
        if (reported.exchange(true)) return;

        const HRESULT reason = m_device ? m_device->GetDeviceRemovedReason() : E_FAIL;
        ACH_LOG_CRIT("Gfx", "GPU device removed. Reason: {}", hrToString(reason));
        if (!m_dredEnabled) return;

        ComPtr<ID3D12DeviceRemovedExtendedData> dred;
        if (FAILED(m_device.As(&dred))) return;

        D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT crumbs{};
        if (SUCCEEDED(dred->GetAutoBreadcrumbsOutput(&crumbs)))
        {
            for (const D3D12_AUTO_BREADCRUMB_NODE* n = crumbs.pHeadAutoBreadcrumbNode; n; n = n->pNext)
            {
                const u32 done  = n->pLastBreadcrumbValue ? *n->pLastBreadcrumbValue : 0;
                const u32 total = n->BreadcrumbCount;
                if (done >= total) continue;  // this list finished — not the culprit
                ACH_LOG_CRIT("DRED", "Incomplete command list '{}' on queue '{}': {}/{} ops completed. Next op id: {}",
                    narrow(n->pCommandListDebugNameW), narrow(n->pCommandQueueDebugNameW), done, total,
                    (n->pCommandHistory && done < total) ? static_cast<int>(n->pCommandHistory[done]) : -1);
            }
        }

        D3D12_DRED_PAGE_FAULT_OUTPUT fault{};
        if (SUCCEEDED(dred->GetPageFaultAllocationOutput(&fault)) && fault.PageFaultVA != 0)
        {
            ACH_LOG_CRIT("DRED", "Page fault at GPU VA 0x{:016X}", static_cast<u64>(fault.PageFaultVA));
            for (const D3D12_DRED_ALLOCATION_NODE* a = fault.pHeadExistingAllocationNode; a; a = a->pNext)
            {
                ACH_LOG_CRIT("DRED", "  live allocation near fault: {}", narrow(a->ObjectNameW));
            }
            for (const D3D12_DRED_ALLOCATION_NODE* a = fault.pHeadRecentFreedAllocationNode; a; a = a->pNext)
            {
                ACH_LOG_CRIT("DRED", "  recently freed allocation: {} (use-after-free?)", narrow(a->ObjectNameW));
            }
        }
    }
}
