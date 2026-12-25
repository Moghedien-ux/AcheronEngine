#include <Acheron/Renderer/SceneRenderer.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Core/Profiler.h>
#include <Acheron/ECS/Components.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace acheron
{
    namespace
    {
        constexpr u32 kMatFlagSkinned        = 1u;
        constexpr u32 kMatFlagTerrainSplat   = 2u;
        constexpr u32 kMatFlagWater          = 4u;
        constexpr u32 kMatFlagFoliageWind    = 8u;
        constexpr u32 kMatFlagInstanced      = 16u;
        constexpr u32 kMatFlagShadingToon    = 32u;
        constexpr u32 kMatFlagShadingFoliage = 64u;
        constexpr u32 kMatFlagShadingUnlit   = 128u;

        struct alignas(16) FrameCBData
        {
            Mat4 view;
            Mat4 proj;
            Mat4 viewProj;
            Mat4 invViewProj;
            Mat4 cascadeViewProj[4];

            Vec4 cascadeSplits;
            Vec4 cameraPosAndTime;
            Vec4 sunDirAndIntensity;
            Vec4 sunColorAndShadowBias;
            Vec4 skyZenithAndAmbient;
            Vec4 skyHorizonAndFogStart;
            Vec4 groundColorAndFogDens;
            Vec4 shadowParams;
            Vec4 cloudAndWindParams;
            u32  lightMeta[4];
            Vec4 weatherParams;
            Vec4 snowTrailBounds;
            Vec4 playerPosAndRadius;
        };

        struct alignas(16) SnowTrailCBData
        {
            Vec4 bounds;
            Vec4 stampParams;
            Vec4 stamps[8];
        };

        struct alignas(16) DecalCBData
        {
            Mat4 viewProj;
            Mat4 invViewProj;
            Mat4 decalWorld;
            Mat4 decalInvWorld;
            Vec4 colorAndOpacity;
            Vec4 emissiveAndKind;
            Vec4 screenSizeAndTime;
        };

        struct alignas(16) GpuGrassBlade
        {
            Vec4 posAndHeight;
            Vec4 dirAndTint;
        };

        struct alignas(16) VolumetricFogCBData
        {
            Mat4 invViewProj;
            Mat4 cascadeViewProj[4];
            Vec4 cascadeSplits;
            Vec4 cameraPosAndTime;
            Vec4 sunDirAndIntensity;
            Vec4 sunColorAndAniso;
            Vec4 volParams;
            Vec4 ambientFogAndLightCnt;
            Vec4 texSizeAndInv;
        };

        struct alignas(16) TaaCBData
        {
            Mat4 invViewProj;
            Mat4 prevViewProj;
            Vec4 screenSizeAndInv;
            Vec4 taaParams;
        };

        struct alignas(16) DeferredParamsCBData
        {
            Vec4 dxrWeights;        // rtShadowStr, rtAoStr, rtBounceStr, rtReflStr
            Vec4 screenAndContact;  // invW, invH, contactShadowStr, ssaoStr
            Vec4 sunScreenAndDebug; // sunUvX, sunUvY, debugViewMode, weatherWetness
            Vec4 interiorGiParams;  // interiorSkyOcclusion, localShadowStr, localBounceStr, localTileCount
        };

        struct alignas(16) SssCBData
        {
            Vec4 texSizeAndStrength; // w, h, sssStrength, sssWorldRadius
            Vec4 projParams;         // proj[2][2], proj[3][2], fovScale, axis
        };

        struct alignas(16) HairSimCBData
        {
            Mat4 headWorld;
            Vec4 simParams;          // dt, elapsedTime, windStrength, resetFlag
            Vec4 headSphere;         // center.xyz, radius
            Vec4 strandConfig;       // strandCount, segmentsPerStrand, strandLength, damping
        };

        struct alignas(16) HairRenderCBData
        {
            Vec4 rootColorAndWidth;  // rgb, baseWidth
            Vec4 tipColorAndCount;   // rgb, segmentsPerStrand
            Vec4 hairShadingParams;  // primaryShift, secondaryShift, specPower, ambientScale
        };

        struct alignas(16) AutoExpCBData
        {
            Vec4 texSizeAndRange;    // w, h, minLogLum, invLogLumRange
            Vec4 adaptParams;        // dt, adaptUp, adaptDown, keyValue
            Vec4 clampParams;        // minExp, maxExp, lowPct, highPct
        };

        struct alignas(16) BokehDofCBData
        {
            Vec4 texSizeAndFocus;    // w, h, focusDistMeters, apertureScale
            Vec4 projAndLimits;      // proj[2][2], proj[3][2], maxBlurPx, focusRangeMeters
        };

        struct alignas(16) StormWallCBData
        {
            Mat4 viewProj;
            Vec4 centerAndRadius;
            Vec4 colorAndTime;
            Vec4 heightAndIntensity;
        };

        constexpr f32 kHalton2[16] = {
            0.500000f, 0.250000f, 0.750000f, 0.125000f, 0.625000f, 0.375000f, 0.875000f, 0.062500f,
            0.562500f, 0.312500f, 0.812500f, 0.187500f, 0.687500f, 0.437500f, 0.937500f, 0.031250f
        };
        constexpr f32 kHalton3[16] = {
            0.333333f, 0.666667f, 0.111111f, 0.444444f, 0.777778f, 0.222222f, 0.555556f, 0.888889f,
            0.037037f, 0.370370f, 0.703704f, 0.148148f, 0.481481f, 0.814815f, 0.259259f, 0.592593f
        };

        struct alignas(16) ShadowCBData
        {
            Mat4 lightViewProj;
            Vec4 timeAndWind;
        };

        struct alignas(16) ObjectCBData
        {
            Mat4 world;
            Mat4 normalMatrix;

            Vec4 baseColor;
            Vec4 pbrParams;
            Vec4 emissiveAndStrength;
            Vec4 uvAndSelection;
            Vec4 clearcoatAndUvOffset;
            Vec4 specialParams;
            u32  textureIndices[4];
            Vec4 styleParams0; // toonSteps, toonSmoothness, rimStrength, foliageTranslucency
            Vec4 styleParams1; // outlineColor.rgb, outlineWidth
        };

        struct alignas(16) ParticleCBData
        {
            Mat4 viewProj;
            Vec4 camRight;
            Vec4 camUp;
        };

        struct alignas(16) IblCBData
        {
            Vec4 sunDirAndIntensity;
            Vec4 sunColorAndTime;
            Vec4 skyZenithAndCoverage;
            Vec4 skyHorizonAndSpeed;
            Vec4 groundColorAndDim;
            u32  texDims[4];
        };

        struct alignas(16) RtGiCBData
        {
            Mat4 invViewProj;
            Mat4 viewProj;
            Vec4 cameraPosAndTime;
            Vec4 sunDirAndSoftness;
            Vec4 rtParams;
            Vec4 texSizeAndStep;
            Vec4 localLightPosAndRange;
        };

        struct alignas(16) SsaoCBData
        {
            Mat4 invProj;
            Vec4 texSizeAndRadius;
            Vec4 blurDirAndDepth;
        };

        struct BloomConstants
        {
            f32 invDstX, invDstY;
            f32 threshold, softKnee;
            f32 dirX, dirY;
            f32 radius, pad;
        };

        struct alignas(16) PostProcessCBData
        {
            f32 exposure;
            f32 bloomIntensity;
            f32 vignetteStrength;
            f32 gamma;

            u32 tonemapMode;
            f32 chromaticAberration;
            f32 contrast;
            f32 saturation;

            f32 invScreenX;
            f32 invScreenY;
            f32 fxaaEnabled;
            f32 ssaoStrength;

            f32 sunScreenX;
            f32 sunScreenY;
            f32 godRayIntensity;
            f32 dofStrength;

            f32 dofFocusDepth;
            f32 colorTemperature;
            u32 debugViewMode;
            f32 casSharpening;

            f32 rtShadowStrength;
            f32 rtAoStrength;
            f32 rtBounceStrength;
            f32 volFogStrength;

            f32 rtReflStrength;
            f32 contactShadowStr;
            f32 weatherWetness;
            f32 terrorPulse;

            f32 autoExposureEnable;
            f32 underwaterWeight;
            f32 elapsedTime;
            f32 pad0;
        };

        const D3D12_INPUT_ELEMENT_DESC kMeshInputLayout[] = {
            { "POSITION",     0, DXGI_FORMAT_R32G32B32_FLOAT,    0, offsetof(Vertex, position),    D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            { "NORMAL",       0, DXGI_FORMAT_R32G32B32_FLOAT,    0, offsetof(Vertex, normal),      D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            { "TANGENT",      0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Vertex, tangent),     D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            { "TEXCOORD",     0, DXGI_FORMAT_R32G32_FLOAT,       0, offsetof(Vertex, texCoord),    D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            { "COLOR",        0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Vertex, color),       D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            { "BLENDINDICES", 0, DXGI_FORMAT_R32G32B32A32_UINT,  0, offsetof(Vertex, boneIndices), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            { "BLENDWEIGHT",  0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Vertex, boneWeights), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 }
        };

        const D3D12_INPUT_ELEMENT_DESC kDebugLineInputLayout[] = {
            { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    0, offsetof(DebugLineVertex, position), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
            { "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(DebugLineVertex, color),    D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 }
        };

        D3D12_STATIC_SAMPLER_DESC makeStaticSampler(
            u32 shaderReg,
            D3D12_FILTER filter,
            D3D12_TEXTURE_ADDRESS_MODE addr,
            D3D12_SHADER_VISIBILITY vis = D3D12_SHADER_VISIBILITY_PIXEL,
            u32 maxAniso = 1,
            D3D12_COMPARISON_FUNC cmp = D3D12_COMPARISON_FUNC_NEVER) noexcept
        {
            D3D12_STATIC_SAMPLER_DESC s{};
            s.Filter           = filter;
            s.AddressU         = addr;
            s.AddressV         = addr;
            s.AddressW         = addr;
            s.MipLODBias       = 0.0f;
            s.MaxAnisotropy    = maxAniso;
            s.ComparisonFunc   = cmp;
            s.BorderColor      = D3D12_STATIC_BORDER_COLOR_OPAQUE_WHITE;
            s.MinLOD           = 0.0f;
            s.MaxLOD           = D3D12_FLOAT32_MAX;
            s.ShaderRegister   = shaderReg;
            s.RegisterSpace    = 0;
            s.ShaderVisibility = vis;
            return s;
        }

        Mat4 computeCascadeLightViewProj(const Vec3& sunDir, const Vec3& focusPos, f32 orthoHalf, u32 tileRes) noexcept
        {
            const Vec3 up = (std::abs(sunDir.y) > 0.98f) ? Vec3::unitZ() : Vec3::unitY();
            const Vec3 eye = focusPos + sunDir * (orthoHalf * 2.5f + 25.0f);
            const Mat4 lightView = Mat4::lookAtLH(eye, focusPos, up);
            const Mat4 lightProj = Mat4::orthographicLH(orthoHalf * 2.0f, orthoHalf * 2.0f, 0.5f, orthoHalf * 6.5f + 60.0f);
            Mat4 vp = lightView * lightProj;

            const Vec3 originShadow = vp.transformPoint(Vec3::zero());
            const f32 halfRes = static_cast<f32>(tileRes) * 0.5f;
            const f32 tx = originShadow.x * halfRes;
            const f32 ty = originShadow.y * halfRes;
            Mat4 snap = Mat4::identity();
            snap.m._41 = (std::round(tx) - tx) / halfRes;
            snap.m._42 = (std::round(ty) - ty) / halfRes;
            return vp * snap;
        }
    }

    SceneRenderer::SceneRenderer(rhi::D3D12Device& device, rhi::D3D12SwapChain& swapChain)
        : m_device(device)
        , m_swapChain(swapChain)
        , m_cmdCtx(device)
        , m_rtScene(device)
    {
        m_uploadRing.initialize(m_device, 24ull * 1024 * 1024);

        m_opaqueItems.reserve(256);
        m_waterItems.reserve(16);
        m_refractiveItems.reserve(32);
        m_gpuInstances.reserve(512);
        m_instancedBatches.reserve(64);
        m_rtInstances.reserve(256);
        m_gpuLights.reserve(128);
        m_localShadowTiles.reserve(kMaxLocalShadowTiles);
        m_addParticles.reserve(512);
        m_alphaParticles.reserve(512);

        createRootSignatures();
        if (!compilePipelines())
        {
            throw EngineException("Initial DirectX 12 shader/PSO compilation failed.");
        }

        // Pre-Integrated IBL GPU Textures (128x128 GGX BRDF LUT + 256x128 HDR Sky Environment Map)
        m_brdfLut = rhi::GpuTexture::createRenderTarget(
            m_device, 128, 128, DXGI_FORMAT_R16G16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 1.0f }, true, L"Acheron_BrdfLut");
        m_envMap = rhi::GpuTexture::createRenderTarget(
            m_device, 256, 128, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.15f, 0.25f, 0.45f, 1.0f }, true, L"Acheron_SkyEnvMap");

        // Persistent 512x512 R16F Real-Time Deformable Snow/Mud Trail Map
        m_snowTrailMap = rhi::GpuTexture::createRenderTarget(
            m_device, 512, 512, DXGI_FORMAT_R16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 0.0f }, true, L"Acheron_SnowTrailMap");

        m_shadowMap = rhi::GpuTexture::createDepthStencil(
            m_device, kShadowMapSize, kShadowMapSize,
            DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_R32_FLOAT,
            L"Acheron_CSMShadowAtlas");

        // 32-Tile (8x4 of 512x512) Local Point/Spot Shadow Atlas!
        m_localShadowAtlas = rhi::GpuTexture::createDepthStencil(
            m_device, kLocalShadowAtlasW, kLocalShadowAtlasH,
            DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_R32_FLOAT,
            L"Acheron_LocalShadowAtlas");

        // Persistent GPU Default-Heap UAV/SRV Buffers for Strand Hair Physics & Histogram Auto-Exposure
        auto createUavBuffer = [&](u64 byteSize, const wchar_t* name) -> rhi::ComPtr<ID3D12Resource> {
            D3D12_HEAP_PROPERTIES hp{ D3D12_HEAP_TYPE_DEFAULT };
            D3D12_RESOURCE_DESC rd{};
            rd.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
            rd.Width            = byteSize;
            rd.Height           = 1;
            rd.DepthOrArraySize = 1;
            rd.MipLevels        = 1;
            rd.SampleDesc.Count = 1;
            rd.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            rd.Flags            = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            rhi::ComPtr<ID3D12Resource> res;
            rhi::checkHr(m_device.device()->CreateCommittedResource(
                &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&res)),
                "CreateCommittedResource UAV buffer");
            res->SetName(name);
            return res;
        };
        m_hairParticleBuffer     = createUavBuffer(static_cast<u64>(kMaxHairStrands) * kHairSegments * 32ull, L"Acheron_HairParticles");
        m_autoExpHistogramBuffer = createUavBuffer(256ull, L"Acheron_AutoExpHistogram");
        m_autoExpValueBuffer     = createUavBuffer(256ull, L"Acheron_AutoExpValue");
        m_hairBufferState        = D3D12_RESOURCE_STATE_COMMON;
        m_autoExpHistState       = D3D12_RESOURCE_STATE_COMMON;
        m_autoExpValState        = D3D12_RESOURCE_STATE_COMMON;

        const auto ext = m_swapChain.extent();
        createRenderTargets(ext.width, ext.height);

        m_stats.dxrSupported = m_rtScene.isSupported();
        ACH_LOG_INFO("Renderer", "DX12 Engine 10.0 Multi-Style & Instanced Pipeline ready ({}x{}, 4-MRT Multi-ShadingModel Deferred, GPU Instancing, Stylized Outlines, RenderScale, 32-Tile Local Shadows, DXR 1.1: {}).",
            ext.width, ext.height, m_rtScene.isSupported() ? "ENABLED" : "Fallback");
    }

    SceneRenderer::~SceneRenderer()
    {
        m_cmdCtx.waitForAllFrames();
        m_device.waitForGpuIdle();
    }

    void SceneRenderer::createRootSignatures()
    {
        // 1. Shadow Depth Root Signature (supports both fast opaque & alpha-tested perforated foliage shadows!)
        {
            D3D12_DESCRIPTOR_RANGE1 bindlessRange{};
            bindlessRange.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            bindlessRange.NumDescriptors     = rhi::D3D12Device::kBindlessTextureCapacity;
            bindlessRange.BaseShaderRegister = 0;
            bindlessRange.RegisterSpace      = 1;
            bindlessRange.Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;

            D3D12_ROOT_PARAMETER1 params[5]{};
            params[0].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
            params[0].Descriptor.ShaderRegister = 0;
            params[0].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;

            params[1].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
            params[1].Descriptor.ShaderRegister = 1;
            params[1].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;

            params[2].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_SRV;
            params[2].Descriptor.ShaderRegister = 2;
            params[2].Descriptor.RegisterSpace  = 0;
            params[2].ShaderVisibility          = D3D12_SHADER_VISIBILITY_VERTEX;

            params[3].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[3].DescriptorTable.NumDescriptorRanges = 1;
            params[3].DescriptorTable.pDescriptorRanges   = &bindlessRange;
            params[3].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_PIXEL;

            params[4].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_SRV;
            params[4].Descriptor.ShaderRegister = 6; // gInstances : register(t6, space0)
            params[4].Descriptor.RegisterSpace  = 0;
            params[4].ShaderVisibility          = D3D12_SHADER_VISIBILITY_VERTEX;

            D3D12_STATIC_SAMPLER_DESC sampler = makeStaticSampler(
                0, D3D12_FILTER_ANISOTROPIC, D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_SHADER_VISIBILITY_PIXEL, 4);

            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{};
            desc.Version                    = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1.NumParameters     = _countof(params);
            desc.Desc_1_1.pParameters       = params;
            desc.Desc_1_1.NumStaticSamplers = 1;
            desc.Desc_1_1.pStaticSamplers   = &sampler;
            desc.Desc_1_1.Flags             = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
            m_shadowRS = rhi::createRootSignature(m_device.device(), desc, L"RS_ShadowDepth");
        }

        // 2. PBR Forward Root Signature (Bindless + Lights + CSM + Bones + Pre-Integrated BRDF LUT + HDR EnvMap)
        {
            D3D12_DESCRIPTOR_RANGE1 shadowRange{};
            shadowRange.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            shadowRange.NumDescriptors     = 1;
            shadowRange.BaseShaderRegister = 1;
            shadowRange.RegisterSpace      = 0;
            shadowRange.Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;

            D3D12_DESCRIPTOR_RANGE1 bindlessRange{};
            bindlessRange.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            bindlessRange.NumDescriptors     = rhi::D3D12Device::kBindlessTextureCapacity;
            bindlessRange.BaseShaderRegister = 0;
            bindlessRange.RegisterSpace      = 1;
            bindlessRange.Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;

            D3D12_DESCRIPTOR_RANGE1 brdfRange{};
            brdfRange.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            brdfRange.NumDescriptors     = 1;
            brdfRange.BaseShaderRegister = 3;
            brdfRange.RegisterSpace      = 0;
            brdfRange.Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;

            D3D12_DESCRIPTOR_RANGE1 envRange{};
            envRange.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            envRange.NumDescriptors     = 1;
            envRange.BaseShaderRegister = 4;
            envRange.RegisterSpace      = 0;
            envRange.Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;

            D3D12_DESCRIPTOR_RANGE1 snowTrailRange{};
            snowTrailRange.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            snowTrailRange.NumDescriptors     = 1;
            snowTrailRange.BaseShaderRegister = 5;
            snowTrailRange.RegisterSpace      = 0;
            snowTrailRange.Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;

            D3D12_ROOT_PARAMETER1 params[10]{};
            params[0].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
            params[0].Descriptor.ShaderRegister = 0;
            params[0].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;

            params[1].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
            params[1].Descriptor.ShaderRegister = 1;
            params[1].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;

            params[2].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_SRV;
            params[2].Descriptor.ShaderRegister = 0;
            params[2].Descriptor.RegisterSpace  = 0;
            params[2].ShaderVisibility          = D3D12_SHADER_VISIBILITY_PIXEL;

            params[3].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[3].DescriptorTable.NumDescriptorRanges = 1;
            params[3].DescriptorTable.pDescriptorRanges   = &shadowRange;
            params[3].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_PIXEL;

            params[4].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[4].DescriptorTable.NumDescriptorRanges = 1;
            params[4].DescriptorTable.pDescriptorRanges   = &bindlessRange;
            params[4].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_PIXEL;

            params[5].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_SRV;
            params[5].Descriptor.ShaderRegister = 2;
            params[5].Descriptor.RegisterSpace  = 0;
            params[5].ShaderVisibility          = D3D12_SHADER_VISIBILITY_VERTEX;

            params[6].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[6].DescriptorTable.NumDescriptorRanges = 1;
            params[6].DescriptorTable.pDescriptorRanges   = &brdfRange;
            params[6].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_PIXEL;

            params[7].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[7].DescriptorTable.NumDescriptorRanges = 1;
            params[7].DescriptorTable.pDescriptorRanges   = &envRange;
            params[7].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_PIXEL;

            params[8].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[8].DescriptorTable.NumDescriptorRanges = 1;
            params[8].DescriptorTable.pDescriptorRanges   = &snowTrailRange;
            params[8].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;

            params[9].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_SRV;
            params[9].Descriptor.ShaderRegister = 6; // gInstances : register(t6, space0)
            params[9].Descriptor.RegisterSpace  = 0;
            params[9].ShaderVisibility          = D3D12_SHADER_VISIBILITY_VERTEX;

            D3D12_STATIC_SAMPLER_DESC samplers[3] = {
                makeStaticSampler(0, D3D12_FILTER_ANISOTROPIC, D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_SHADER_VISIBILITY_PIXEL, 16),
                makeStaticSampler(1, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL),
                makeStaticSampler(2, D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_BORDER,
                                  D3D12_SHADER_VISIBILITY_PIXEL, 1, D3D12_COMPARISON_FUNC_LESS_EQUAL)
            };

            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{};
            desc.Version                    = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1.NumParameters     = _countof(params);
            desc.Desc_1_1.pParameters       = params;
            desc.Desc_1_1.NumStaticSamplers = _countof(samplers);
            desc.Desc_1_1.pStaticSamplers   = samplers;
            desc.Desc_1_1.Flags             = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
            m_pbrRS = rhi::createRootSignature(m_device.device(), desc, L"RS_PBRForward");
        }

        // 3. Sky Dome Root Signature
        {
            D3D12_ROOT_PARAMETER1 param{};
            param.ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
            param.Descriptor.ShaderRegister = 0;
            param.ShaderVisibility          = D3D12_SHADER_VISIBILITY_PIXEL;

            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{};
            desc.Version                = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1.NumParameters = 1;
            desc.Desc_1_1.pParameters   = &param;
            m_skyRS = rhi::createRootSignature(m_device.device(), desc, L"RS_SkyAtmosphere");
        }

        // 4. Ember Particle VFX Root Signature
        {
            D3D12_ROOT_PARAMETER1 params[2]{};
            params[0].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
            params[0].Descriptor.ShaderRegister = 0;
            params[0].ShaderVisibility          = D3D12_SHADER_VISIBILITY_VERTEX;

            params[1].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_SRV;
            params[1].Descriptor.ShaderRegister = 0;
            params[1].ShaderVisibility          = D3D12_SHADER_VISIBILITY_VERTEX;

            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{};
            desc.Version                = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1.NumParameters = _countof(params);
            desc.Desc_1_1.pParameters   = params;
            m_particleRS = rhi::createRootSignature(m_device.device(), desc, L"RS_EmberParticles");
        }

        // 5. Debug Lines Root Signature
        {
            D3D12_ROOT_PARAMETER1 param{};
            param.ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
            param.Descriptor.ShaderRegister = 0;
            param.ShaderVisibility          = D3D12_SHADER_VISIBILITY_VERTEX;

            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{};
            desc.Version                = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1.NumParameters = 1;
            desc.Desc_1_1.pParameters   = &param;
            desc.Desc_1_1.Flags         = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
            m_debugLineRS = rhi::createRootSignature(m_device.device(), desc, L"RS_DebugLines");
        }

        // 6. Compute Pre-Integrated IBL Root Signature (b0 CBV + u0 UAV)
        {
            D3D12_DESCRIPTOR_RANGE1 uavRange{};
            uavRange.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
            uavRange.NumDescriptors     = 1;
            uavRange.BaseShaderRegister = 0;
            uavRange.Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;

            D3D12_ROOT_PARAMETER1 params[2]{};
            params[0].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
            params[0].Descriptor.ShaderRegister = 0;
            params[0].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;

            params[1].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[1].DescriptorTable.NumDescriptorRanges = 1;
            params[1].DescriptorTable.pDescriptorRanges   = &uavRange;
            params[1].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;

            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{};
            desc.Version                = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1.NumParameters = _countof(params);
            desc.Desc_1_1.pParameters   = params;
            m_iblRS = rhi::createRootSignature(m_device.device(), desc, L"RS_IBLPrefilter");
        }

        // 7. Hardware DXR 1.1 RTGI + Roughness-Filtered Reflections RS (b0 + t0 TLAS + t1 depth + t2 gbufAlbedo + t3 env + t4 gbufNormalRough + u0 rtGi + u1 rtRefl + s0)
        {
            D3D12_DESCRIPTOR_RANGE1 srvRanges[5]{};
            for (u32 i = 0; i < 5; ++i)
            {
                srvRanges[i].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
                srvRanges[i].NumDescriptors     = 1;
                srvRanges[i].BaseShaderRegister = i;
                srvRanges[i].Flags              = (i == 0) ? D3D12_DESCRIPTOR_RANGE_FLAG_NONE : D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            }
            D3D12_DESCRIPTOR_RANGE1 uavRanges[2]{};
            for (u32 i = 0; i < 2; ++i)
            {
                uavRanges[i].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
                uavRanges[i].NumDescriptors     = 1;
                uavRanges[i].BaseShaderRegister = i;
                uavRanges[i].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            }

            D3D12_ROOT_PARAMETER1 params[8]{};
            params[0].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
            params[0].Descriptor.ShaderRegister = 0;
            params[0].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;
            for (u32 i = 0; i < 5; ++i)
            {
                params[1 + i].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                params[1 + i].DescriptorTable.NumDescriptorRanges = 1;
                params[1 + i].DescriptorTable.pDescriptorRanges   = &srvRanges[i];
                params[1 + i].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;
            }
            for (u32 i = 0; i < 2; ++i)
            {
                params[6 + i].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                params[6 + i].DescriptorTable.NumDescriptorRanges = 1;
                params[6 + i].DescriptorTable.pDescriptorRanges   = &uavRanges[i];
                params[6 + i].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;
            }

            D3D12_STATIC_SAMPLER_DESC sampler = makeStaticSampler(
                0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL);

            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{};
            desc.Version                    = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1.NumParameters     = _countof(params);
            desc.Desc_1_1.pParameters       = params;
            desc.Desc_1_1.NumStaticSamplers = 1;
            desc.Desc_1_1.pStaticSamplers   = &sampler;
            m_rtGiRS = rhi::createRootSignature(m_device.device(), desc, L"RS_DXR_RaytracedGI");
        }

        // 7b. A-Trous Spatial Denoiser Root Signature (b0 + t0 depth + t1 rtIn + u0 rtOut + s0)
        {
            D3D12_DESCRIPTOR_RANGE1 srv0{}; srv0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; srv0.NumDescriptors = 1; srv0.BaseShaderRegister = 0; srv0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 srv1{}; srv1.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; srv1.NumDescriptors = 1; srv1.BaseShaderRegister = 1; srv1.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 uav0{}; uav0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; uav0.NumDescriptors = 1; uav0.BaseShaderRegister = 0; uav0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_ROOT_PARAMETER1 params[4]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[1].DescriptorTable = { 1, &srv0 }; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[2].DescriptorTable = { 1, &srv1 }; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[3].DescriptorTable = { 1, &uav0 }; params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_STATIC_SAMPLER_DESC sampler = makeStaticSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL);
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_rtDenoiseRS = rhi::createRootSignature(m_device.device(), desc, L"RS_DXR_Denoise");
        }

        // 7c. Snow Trail Compute RS (b0 + u0)
        {
            D3D12_DESCRIPTOR_RANGE1 uav0{}; uav0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; uav0.NumDescriptors = 1; uav0.BaseShaderRegister = 0; uav0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_ROOT_PARAMETER1 params[2]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[1].DescriptorTable = { 1, &uav0 }; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_snowTrailRS = rhi::createRootSignature(m_device.device(), desc, L"RS_SnowTrail");
        }

        // 7d. Projected PBR Decal RS (b0 + t0 depth + s0)
        {
            D3D12_DESCRIPTOR_RANGE1 srv0{}; srv0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; srv0.NumDescriptors = 1; srv0.BaseShaderRegister = 0; srv0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_ROOT_PARAMETER1 params[2]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[1].DescriptorTable = { 1, &srv0 }; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            D3D12_STATIC_SAMPLER_DESC sampler = makeStaticSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_PIXEL);
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_decalRS = rhi::createRootSignature(m_device.device(), desc, L"RS_Decals");
        }

        // 7d2. Deferred PBR Lighting RS (b0 FrameCB + b2 DeferredParams + t0..t10 SRV tables + t11 gLights root SRV + t12 LocalShadowAtlas table + t13 LocalShadowTiles root SRV + s0 + s1)
        {
            D3D12_DESCRIPTOR_RANGE1 srvR[12]{};
            for (u32 i = 0; i < 11; ++i)
            {
                srvR[i].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
                srvR[i].NumDescriptors     = 1;
                srvR[i].BaseShaderRegister = i;
                srvR[i].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            }
            srvR[11].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            srvR[11].NumDescriptors     = 1;
            srvR[11].BaseShaderRegister = 12; // gLocalShadowAtlas : t12
            srvR[11].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;

            D3D12_ROOT_PARAMETER1 params[16]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[1].Descriptor.ShaderRegister = 2; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            for (u32 i = 0; i < 11; ++i)
            {
                params[2 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                params[2 + i].DescriptorTable = { 1, &srvR[i] };
                params[2 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            }
            params[13].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[13].Descriptor.ShaderRegister = 11; params[13].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[14].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[14].DescriptorTable = { 1, &srvR[11] }; params[14].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[15].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[15].Descriptor.ShaderRegister = 13; params[15].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

            D3D12_STATIC_SAMPLER_DESC samplers[2] = {
                makeStaticSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_PIXEL),
                makeStaticSampler(1, D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_BORDER,
                                  D3D12_SHADER_VISIBILITY_PIXEL, 1, D3D12_COMPARISON_FUNC_LESS_EQUAL)
            };
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, _countof(samplers), samplers, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_deferredLightingRS = rhi::createRootSignature(m_device.device(), desc, L"RS_DeferredLighting");
        }

        // 7d3. 3D Animated Plasma Storm Barrier RS (b0 CBV)
        {
            D3D12_ROOT_PARAMETER1 param{};
            param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
            param.Descriptor.ShaderRegister = 0;
            param.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { 1, &param, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_stormWallRS = rhi::createRootSignature(m_device.device(), desc, L"RS_StormWall");
        }

        // 7e. GPU Instanced Interactive Grass RS (b0 FrameCB + t0 blades root SRV + t1 shadowMap table + s0 shadowCmp)
        {
            D3D12_DESCRIPTOR_RANGE1 shRange{}; shRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; shRange.NumDescriptors = 1; shRange.BaseShaderRegister = 1; shRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_ROOT_PARAMETER1 params[3]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[1].Descriptor.ShaderRegister = 0; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[2].DescriptorTable = { 1, &shRange }; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            D3D12_STATIC_SAMPLER_DESC cmpS = makeStaticSampler(0, D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_BORDER,
                                                               D3D12_SHADER_VISIBILITY_PIXEL, 1, D3D12_COMPARISON_FUNC_LESS_EQUAL);
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 1, &cmpS, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_grassRS = rhi::createRootSignature(m_device.device(), desc, L"RS_GPUGrass");
        }

        // 7f. 3D Volumetric Fog & Light Shafts RS (b0 + t0 depth + t1 shadowMap + t2 lights root SRV + t3 volIn + u0 volOut + s0 + s1)
        {
            D3D12_DESCRIPTOR_RANGE1 dR{};  dR.RangeType  = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; dR.NumDescriptors  = 1; dR.BaseShaderRegister  = 0; dR.Flags  = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 shR{}; shR.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; shR.NumDescriptors = 1; shR.BaseShaderRegister = 1; shR.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 viR{}; viR.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; viR.NumDescriptors = 1; viR.BaseShaderRegister = 3; viR.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 uR{};  uR.RangeType  = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; uR.NumDescriptors  = 1; uR.BaseShaderRegister  = 0; uR.Flags  = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_ROOT_PARAMETER1 params[6]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[1].DescriptorTable = { 1, &dR };  params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[2].DescriptorTable = { 1, &shR }; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[3].Descriptor.ShaderRegister = 2; params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[4].DescriptorTable = { 1, &viR }; params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[5].DescriptorTable = { 1, &uR };  params[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_STATIC_SAMPLER_DESC samplers[2] = {
                makeStaticSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL),
                makeStaticSampler(1, D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_BORDER,
                                  D3D12_SHADER_VISIBILITY_ALL, 1, D3D12_COMPARISON_FUNC_LESS_EQUAL)
            };
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, _countof(samplers), samplers, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_volFogRS = rhi::createRootSignature(m_device.device(), desc, L"RS_VolumetricFog");
        }

        // 7g. TAA Resolve + Motion Blur RS (b0 + t0 cur + t1 hist + t2 depth + u0 out + s0)
        {
            D3D12_DESCRIPTOR_RANGE1 s0{}; s0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; s0.NumDescriptors = 1; s0.BaseShaderRegister = 0; s0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 s1{}; s1.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; s1.NumDescriptors = 1; s1.BaseShaderRegister = 1; s1.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 s2{}; s2.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; s2.NumDescriptors = 1; s2.BaseShaderRegister = 2; s2.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 u0{}; u0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u0.NumDescriptors = 1; u0.BaseShaderRegister = 0; u0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_ROOT_PARAMETER1 params[5]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[1].DescriptorTable = { 1, &s0 }; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[2].DescriptorTable = { 1, &s1 }; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[3].DescriptorTable = { 1, &s2 }; params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[4].DescriptorTable = { 1, &u0 }; params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_STATIC_SAMPLER_DESC sampler = makeStaticSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL);
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_taaRS = rhi::createRootSignature(m_device.device(), desc, L"RS_TAAResolve");
        }

        // 8. Compute GTAO / SSAO Root Signature
        {
            D3D12_DESCRIPTOR_RANGE1 depthRange{};
            depthRange.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            depthRange.NumDescriptors     = 1;
            depthRange.BaseShaderRegister = 0;
            depthRange.Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;

            D3D12_DESCRIPTOR_RANGE1 ssaoInRange{};
            ssaoInRange.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            ssaoInRange.NumDescriptors     = 1;
            ssaoInRange.BaseShaderRegister = 1;
            ssaoInRange.Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;

            D3D12_DESCRIPTOR_RANGE1 uavRange{};
            uavRange.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
            uavRange.NumDescriptors     = 1;
            uavRange.BaseShaderRegister = 0;
            uavRange.Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;

            D3D12_ROOT_PARAMETER1 params[4]{};
            params[0].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
            params[0].Descriptor.ShaderRegister = 0;
            params[0].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;

            params[1].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[1].DescriptorTable.NumDescriptorRanges = 1;
            params[1].DescriptorTable.pDescriptorRanges   = &depthRange;
            params[1].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;

            params[2].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[2].DescriptorTable.NumDescriptorRanges = 1;
            params[2].DescriptorTable.pDescriptorRanges   = &ssaoInRange;
            params[2].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;

            params[3].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[3].DescriptorTable.NumDescriptorRanges = 1;
            params[3].DescriptorTable.pDescriptorRanges   = &uavRange;
            params[3].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;

            D3D12_STATIC_SAMPLER_DESC sampler = makeStaticSampler(
                0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL);

            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{};
            desc.Version                    = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1.NumParameters     = _countof(params);
            desc.Desc_1_1.pParameters       = params;
            desc.Desc_1_1.NumStaticSamplers = 1;
            desc.Desc_1_1.pStaticSamplers   = &sampler;
            m_ssaoRS = rhi::createRootSignature(m_device.device(), desc, L"RS_ComputeGTAO");
        }

        // 9. Compute Bloom Root Signature
        {
            D3D12_DESCRIPTOR_RANGE1 srvRange{};
            srvRange.RangeType      = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            srvRange.NumDescriptors = 1;
            srvRange.Flags          = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;

            D3D12_DESCRIPTOR_RANGE1 uavRange{};
            uavRange.RangeType      = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
            uavRange.NumDescriptors = 1;
            uavRange.Flags          = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;

            D3D12_ROOT_PARAMETER1 params[3]{};
            params[0].ParameterType            = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
            params[0].Constants.ShaderRegister = 0;
            params[0].Constants.Num32BitValues = 8;
            params[0].ShaderVisibility         = D3D12_SHADER_VISIBILITY_ALL;

            params[1].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[1].DescriptorTable.NumDescriptorRanges = 1;
            params[1].DescriptorTable.pDescriptorRanges   = &srvRange;
            params[1].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;

            params[2].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[2].DescriptorTable.NumDescriptorRanges = 1;
            params[2].DescriptorTable.pDescriptorRanges   = &uavRange;
            params[2].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;

            D3D12_STATIC_SAMPLER_DESC sampler = makeStaticSampler(
                0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL);

            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{};
            desc.Version                    = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1.NumParameters     = _countof(params);
            desc.Desc_1_1.pParameters       = params;
            desc.Desc_1_1.NumStaticSamplers = 1;
            desc.Desc_1_1.pStaticSamplers   = &sampler;
            m_bloomRS = rhi::createRootSignature(m_device.device(), desc, L"RS_ComputeBloom");
        }

        // 10. Post-Processing Root Signature (b0 CBV + t0..t6 SRV tables + t7 gAutoExposure root SRV)
        {
            D3D12_DESCRIPTOR_RANGE1 ranges[7]{};
            for (u32 i = 0; i < 7; ++i)
            {
                ranges[i].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
                ranges[i].NumDescriptors     = 1;
                ranges[i].BaseShaderRegister = i;
                ranges[i].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            }

            D3D12_ROOT_PARAMETER1 params[9]{};
            params[0].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
            params[0].Descriptor.ShaderRegister = 0;
            params[0].ShaderVisibility          = D3D12_SHADER_VISIBILITY_PIXEL;

            for (u32 i = 0; i < 7; ++i)
            {
                params[i + 1].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                params[i + 1].DescriptorTable.NumDescriptorRanges = 1;
                params[i + 1].DescriptorTable.pDescriptorRanges   = &ranges[i];
                params[i + 1].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_PIXEL;
            }
            params[8].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_SRV;
            params[8].Descriptor.ShaderRegister = 7; // gAutoExposure : t7
            params[8].ShaderVisibility          = D3D12_SHADER_VISIBILITY_PIXEL;

            D3D12_STATIC_SAMPLER_DESC sampler = makeStaticSampler(
                0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_PIXEL);

            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{};
            desc.Version                    = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1.NumParameters     = _countof(params);
            desc.Desc_1_1.pParameters       = params;
            desc.Desc_1_1.NumStaticSamplers = 1;
            desc.Desc_1_1.pStaticSamplers   = &sampler;
            m_postProcessRS = rhi::createRootSignature(m_device.device(), desc, L"RS_PostProcess");
        }

        // 11. Separable Screen-Space Subsurface Scattering RS (b0 + t0 color + t1 depth + t2 surfaceMeta + u0 out + s0)
        {
            D3D12_DESCRIPTOR_RANGE1 r0{}; r0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r0.NumDescriptors = 1; r0.BaseShaderRegister = 0; r0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 r1{}; r1.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r1.NumDescriptors = 1; r1.BaseShaderRegister = 1; r1.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 r2{}; r2.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r2.NumDescriptors = 1; r2.BaseShaderRegister = 2; r2.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 u0{}; u0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u0.NumDescriptors = 1; u0.BaseShaderRegister = 0; u0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_ROOT_PARAMETER1 params[5]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[1].DescriptorTable = { 1, &r0 }; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[2].DescriptorTable = { 1, &r1 }; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[3].DescriptorTable = { 1, &r2 }; params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[4].DescriptorTable = { 1, &u0 }; params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_STATIC_SAMPLER_DESC sampler = makeStaticSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL);
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_sssRS = rhi::createRootSignature(m_device.device(), desc, L"RS_SeparableSSS");
        }

        // 12. GPU Strand Hair Simulation Compute RS (b0 CBV + u0 Root UAV)
        {
            D3D12_ROOT_PARAMETER1 params[2]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[1].Descriptor.ShaderRegister = 0; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_hairSimRS = rhi::createRootSignature(m_device.device(), desc, L"RS_HairSim");
        }

        // 13. GPU Strand Hair Marschner Render RS (b0 FrameCB + b2 HairRenderCB + t0 Particles Root SRV + t1 Lights Root SRV)
        {
            D3D12_ROOT_PARAMETER1 params[4]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[1].Descriptor.ShaderRegister = 2; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[2].Descriptor.ShaderRegister = 0; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
            params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[3].Descriptor.ShaderRegister = 1; params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_hairRenderRS = rhi::createRootSignature(m_device.device(), desc, L"RS_HairRender");
        }

        // 14. Histogram Auto-Exposure Compute RS (b0 CBV + t0 HDR table + u0 Histogram Root UAV + u1 AdaptedExp Root UAV)
        {
            D3D12_DESCRIPTOR_RANGE1 r0{}; r0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r0.NumDescriptors = 1; r0.BaseShaderRegister = 0; r0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_ROOT_PARAMETER1 params[4]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[1].DescriptorTable = { 1, &r0 }; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[2].Descriptor.ShaderRegister = 0; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[3].Descriptor.ShaderRegister = 1; params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_autoExpRS = rhi::createRootSignature(m_device.device(), desc, L"RS_AutoExposure");
        }

        // 15. Physically-Based Bokeh Depth-of-Field Compute RS (b0 CBV + t0 hdr + t1 depth + u0 out + s0)
        {
            D3D12_DESCRIPTOR_RANGE1 r0{}; r0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r0.NumDescriptors = 1; r0.BaseShaderRegister = 0; r0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 r1{}; r1.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r1.NumDescriptors = 1; r1.BaseShaderRegister = 1; r1.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 u0{}; u0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u0.NumDescriptors = 1; u0.BaseShaderRegister = 0; u0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_ROOT_PARAMETER1 params[4]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[1].DescriptorTable = { 1, &r0 }; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[2].DescriptorTable = { 1, &r1 }; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[3].DescriptorTable = { 1, &u0 }; params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_STATIC_SAMPLER_DESC sampler = makeStaticSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL);
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_bokehDofRS = rhi::createRootSignature(m_device.device(), desc, L"RS_BokehDof");
        }

        // 16. Refractive Glacial Ice / Crystal / Glass RS (b0 FrameCB + b1 ObjectCB + t0 OpaqueScene + t1 EnvMap + t2 Lights Root SRV + s0)
        {
            D3D12_DESCRIPTOR_RANGE1 r0{}; r0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r0.NumDescriptors = 1; r0.BaseShaderRegister = 0; r0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 r1{}; r1.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r1.NumDescriptors = 1; r1.BaseShaderRegister = 1; r1.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_ROOT_PARAMETER1 params[5]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[1].Descriptor.ShaderRegister = 1; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[2].DescriptorTable = { 1, &r0 }; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[3].DescriptorTable = { 1, &r1 }; params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[4].Descriptor.ShaderRegister = 2; params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            D3D12_STATIC_SAMPLER_DESC sampler = makeStaticSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_PIXEL);
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT };
            m_refractiveRS = rhi::createRootSignature(m_device.device(), desc, L"RS_RefractiveSurface");
        }

        // 17. Per-Material Inverted-Hull Stylized Outline RS (b0 FrameCB + b1 ObjectCB + t2 Bones + t6 Instances)
        {
            D3D12_ROOT_PARAMETER1 params[4]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[1].Descriptor.ShaderRegister = 1; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[2].Descriptor.ShaderRegister = 2; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
            params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[3].Descriptor.ShaderRegister = 6; params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT };
            m_outlineRS = rhi::createRootSignature(m_device.device(), desc, L"RS_StylizedOutline");
        }
    }

    bool SceneRenderer::compilePipelines()
    {
        auto shVS     = m_shaderCompiler.compileFromFile(L"ShadowDepth.hlsl",          L"VSMain",           L"vs_6_0");
        auto shAtPS   = m_shaderCompiler.compileFromFile(L"ShadowDepth.hlsl",          L"PSMain_AlphaTest", L"ps_6_0");
        auto pbrVS    = m_shaderCompiler.compileFromFile(L"PBRForward.hlsl",           L"VSMain",           L"vs_6_0");
        auto pbrPS    = m_shaderCompiler.compileFromFile(L"PBRForward.hlsl",           L"PSMain",           L"ps_6_0");
        auto gbufVS   = m_shaderCompiler.compileFromFile(L"GBufferPass.hlsl",          L"VSMain",           L"vs_6_0");
        auto gbufPS   = m_shaderCompiler.compileFromFile(L"GBufferPass.hlsl",          L"PSMain",           L"ps_6_0");
        auto defVS    = m_shaderCompiler.compileFromFile(L"DeferredLighting.hlsl",     L"VSMain",           L"vs_6_0");
        auto defPS    = m_shaderCompiler.compileFromFile(L"DeferredLighting.hlsl",     L"PSMain",           L"ps_6_0");
        auto strmVS   = m_shaderCompiler.compileFromFile(L"StormWall.hlsl",            L"VSMain",           L"vs_6_0");
        auto strmPS   = m_shaderCompiler.compileFromFile(L"StormWall.hlsl",            L"PSMain",           L"ps_6_0");
        auto sssHCS   = m_shaderCompiler.compileFromFile(L"SubsurfaceScattering.hlsl", L"CSHorizontal",     L"cs_6_0");
        auto sssVCS   = m_shaderCompiler.compileFromFile(L"SubsurfaceScattering.hlsl", L"CSVertical",       L"cs_6_0");
        auto hairSimCS= m_shaderCompiler.compileFromFile(L"HairSim.hlsl",              L"CSMain",           L"cs_6_0");
        auto hairVS   = m_shaderCompiler.compileFromFile(L"HairRender.hlsl",           L"VSMain",           L"vs_6_0");
        auto hairPS   = m_shaderCompiler.compileFromFile(L"HairRender.hlsl",           L"PSMain",           L"ps_6_0");
        auto aeHistCS = m_shaderCompiler.compileFromFile(L"AutoExposure.hlsl",         L"CSBuildHistogram", L"cs_6_0");
        auto aeAdptCS = m_shaderCompiler.compileFromFile(L"AutoExposure.hlsl",         L"CSAdaptExposure",  L"cs_6_0");
        auto dofCS    = m_shaderCompiler.compileFromFile(L"BokehDof.hlsl",             L"CSMain",           L"cs_6_0");
        auto refrVS   = m_shaderCompiler.compileFromFile(L"RefractiveSurface.hlsl",    L"VSMain",           L"vs_6_0");
        auto refrPS   = m_shaderCompiler.compileFromFile(L"RefractiveSurface.hlsl",    L"PSMain",           L"ps_6_0");
        auto outVS    = m_shaderCompiler.compileFromFile(L"OutlinePass.hlsl",          L"VSMain",           L"vs_6_0");
        auto outPS    = m_shaderCompiler.compileFromFile(L"OutlinePass.hlsl",          L"PSMain",           L"ps_6_0");
        auto skyVS    = m_shaderCompiler.compileFromFile(L"SkyAtmosphere.hlsl",        L"VSMain",           L"vs_6_0");
        auto skyPS    = m_shaderCompiler.compileFromFile(L"SkyAtmosphere.hlsl",        L"PSMain",           L"ps_6_0");
        auto ptVS     = m_shaderCompiler.compileFromFile(L"Particles.hlsl",            L"VSMain",           L"vs_6_0");
        auto ptPS     = m_shaderCompiler.compileFromFile(L"Particles.hlsl",            L"PSMain",           L"ps_6_0");
        auto dbgVS    = m_shaderCompiler.compileFromFile(L"DebugLines.hlsl",           L"VSMain",           L"vs_6_0");
        auto dbgPS    = m_shaderCompiler.compileFromFile(L"DebugLines.hlsl",           L"PSMain",           L"ps_6_0");
        auto iblLutCS = m_shaderCompiler.compileFromFile(L"IBLPrefilter.hlsl",         L"CSBrdfLut",        L"cs_6_0");
        auto iblEnvCS = m_shaderCompiler.compileFromFile(L"IBLPrefilter.hlsl",         L"CSEnvMap",         L"cs_6_0");
        auto rtDnCS   = m_shaderCompiler.compileFromFile(L"RaytracedGIDenoise.hlsl",   L"CSDenoise",        L"cs_6_0");
        auto ssaoCS   = m_shaderCompiler.compileFromFile(L"SSAO.hlsl",                 L"CSMain",           L"cs_6_0");
        auto ssaoBlCS = m_shaderCompiler.compileFromFile(L"SSAO.hlsl",                 L"CSBlur",           L"cs_6_0");
        auto blPreCS  = m_shaderCompiler.compileFromFile(L"BloomPrefilter.hlsl",       L"CSMain",           L"cs_6_0");
        auto blBlrCS  = m_shaderCompiler.compileFromFile(L"BloomBlur.hlsl",            L"CSMain",           L"cs_6_0");
        auto snTrCS   = m_shaderCompiler.compileFromFile(L"SnowTrail.hlsl",            L"CSMain",           L"cs_6_0");
        auto decVS    = m_shaderCompiler.compileFromFile(L"DecalPass.hlsl",            L"VSMain",           L"vs_6_0");
        auto decPS    = m_shaderCompiler.compileFromFile(L"DecalPass.hlsl",            L"PSMain",           L"ps_6_0");
        auto grsVS    = m_shaderCompiler.compileFromFile(L"GrassInstanced.hlsl",       L"VSMain",           L"vs_6_0");
        auto grsPS    = m_shaderCompiler.compileFromFile(L"GrassInstanced.hlsl",       L"PSMain",           L"ps_6_0");
        auto volGenCS = m_shaderCompiler.compileFromFile(L"VolumetricFog.hlsl",        L"CSMain",           L"cs_6_0");
        auto volBlrCS = m_shaderCompiler.compileFromFile(L"VolumetricFog.hlsl",        L"CSVolumetricBlur", L"cs_6_0");
        auto taaCS    = m_shaderCompiler.compileFromFile(L"TaaResolve.hlsl",           L"CSMain",           L"cs_6_0");
        auto ppVS     = m_shaderCompiler.compileFromFile(L"PostProcess.hlsl",          L"VSMain",           L"vs_6_0");
        auto ppPS     = m_shaderCompiler.compileFromFile(L"PostProcess.hlsl",          L"PSMain",           L"ps_6_0");

        if (!shVS || !shAtPS || !pbrVS || !pbrPS || !gbufVS || !gbufPS || !defVS || !defPS || !strmVS || !strmPS ||
            !sssHCS || !sssVCS || !hairSimCS || !hairVS || !hairPS || !aeHistCS || !aeAdptCS || !dofCS || !refrVS || !refrPS || !outVS || !outPS ||
            !skyVS || !skyPS || !ptVS || !ptPS || !dbgVS || !dbgPS ||
            !iblLutCS || !iblEnvCS || !rtDnCS || !ssaoCS || !ssaoBlCS || !blPreCS || !blBlrCS ||
            !snTrCS || !decVS || !decPS || !grsVS || !grsPS || !volGenCS || !volBlrCS || !taaCS || !ppVS || !ppPS)
        {
            ACH_LOG_ERROR("Renderer", "Shader compilation failed; retaining previous PSOs.");
            return false;
        }

        // Optional Hardware DXR 1.1 Inline RayQuery Compute Shader (Shader Model 6.5)
        rhi::ComPtr<ID3D12PipelineState> newRtGiPso;
        if (m_rtScene.isSupported())
        {
            auto rtGiCS = m_shaderCompiler.compileFromFile(L"RaytracedGI.hlsl", L"CSMain", L"cs_6_5");
            if (rtGiCS)
            {
                newRtGiPso = rhi::createComputePso(m_device.device(), m_rtGiRS.Get(), *rtGiCS, L"PSO_DXR_RaytracedGI");
                ACH_LOG_INFO("DXR", "Compiled Hardware DXR 1.1 RayQuery shader (SM 6.5) -> PSO_DXR_RaytracedGI.");
            }
            else
            {
                ACH_LOG_WARN("DXR", "DXR 1.1 SM 6.5 compile warning: {} (continuing without RTGI pass).", rtGiCS.error());
            }
        }

        m_cachedPbrVs = *pbrVS;

        // Shadow Depth PSOs (Opaque fast path + Perforated Alpha-Tested Foliage Shadow PSO!)
        {
            rhi::GraphicsPsoDesc d{};
            d.rootSignature        = m_shadowRS.Get();
            d.vs                   = *shVS;
            d.inputLayout          = kMeshInputLayout;
            d.cullMode             = D3D12_CULL_MODE_NONE;
            d.depthBias            = 48;
            d.slopeScaledDepthBias = 1.8f;
            d.numRenderTargets     = 0;
            d.dsvFormat            = DXGI_FORMAT_D32_FLOAT;
            d.debugName            = L"PSO_ShadowDepth";
            m_shadowPso            = rhi::createGraphicsPso(m_device.device(), d);

            d.ps                   = *shAtPS;
            d.debugName            = L"PSO_ShadowDepthAlphaTest";
            m_shadowAlphaTestPso   = rhi::createGraphicsPso(m_device.device(), d);
        }

        // PBR Forward PSO variants
        {
            rhi::GraphicsPsoDesc d{};
            d.rootSignature = m_pbrRS.Get();
            d.vs            = *pbrVS;
            d.ps            = *pbrPS;
            d.inputLayout   = kMeshInputLayout;
            d.fillMode      = D3D12_FILL_MODE_SOLID;
            d.cullMode      = D3D12_CULL_MODE_BACK;
            d.rtvFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.dsvFormat     = DXGI_FORMAT_D32_FLOAT;
            d.debugName     = L"PSO_PBRSolid";
            m_pbrSolidPso   = rhi::createGraphicsPso(m_device.device(), d);

            d.cullMode          = D3D12_CULL_MODE_NONE;
            d.debugName         = L"PSO_PBRDoubleSided";
            m_pbrDoubleSidedPso = rhi::createGraphicsPso(m_device.device(), d);

            d.alphaBlend    = true;
            d.depthWrite    = false;
            d.debugName     = L"PSO_PBRWater";
            m_pbrWaterPso   = rhi::createGraphicsPso(m_device.device(), d);

            d.alphaBlend       = false;
            d.depthWrite       = true;
            d.fillMode         = D3D12_FILL_MODE_WIREFRAME;
            d.debugName        = L"PSO_PBRWireframe";
            m_pbrWireframePso  = rhi::createGraphicsPso(m_device.device(), d);
        }

        // Deferred PBR G-Buffer 4-MRT PSOs (Solid & Double-Sided)
        {
            rhi::GraphicsPsoDesc d{};
            d.rootSignature    = m_pbrRS.Get();
            d.vs               = *gbufVS;
            d.ps               = *gbufPS;
            d.inputLayout      = kMeshInputLayout;
            d.fillMode         = D3D12_FILL_MODE_SOLID;
            d.cullMode         = D3D12_CULL_MODE_BACK;
            d.numRenderTargets = 4;
            d.rtvFormats[0]    = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.rtvFormats[1]    = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.rtvFormats[2]    = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.rtvFormats[3]    = DXGI_FORMAT_R8G8B8A8_UNORM;
            d.dsvFormat        = DXGI_FORMAT_D32_FLOAT;
            d.debugName        = L"PSO_GBufferSolid";
            m_gbufSolidPso     = rhi::createGraphicsPso(m_device.device(), d);

            d.cullMode           = D3D12_CULL_MODE_NONE;
            d.debugName          = L"PSO_GBufferDoubleSided";
            m_gbufDoubleSidedPso = rhi::createGraphicsPso(m_device.device(), d);
        }

        // Per-Material Inverted-Hull Ink Silhouette Outline PSO
        {
            rhi::GraphicsPsoDesc d{};
            d.rootSignature = m_outlineRS.Get();
            d.vs            = *outVS;
            d.ps            = *outPS;
            d.inputLayout   = kMeshInputLayout;
            d.fillMode      = D3D12_FILL_MODE_SOLID;
            d.cullMode      = D3D12_CULL_MODE_FRONT;
            d.depthEnable   = true;
            d.depthWrite    = true;
            d.depthFunc     = D3D12_COMPARISON_FUNC_LESS_EQUAL;
            d.rtvFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.dsvFormat     = DXGI_FORMAT_D32_FLOAT;
            d.debugName     = L"PSO_StylizedOutline";
            m_outlinePso    = rhi::createGraphicsPso(m_device.device(), d);
        }

        // Deferred PBR Fullscreen Lighting PSO (128 Lights + CSM + IBL + Roughness-Accurate DXR 1.1)
        {
            rhi::GraphicsPsoDesc d{};
            d.rootSignature       = m_deferredLightingRS.Get();
            d.vs                  = *defVS;
            d.ps                  = *defPS;
            d.cullMode            = D3D12_CULL_MODE_NONE;
            d.depthEnable         = false;
            d.depthWrite          = false;
            d.rtvFormats[0]       = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.dsvFormat           = DXGI_FORMAT_UNKNOWN;
            d.debugName           = L"PSO_DeferredLighting";
            m_deferredLightingPso = rhi::createGraphicsPso(m_device.device(), d);
        }

        // 3D Plasma Storm Barrier Cylinder PSO
        {
            rhi::GraphicsPsoDesc d{};
            d.rootSignature = m_stormWallRS.Get();
            d.vs            = *strmVS;
            d.ps            = *strmPS;
            d.cullMode      = D3D12_CULL_MODE_NONE;
            d.alphaBlend    = true;
            d.depthEnable   = true;
            d.depthWrite    = false;
            d.depthFunc     = D3D12_COMPARISON_FUNC_LESS_EQUAL;
            d.rtvFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.dsvFormat     = DXGI_FORMAT_D32_FLOAT;
            d.debugName     = L"PSO_StormWall";
            m_stormWallPso  = rhi::createGraphicsPso(m_device.device(), d);
        }

        // Volumetric Sky & 3D Clouds PSO
        {
            rhi::GraphicsPsoDesc d{};
            d.rootSignature = m_skyRS.Get();
            d.vs            = *skyVS;
            d.ps            = *skyPS;
            d.cullMode      = D3D12_CULL_MODE_NONE;
            d.depthEnable   = true;
            d.depthWrite    = false;
            d.depthFunc     = D3D12_COMPARISON_FUNC_LESS_EQUAL;
            d.rtvFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.dsvFormat     = DXGI_FORMAT_D32_FLOAT;
            d.debugName     = L"PSO_SkyAtmosphere";
            m_skyPso        = rhi::createGraphicsPso(m_device.device(), d);
        }

        // Ember HDR Particles PSOs
        {
            rhi::GraphicsPsoDesc d{};
            d.rootSignature = m_particleRS.Get();
            d.vs            = *ptVS;
            d.ps            = *ptPS;
            d.cullMode      = D3D12_CULL_MODE_NONE;
            d.depthEnable   = true;
            d.depthWrite    = false;
            d.depthFunc     = D3D12_COMPARISON_FUNC_LESS_EQUAL;
            d.additiveBlend = true;
            d.rtvFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.dsvFormat     = DXGI_FORMAT_D32_FLOAT;
            d.debugName     = L"PSO_ParticleAdditive";
            m_particleAdditivePso = rhi::createGraphicsPso(m_device.device(), d);

            d.additiveBlend = false;
            d.alphaBlend    = true;
            d.debugName     = L"PSO_ParticleAlpha";
            m_particleAlphaPso = rhi::createGraphicsPso(m_device.device(), d);
        }

        // Debug Lines PSOs
        {
            rhi::GraphicsPsoDesc d{};
            d.rootSignature = m_debugLineRS.Get();
            d.vs            = *dbgVS;
            d.ps            = *dbgPS;
            d.inputLayout   = kDebugLineInputLayout;
            d.topologyType  = D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
            d.cullMode      = D3D12_CULL_MODE_NONE;
            d.alphaBlend    = true;
            d.depthEnable   = true;
            d.depthWrite    = false;
            d.depthFunc     = D3D12_COMPARISON_FUNC_LESS_EQUAL;
            d.rtvFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.dsvFormat     = DXGI_FORMAT_D32_FLOAT;
            d.debugName     = L"PSO_DebugLinesDepth";
            m_debugLineDepthPso = rhi::createGraphicsPso(m_device.device(), d);

            d.depthEnable = false;
            d.debugName   = L"PSO_DebugLinesOverlay";
            m_debugLineOverlayPso = rhi::createGraphicsPso(m_device.device(), d);
        }

        // Compute IBL, DXR 1.1, SnowTrail, VolumetricFog, TAA, GTAO & Bloom PSOs
        m_iblBrdfLutPso     = rhi::createComputePso(m_device.device(), m_iblRS.Get(),       *iblLutCS, L"PSO_IBL_BrdfLut");
        m_iblEnvMapPso      = rhi::createComputePso(m_device.device(), m_iblRS.Get(),       *iblEnvCS, L"PSO_IBL_EnvMap");
        m_rtGiPso           = std::move(newRtGiPso);
        m_rtDenoisePso      = rhi::createComputePso(m_device.device(), m_rtDenoiseRS.Get(), *rtDnCS,   L"PSO_DXR_Denoise");
        m_snowTrailPso      = rhi::createComputePso(m_device.device(), m_snowTrailRS.Get(), *snTrCS,   L"PSO_SnowTrailCS");
        m_volFogGenPso      = rhi::createComputePso(m_device.device(), m_volFogRS.Get(),    *volGenCS, L"PSO_VolumetricFogGen");
        m_volFogBlurPso     = rhi::createComputePso(m_device.device(), m_volFogRS.Get(),    *volBlrCS, L"PSO_VolumetricFogBlur");
        m_taaPso            = rhi::createComputePso(m_device.device(), m_taaRS.Get(),       *taaCS,    L"PSO_TAAResolve");
        m_ssaoGenPso        = rhi::createComputePso(m_device.device(), m_ssaoRS.Get(),      *ssaoCS,   L"PSO_GTAO_Gen");
        m_ssaoBlurPso       = rhi::createComputePso(m_device.device(), m_ssaoRS.Get(),      *ssaoBlCS, L"PSO_GTAO_Blur");
        m_bloomPrefilterPso = rhi::createComputePso(m_device.device(), m_bloomRS.Get(),     *blPreCS,   L"PSO_BloomPrefilterCS");
        m_bloomBlurPso      = rhi::createComputePso(m_device.device(), m_bloomRS.Get(),     *blBlrCS,   L"PSO_BloomBlurCS");
        m_sssHorizPso       = rhi::createComputePso(m_device.device(), m_sssRS.Get(),       *sssHCS,    L"PSO_SSS_Horizontal");
        m_sssVertPso        = rhi::createComputePso(m_device.device(), m_sssRS.Get(),       *sssVCS,    L"PSO_SSS_Vertical");
        m_hairSimPso        = rhi::createComputePso(m_device.device(), m_hairSimRS.Get(),   *hairSimCS, L"PSO_HairSimCS");
        m_autoExpHistPso    = rhi::createComputePso(m_device.device(), m_autoExpRS.Get(),   *aeHistCS,  L"PSO_AutoExpHistCS");
        m_autoExpAdaptPso   = rhi::createComputePso(m_device.device(), m_autoExpRS.Get(),   *aeAdptCS,  L"PSO_AutoExpAdaptCS");
        m_bokehDofPso       = rhi::createComputePso(m_device.device(), m_bokehDofRS.Get(),  *dofCS,     L"PSO_BokehDofCS");

        // GPU Strand Hair Marschner Anisotropic Ribbon PSO
        {
            rhi::GraphicsPsoDesc d{};
            d.rootSignature = m_hairRenderRS.Get();
            d.vs            = *hairVS;
            d.ps            = *hairPS;
            d.cullMode      = D3D12_CULL_MODE_NONE;
            d.alphaBlend    = true;
            d.depthEnable   = true;
            d.depthWrite    = false;
            d.depthFunc     = D3D12_COMPARISON_FUNC_LESS_EQUAL;
            d.rtvFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.dsvFormat     = DXGI_FORMAT_D32_FLOAT;
            d.debugName     = L"PSO_HairMarschner";
            m_hairRenderPso = rhi::createGraphicsPso(m_device.device(), d);
        }

        // Refractive Glacial Ice / Crystal / Architectural Glass PSO
        {
            rhi::GraphicsPsoDesc d{};
            d.rootSignature = m_refractiveRS.Get();
            d.vs            = *refrVS;
            d.ps            = *refrPS;
            d.inputLayout   = kMeshInputLayout;
            d.cullMode      = D3D12_CULL_MODE_BACK;
            d.alphaBlend    = false;
            d.depthEnable   = true;
            d.depthWrite    = true;
            d.depthFunc     = D3D12_COMPARISON_FUNC_LESS_EQUAL;
            d.rtvFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.dsvFormat     = DXGI_FORMAT_D32_FLOAT;
            d.debugName     = L"PSO_RefractiveSurface";
            m_refractivePso = rhi::createGraphicsPso(m_device.device(), d);
        }

        // Deferred PBR Decal PSO (2 MRTs: Albedo + Emissive, preserveAlphaWrite keeps Metallic & MaterialAO intact!)
        {
            rhi::GraphicsPsoDesc d{};
            d.rootSignature      = m_decalRS.Get();
            d.vs                 = *decVS;
            d.ps                 = *decPS;
            d.cullMode           = D3D12_CULL_MODE_BACK;
            d.alphaBlend         = true;
            d.preserveAlphaWrite = true;
            d.depthEnable        = false;
            d.depthWrite         = false;
            d.numRenderTargets   = 2;
            d.rtvFormats[0]      = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.rtvFormats[1]      = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.dsvFormat          = DXGI_FORMAT_UNKNOWN;
            d.debugName          = L"PSO_DeferredDecals";
            m_decalPso           = rhi::createGraphicsPso(m_device.device(), d);
        }

        // GPU Instanced Interactive Meadow Grass PSO
        {
            rhi::GraphicsPsoDesc d{};
            d.rootSignature = m_grassRS.Get();
            d.vs            = *grsVS;
            d.ps            = *grsPS;
            d.cullMode      = D3D12_CULL_MODE_NONE;
            d.depthEnable   = true;
            d.depthWrite    = true;
            d.rtvFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.dsvFormat     = DXGI_FORMAT_D32_FLOAT;
            d.debugName     = L"PSO_GPUGrass";
            m_grassPso      = rhi::createGraphicsPso(m_device.device(), d);
        }

        // Post-Processing PSO
        {
            rhi::GraphicsPsoDesc d{};
            d.rootSignature  = m_postProcessRS.Get();
            d.vs             = *ppVS;
            d.ps             = *ppPS;
            d.cullMode       = D3D12_CULL_MODE_NONE;
            d.depthEnable    = false;
            d.depthWrite     = false;
            d.rtvFormats[0]  = rhi::D3D12SwapChain::kBackBufferFormat;
            d.dsvFormat      = DXGI_FORMAT_UNKNOWN;
            d.debugName      = L"PSO_PostProcess";
            m_postProcessPso = rhi::createGraphicsPso(m_device.device(), d);
        }

        m_brdfLutDirty = true;
        m_envMapDirty  = true;
        return true;
    }

    Result<void> SceneRenderer::compileCustomMaterialShader(const std::string& shaderName, const std::string& hlslPixelShaderSource)
    {
        if (!m_cachedPbrVs.isValid())
            return std::unexpected("Base PBR vertex shader is not compiled.");

        const std::wstring wName(shaderName.begin(), shaderName.end());
        auto ps = m_shaderCompiler.compileFromSource(hlslPixelShaderSource, wName + L".hlsl", L"PSMain", L"ps_6_0");
        if (!ps) return std::unexpected(ps.error());

        m_cmdCtx.waitForAllFrames();
        m_device.waitForGpuIdle();

        rhi::GraphicsPsoDesc d{};
        d.rootSignature = m_pbrRS.Get();
        d.vs            = m_cachedPbrVs;
        d.ps            = *ps;
        d.inputLayout   = kMeshInputLayout;
        d.fillMode      = D3D12_FILL_MODE_SOLID;
        d.cullMode      = D3D12_CULL_MODE_NONE;
        d.rtvFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
        d.dsvFormat     = DXGI_FORMAT_D32_FLOAT;
        d.debugName     = L"PSO_Prism_" + wName;

        m_customMaterialPsos[shaderName] = rhi::createGraphicsPso(m_device.device(), d);
        ACH_LOG_INFO("Prism", "Compiled live Prism HLSL 6.0 material PSO '{}'!", shaderName);
        return {};
    }

    bool SceneRenderer::hasCustomMaterialShader(const std::string& shaderName) const
    {
        return !shaderName.empty() && m_customMaterialPsos.contains(shaderName);
    }

    bool SceneRenderer::reloadShaders()
    {
        m_cmdCtx.waitForAllFrames();
        m_device.waitForGpuIdle();
        const bool ok = compilePipelines();
        if (ok) ACH_LOG_INFO("Renderer", "Live DXC SM 6.0/6.5 shader hot-reload succeeded!");
        return ok;
    }

    void SceneRenderer::createRenderTargets(u32 width, u32 height)
    {
        width  = (std::max)(width, 1u);
        height = (std::max)(height, 1u);

        m_hdrColor = rhi::GpuTexture::createRenderTarget(
            m_device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.05f, 0.06f, 0.08f, 1.0f }, false, L"Acheron_HdrColor");
        m_opaqueSceneCopy = rhi::GpuTexture::createRenderTarget(
            m_device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.05f, 0.06f, 0.08f, 1.0f }, true, L"Acheron_OpaqueSceneCopy");
        m_sssScratch = rhi::GpuTexture::createRenderTarget(
            m_device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.05f, 0.06f, 0.08f, 1.0f }, true, L"Acheron_SssBokehScratch");

        m_gbufAlbedoMetal = rhi::GpuTexture::createRenderTarget(
            m_device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 0.0f }, false, L"Acheron_GBufAlbedoMetal");
        m_gbufNormalRough = rhi::GpuTexture::createRenderTarget(
            m_device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 1.0f, 0.0f, 1.0f }, false, L"Acheron_GBufNormalRough");
        m_gbufEmissiveAo = rhi::GpuTexture::createRenderTarget(
            m_device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 1.0f }, false, L"Acheron_GBufEmissiveAo");
        m_gbufSurfaceMeta = rhi::GpuTexture::createRenderTarget(
            m_device, width, height, DXGI_FORMAT_R8G8B8A8_UNORM,
            { 0.0f, 0.0f, 0.0f, 0.0f }, false, L"Acheron_GBufSurfaceMeta");

        m_mainDepth = rhi::GpuTexture::createDepthStencil(
            m_device, width, height,
            DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_R32_FLOAT,
            L"Acheron_MainDepth");

        const u32 halfW = (std::max)(width / 2, 1u);
        const u32 halfH = (std::max)(height / 2, 1u);

        m_rtGiA = rhi::GpuTexture::createRenderTarget(
            m_device, halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 1.0f, 1.0f, 1.0f, 0.0f }, true, L"Acheron_RtGiA");
        m_rtGiB = rhi::GpuTexture::createRenderTarget(
            m_device, halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 1.0f, 1.0f, 1.0f, 0.0f }, true, L"Acheron_RtGiB");

        m_rtReflA = rhi::GpuTexture::createRenderTarget(
            m_device, halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 0.0f }, true, L"Acheron_RtReflA");
        m_rtReflB = rhi::GpuTexture::createRenderTarget(
            m_device, halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 0.0f }, true, L"Acheron_RtReflB");

        m_volFogA = rhi::GpuTexture::createRenderTarget(
            m_device, halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 1.0f }, true, L"Acheron_VolFogA");
        m_volFogB = rhi::GpuTexture::createRenderTarget(
            m_device, halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 1.0f }, true, L"Acheron_VolFogB");

        m_taaHistoryA = rhi::GpuTexture::createRenderTarget(
            m_device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.05f, 0.06f, 0.08f, 1.0f }, true, L"Acheron_TaaHistA");
        m_taaHistoryB = rhi::GpuTexture::createRenderTarget(
            m_device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.05f, 0.06f, 0.08f, 1.0f }, true, L"Acheron_TaaHistB");
        m_taaHistoryValid = false;

        m_ssaoRaw = rhi::GpuTexture::createRenderTarget(
            m_device, halfW, halfH, DXGI_FORMAT_R16_FLOAT,
            { 1, 1, 1, 1 }, true, L"Acheron_SsaoRaw");
        m_ssaoBlur = rhi::GpuTexture::createRenderTarget(
            m_device, halfW, halfH, DXGI_FORMAT_R16_FLOAT,
            { 1, 1, 1, 1 }, true, L"Acheron_SsaoBlur");

        m_bloomA = rhi::GpuTexture::createRenderTarget(
            m_device, halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0, 0, 0, 1 }, true, L"Acheron_BloomA");
        m_bloomB = rhi::GpuTexture::createRenderTarget(
            m_device, halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0, 0, 0, 1 }, true, L"Acheron_BloomB");
    }

    void SceneRenderer::rebuildGrassBladeBuffer(const Scene& scene)
    {
        m_grassBufferDirty = false;
        m_grassBladeCount  = 0;
        const auto& lnd = scene.landscape();
        if (!lnd.active || lnd.heights.empty()) return;

        std::vector<GpuGrassBlade> blades;
        blades.reserve(10000);
        const f32 waterY = scene.environment().waterLevel;
        u32 seed = 0xA7C3E91Du;
        auto nextRand = [&]() -> f32 {
            seed = seed * 1664525u + 1013904223u;
            return static_cast<f32>(seed & 0xFFFFu) / 65535.0f;
        };

        // Scatter up to 9,600 lush interactive grass blades on meadow grass splats away from courtyard cobble & cliffs
        const f32 halfW = lnd.worldWidth * 0.44f;
        const f32 halfD = lnd.worldDepth * 0.44f;
        for (u32 attempt = 0; attempt < 26000 && blades.size() < 9600; ++attempt)
        {
            const f32 wx = (nextRand() * 2.0f - 1.0f) * halfW;
            const f32 wz = (nextRand() * 2.0f - 1.0f) * halfD;
            const f32 wy = lnd.sampleHeight(wx, wz);
            if (wy < waterY + 0.35f || wy > 8.5f) continue;

            const Vec3 n = lnd.sampleNormal(wx, wz);
            if (n.y < 0.80f) continue;

            // Sample splat weights from grid cell to grow grass ONLY on meadow splat (not courtyard cobble!)
            const f32 u = (wx / lnd.worldWidth + 0.5f) * static_cast<f32>(lnd.gridSize - 1);
            const f32 v = (wz / lnd.worldDepth + 0.5f) * static_cast<f32>(lnd.gridSize - 1);
            const u32 gx = static_cast<u32>(std::clamp(u, 0.0f, static_cast<f32>(lnd.gridSize - 1)));
            const u32 gz = static_cast<u32>(std::clamp(v, 0.0f, static_cast<f32>(lnd.gridSize - 1)));
            const Vec4 splat = lnd.splats[gz * lnd.gridSize + gx];
            if (splat.x < 0.55f || splat.y > 0.25f) continue;

            GpuGrassBlade b{};
            b.posAndHeight = { wx, wy - 0.02f, wz, 0.36f + nextRand() * 0.44f };
            b.dirAndTint   = { nextRand() * kTwoPi, 0.055f + nextRand() * 0.04f, 0.16f + nextRand() * 0.28f, nextRand() };
            blades.push_back(b);
        }

        if (blades.empty()) return;
        const u64 bytes = blades.size() * sizeof(GpuGrassBlade);
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_UPLOAD;
        const auto rd = rhi::bufferResourceDesc(bytes);
        rhi::ComPtr<ID3D12Resource> newBuf;
        rhi::checkHr(m_device.device()->CreateCommittedResource(
            &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_GENERIC_READ,
            nullptr, IID_PPV_ARGS(&newBuf)), "CreateGrassBladeBuffer");
        rhi::setDebugName(newBuf.Get(), L"Acheron_GrassBlades");
        void* mapped = nullptr;
        D3D12_RANGE rNone{ 0, 0 };
        rhi::checkHr(newBuf->Map(0, &rNone, &mapped), "MapGrassBlades");
        std::memcpy(mapped, blades.data(), static_cast<usize>(bytes));
        newBuf->Unmap(0, nullptr);

        if (m_grassBladeBuffer)
        {
            m_device.waitForGpuIdle();
        }
        m_grassBladeBuffer = std::move(newBuf);
        m_grassBladeCount  = static_cast<u32>(blades.size());
    }

    void SceneRenderer::onResize(u32 width, u32 height)
    {
        if (width == 0 || height == 0) return;
        m_cmdCtx.waitForAllFrames();
        m_device.waitForGpuIdle();
        m_swapChain.resize(width, height);
        m_appliedRenderScale = std::clamp(m_settings.renderScale, 0.50f, 1.0f);
        const u32 intW = (std::max)(320u, static_cast<u32>(std::round(static_cast<f32>(width) * m_appliedRenderScale)));
        const u32 intH = (std::max)(180u, static_cast<u32>(std::round(static_cast<f32>(height) * m_appliedRenderScale)));
        createRenderTargets(intW, intH);
    }

    void SceneRenderer::drawDebugVisualization(
        const Scene& scene,
        const AssetManager& assets,
        ecs::EntityId selectedEntity,
        DebugRenderer& debug)
    {
        if (m_settings.showGrid)
        {
            debug.drawGrid(20.0f, 1.0f, scene.environment().groundPlaneY + 0.004f);
        }

        scene.navGrid().drawDebug(debug);
        if (scene.navGrid().showDebugOverlay)
        {
            scene.registry().each<ecs::NavAgentComponent>([&](ecs::EntityId, const ecs::NavAgentComponent& nav) {
                for (usize i = 0; i + 1 < nav.activePath.size(); ++i)
                {
                    debug.drawLine(nav.activePath[i] + Vec3{ 0, 0.25f, 0 }, nav.activePath[i + 1] + Vec3{ 0, 0.25f, 0 },
                        { 0.15f, 0.96f, 0.92f, 0.95f }, false);
                }
            });
        }

        const auto& reg = scene.registry();

        reg.each<ecs::TransformComponent, ecs::AnimatorComponent>(
            [&](ecs::EntityId e, const auto& tr, const auto& anim) {
                if (!anim.drawSkeleton || !anim.hasValidPose) return;
                const Skeleton* skel = assets.getSkeleton(anim.skeleton);
                if (!skel || anim.boneModelPositions.size() < skel->bones.size()) return;
                const auto* tag = reg.tryGet<ecs::TagComponent>(e);
                if (tag && !tag->active) return;

                for (usize i = 0; i < skel->bones.size(); ++i)
                {
                    const Vec3 wp = tr.worldMatrix.transformPoint(anim.boneModelPositions[i]);
                    debug.drawSphere(wp, 0.028f, { 0.20f, 0.94f, 1.0f, 1.0f }, 8, true);
                    const i32 p = skel->bones[i].parentIndex;
                    if (p >= 0 && static_cast<usize>(p) < anim.boneModelPositions.size())
                    {
                        const Vec3 pp = tr.worldMatrix.transformPoint(anim.boneModelPositions[static_cast<usize>(p)]);
                        debug.drawLine(pp, wp, { 1.0f, 0.72f, 0.16f, 1.0f }, true);
                    }
                }
            });

        if (selectedEntity.isValid() && reg.isAlive(selectedEntity))
        {
            if (const auto* mt = reg.tryGet<ecs::MotionTrackComponent>(selectedEntity); mt && mt->keyframes.size() >= 2)
            {
                for (usize i = 0; i + 1 < mt->keyframes.size(); ++i)
                {
                    debug.drawLine(mt->keyframes[i].position, mt->keyframes[i + 1].position, { 0.20f, 0.92f, 0.96f, 0.9f }, false);
                    debug.drawSphere(mt->keyframes[i].position, 0.14f, { 1.0f, 0.65f, 0.15f, 1.0f }, 10, false);
                }
                debug.drawSphere(mt->keyframes.back().position, 0.14f, { 1.0f, 0.65f, 0.15f, 1.0f }, 10, false);
            }
        }

        if (m_settings.showColliders)
        {
            reg.each<ecs::TransformComponent, ecs::TriggerVolumeComponent>(
                [&](ecs::EntityId e, const auto& tr, const auto& tv) {
                    const auto* tag = reg.tryGet<ecs::TagComponent>(e);
                    if ((tag && !tag->active) || !tv.enabled) return;
                    const Vec4 col = tv.triggered ? Vec4{ 0.35f, 0.95f, 0.45f, 0.7f } : Vec4{ 0.95f, 0.40f, 0.95f, 0.8f };
                    debug.drawObb(tr.worldPosition, tr.worldRotation, tv.halfExtents, col);
                });

            reg.each<ecs::TransformComponent, ecs::DecalComponent>(
                [&](ecs::EntityId e, const auto& tr, const auto& dc) {
                    const auto* tag = reg.tryGet<ecs::TagComponent>(e);
                    if ((tag && !tag->active) || !dc.enabled) return;
                    debug.drawObb(tr.worldPosition, tr.worldRotation, tr.worldScale * 0.5f, { 0.35f, 0.88f, 1.0f, 0.75f });
                });

            reg.each<ecs::TransformComponent, ecs::ColliderComponent>(
                [&](ecs::EntityId e, const auto& tr, const auto& col) {
                    const auto* tag = reg.tryGet<ecs::TagComponent>(e);
                    if (tag && !tag->active) return;

                    const auto* rb = reg.tryGet<ecs::RigidBodyComponent>(e);
                    Vec4 color{ 0.25f, 0.95f, 0.45f, 0.9f };
                    if (col.isTrigger) color = { 0.95f, 0.35f, 0.95f, 0.85f };
                    else if (rb && rb->type == ecs::BodyType::Static) color = { 0.45f, 0.72f, 1.0f, 0.75f };
                    else if (rb && rb->sleeping) color = { 0.85f, 0.85f, 0.35f, 0.75f };

                    const Vec3 c = tr.worldPosition + tr.worldRotation.rotate(col.offset * tr.worldScale);
                    if (col.shape == ecs::ColliderShape::Sphere)
                    {
                        const f32 maxS = (std::max)({ std::abs(tr.worldScale.x), std::abs(tr.worldScale.y), std::abs(tr.worldScale.z) });
                        debug.drawSphere(c, col.radius * maxS, color, 20);
                    }
                    else if (col.shape == ecs::ColliderShape::Capsule)
                    {
                        const f32 maxS = (std::max)(std::abs(tr.worldScale.x), std::abs(tr.worldScale.z));
                        debug.drawCapsule(c, tr.worldRotation, col.radius * maxS, col.height * std::abs(tr.worldScale.y), color);
                    }
                    else
                    {
                        debug.drawObb(c, tr.worldRotation, col.halfExtents * tr.worldScale, color);
                    }
                });
        }

        if (m_settings.showLightGizmos)
        {
            reg.each<ecs::TransformComponent, ecs::LightComponent>(
                [&](ecs::EntityId e, const auto& tr, const auto& lc) {
                    const auto* tag = reg.tryGet<ecs::TagComponent>(e);
                    if ((tag && !tag->active) || !lc.enabled) return;

                    const Vec4 col(lc.color, 0.9f);
                    debug.drawSphere(tr.worldPosition, 0.20f, col, 12);
                    if (e == selectedEntity)
                    {
                        if (lc.type == ecs::LightType::Point)
                            debug.drawSphere(tr.worldPosition, lc.range, Vec4(lc.color, 0.35f), 24);
                        else if (lc.type == ecs::LightType::Spot)
                        {
                            const Vec3 dir = tr.forward();
                            debug.drawRay(tr.worldPosition, dir, lc.range * 0.5f, col);
                            const f32 r = std::tan(lc.outerConeDeg * kDegToRad) * (lc.range * 0.5f);
                            debug.drawCircle(tr.worldPosition + dir * (lc.range * 0.5f), dir, r, Vec4(lc.color, 0.5f), 20);
                        }
                    }
                });
        }

        if (m_settings.showSelectionBounds && selectedEntity.isValid() && reg.isAlive(selectedEntity))
        {
            if (const auto* tr = reg.tryGet<ecs::TransformComponent>(selectedEntity))
            {
                if (const auto* mr = reg.tryGet<ecs::MeshRendererComponent>(selectedEntity))
                {
                    if (const Mesh* mesh = assets.getMesh(mr->mesh); mesh && mesh->bounds().isValid())
                    {
                        const Vec3 c = tr->worldMatrix.transformPoint(mesh->bounds().center());
                        const Vec3 ext = mesh->bounds().extents() * tr->worldScale * 1.015f;
                        debug.drawObb(c, tr->worldRotation, ext, { 1.0f, 0.62f, 0.12f, 0.95f });
                    }
                }
            }
        }
    }

    void SceneRenderer::renderFrame(
        const Scene& scene,
        const AssetManager& assets,
        const RenderCameraData& camera,
        f32 elapsedTime,
        ecs::EntityId selectedEntity,
        DebugRenderer& debugRenderer,
        const std::function<void(ID3D12GraphicsCommandList*, u32)>& uiPassCallback,
        const std::string& screenshotOutPath,
        const ViewportRect& targetViewport)
    {
        ACH_PROFILE_SCOPE("RenderFrame");

        // Dynamic RenderScale Upscaling (rebuild internal 3D targets before opening frame command list)
        const Extent2u swapExt = m_swapChain.extent();
        const f32 desiredScale = std::clamp(m_settings.renderScale, 0.50f, 1.0f);
        const u32 targetIntW   = (std::max)(320u, static_cast<u32>(std::round(static_cast<f32>(swapExt.width) * desiredScale)));
        const u32 targetIntH   = (std::max)(180u, static_cast<u32>(std::round(static_cast<f32>(swapExt.height) * desiredScale)));
        if (std::abs(desiredScale - m_appliedRenderScale) > 0.005f ||
            m_hdrColor.extent().width != targetIntW || m_hdrColor.extent().height != targetIntH)
        {
            m_cmdCtx.waitForAllFrames();
            m_device.waitForGpuIdle();
            m_appliedRenderScale = desiredScale;
            createRenderTargets(targetIntW, targetIntH);
        }

        const u32 frameSlot = m_frameIndex % kFramesInFlight;
        ++m_frameIndex;

        m_cmdCtx.beginFrame(frameSlot);
        m_uploadRing.resetFrame(frameSlot);

        ID3D12GraphicsCommandList* cmd = m_cmdCtx.cmdList();
        const Extent2u vpExt = m_hdrColor.extent(); // Internal 3D resolution (scaled by RenderScale)
        const auto& env = scene.environment();
        const auto& reg = scene.registry();
        const Vec3 sunDir = env.sunDirection();

        ID3D12DescriptorHeap* heaps[] = { m_device.srvHeap().native() };
        cmd->SetDescriptorHeaps(1, heaps);

        // =====================================================================
        // PASS 0: Pre-Integrated Split-Sum GGX BRDF LUT (once) & Sky EnvMap IBL
        // =====================================================================
        const bool sunChanged = (sunDir - m_lastSunDir).lengthSq() > 1e-5f ||
                                std::abs(env.cloudCoverage - m_lastCloudCov) > 0.005f ||
                                (elapsedTime - m_lastEnvUpdateTime) > 0.35f;
        if (m_brdfLutDirty || m_envMapDirty || sunChanged)
        {
            m_cmdCtx.beginGpuPass("IBLPrefilter");
            cmd->SetComputeRootSignature(m_iblRS.Get());

            if (m_brdfLutDirty)
            {
                m_cmdCtx.transition(m_brdfLut.native(), m_brdfLut.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                m_cmdCtx.flushBarriers();

                IblCBData cb{};
                cb.texDims[0] = 128; cb.texDims[1] = 128;
                const auto alloc = m_uploadRing.allocateConstant(frameSlot, cb);
                cmd->SetPipelineState(m_iblBrdfLutPso.Get());
                cmd->SetComputeRootConstantBufferView(0, alloc.gpuAddress);
                cmd->SetComputeRootDescriptorTable(1, m_brdfLut.uav().gpu);
                cmd->Dispatch(128 / 8, 128 / 8, 1);

                m_cmdCtx.transition(m_brdfLut.native(), m_brdfLut.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                m_brdfLutDirty = false;
            }

            m_cmdCtx.transition(m_envMap.native(), m_envMap.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            IblCBData envCb{};
            envCb.sunDirAndIntensity   = Vec4(sunDir, env.sunIntensity);
            envCb.sunColorAndTime      = Vec4(env.sunColor, elapsedTime);
            envCb.skyZenithAndCoverage = Vec4(env.skyZenith, env.cloudCoverage);
            envCb.skyHorizonAndSpeed   = Vec4(env.skyHorizon, env.cloudSpeed);
            envCb.groundColorAndDim    = Vec4(env.groundBounce, 0.0f);
            envCb.texDims[0] = 256; envCb.texDims[1] = 128;
            const auto envAlloc = m_uploadRing.allocateConstant(frameSlot, envCb);

            cmd->SetPipelineState(m_iblEnvMapPso.Get());
            cmd->SetComputeRootConstantBufferView(0, envAlloc.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, m_envMap.uav().gpu);
            cmd->Dispatch(256 / 8, 128 / 8, 1);

            m_cmdCtx.transition(m_envMap.native(), m_envMap.state(),
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();

            m_envMapDirty       = false;
            m_lastSunDir        = sunDir;
            m_lastCloudCov      = env.cloudCoverage;
            m_lastEnvUpdateTime = elapsedTime;
        }
        else
        {
            m_cmdCtx.transition(m_brdfLut.native(), m_brdfLut.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_envMap.native(),  m_envMap.state(),
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
        }

        // =====================================================================
        // PASS 0.2: Persistent Real-Time Deformable Snow & Mud Trail Compute Pass
        // =====================================================================
        Vec3 playerWorldPos{ 0.0f, -1000.0f, 0.0f };
        {
            SnowTrailCBData stCb{};
            constexpr f32 kTrailHalfExtent = 44.0f;
            stCb.bounds = Vec4(m_snowTrailCenterXZ.x, m_snowTrailCenterXZ.y, kTrailHalfExtent, 1.0f / 60.0f);
            u32 stampCount = 0;

            bool foundPrimaryPlayer = false;
            reg.each<ecs::TransformComponent, ecs::AnimatorComponent>(
                [&](ecs::EntityId e, const auto& tr, const auto&) {
                    const auto* tag = reg.tryGet<ecs::TagComponent>(e);
                    if (tag && !tag->active) return;
                    if (!foundPrimaryPlayer && tag && (tag->tag == "Player" || tag->tag == "Sentinel" || tag->name.find("Sentinel") != std::string::npos))
                    {
                        playerWorldPos = tr.worldPosition;
                        foundPrimaryPlayer = true;
                    }
                    else if (!foundPrimaryPlayer)
                    {
                        playerWorldPos = tr.worldPosition;
                    }

                    if (env.snowTrailEnabled && env.snowCoverage > 0.05f && stampCount < 8)
                    {
                        stCb.stamps[stampCount++] = Vec4(tr.worldPosition.x, tr.worldPosition.z, 0.62f, 0.92f);
                    }
                });

            if (env.snowTrailEnabled && env.snowCoverage > 0.05f && stampCount < 8)
            {
                reg.each<ecs::TransformComponent, ecs::RigidBodyComponent>(
                    [&](ecs::EntityId e, const auto& tr, const auto& rb) {
                        if (stampCount >= 8 || rb.type != ecs::BodyType::Dynamic) return;
                        const auto* tag = reg.tryGet<ecs::TagComponent>(e);
                        if (tag && !tag->active) return;
                        if (tr.worldPosition.y < 14.0f)
                        {
                            stCb.stamps[stampCount++] = Vec4(tr.worldPosition.x, tr.worldPosition.z, 0.48f, 0.68f);
                        }
                    });
            }

            stCb.stampParams = Vec4(
                static_cast<f32>(stampCount),
                0.008f, // gentle wind snow refill
                m_snowTrailClearPending ? 1.0f : 0.0f,
                512.0f);

            m_cmdCtx.beginGpuPass("SnowTrailUpdate");
            m_cmdCtx.transition(m_snowTrailMap.native(), m_snowTrailMap.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            const auto stAlloc = m_uploadRing.allocateConstant(frameSlot, stCb);
            cmd->SetComputeRootSignature(m_snowTrailRS.Get());
            cmd->SetPipelineState(m_snowTrailPso.Get());
            cmd->SetComputeRootConstantBufferView(0, stAlloc.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, m_snowTrailMap.uav().gpu);
            cmd->Dispatch(512 / 8, 512 / 8, 1);

            m_cmdCtx.transition(m_snowTrailMap.native(), m_snowTrailMap.state(),
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();
            m_snowTrailClearPending = false;
        }

        // Fallback identity bone palette for non-skinned meshes
        std::array<Mat4, kMaxBones> identityBones{};
        for (auto& m : identityBones) m = Mat4::identity();
        const auto identityBoneAlloc = m_uploadRing.allocate(frameSlot, sizeof(identityBones), 16);
        std::memcpy(identityBoneAlloc.cpuPtr, identityBones.data(), sizeof(identityBones));

        // Reuse persistent zero-allocation scratch vectors!
        m_opaqueItems.clear();
        m_waterItems.clear();
        m_refractiveItems.clear();
        m_gpuInstances.clear();
        m_instancedBatches.clear();
        m_rtInstances.clear();

        struct InstCandidate
        {
            ID3D12PipelineState* pso{ nullptr };
            const Mesh* mesh{ nullptr };
            const Material* material{ nullptr };
            u32 indexStart{ 0 };
            u32 indexCount{ 0 };
            Mat4 world{ Mat4::identity() };
            Mat4 normalMat{ Mat4::identity() };
            Vec4 colorTint{ 1.0f, 1.0f, 1.0f, 1.0f };
            AABB worldAabb{};
            bool castShadows{ true };
            bool doubleSided{ false };
            bool alphaTestShadow{ false };
            bool hasOutline{ false };
            f32  camDistSq{ 0.0f };
        };
        std::vector<InstCandidate> instCandidates;
        instCandidates.reserve(256);

        // Halton(2,3) 16-phase sub-pixel projection jitter for Temporal Anti-Aliasing (TAA)
        const Mat4 unjitteredViewProj = camera.view * camera.proj;
        Mat4 activeProj = camera.proj;
        if (m_settings.taaEnabled && vpExt.width > 0 && vpExt.height > 0)
        {
            const u32 jIdx = m_frameIndex & 15u;
            activeProj.m._31 += (kHalton2[jIdx] - 0.5f) * 2.0f / static_cast<f32>(vpExt.width);
            activeProj.m._32 += (kHalton3[jIdx] - 0.5f) * -2.0f / static_cast<f32>(vpExt.height);
        }
        const Mat4 viewProj = camera.view * activeProj;
        const Frustum frustum = Frustum::fromViewProj(unjitteredViewProj);
        u32 culledCount = 0;

        const u32 fallbackWhiteIdx  = assets.bindlessIndexOf(assets.whiteTexture(), 0);
        const u32 fallbackNormalIdx = assets.bindlessIndexOf(assets.flatNormalTexture(), 1);
        const bool wantDxr = m_rtScene.isSupported() && m_rtGiPso && m_settings.raytracingEnabled &&
                             (m_settings.rtSoftShadows || m_settings.rtAmbientOcclusion || m_settings.rtReflectionsEnabled);

        reg.each<ecs::TransformComponent, ecs::MeshRendererComponent>(
            [&](ecs::EntityId e, const auto& tr, const auto& mr) {
                const auto* tag = reg.tryGet<ecs::TagComponent>(e);
                if ((tag && !tag->active) || !mr.visible) return;
                if (const auto* wsc = reg.tryGet<ecs::WorldStreamCellComponent>(e); wsc && !wsc->streamedIn) return;
                const Mesh* mesh = assets.getMesh(mr.mesh);
                if (!mesh || !mesh->isUploaded()) return;

                bool isSkinned = false;
                D3D12_GPU_VIRTUAL_ADDRESS boneAddr = identityBoneAlloc.gpuAddress;
                if (const auto* anim = reg.tryGet<ecs::AnimatorComponent>(e); anim && anim->hasValidPose)
                {
                    isSkinned = true;
                    const auto bAlloc = m_uploadRing.allocate(frameSlot, sizeof(anim->skinMatrices), 16);
                    std::memcpy(bAlloc.cpuPtr, anim->skinMatrices.data(), sizeof(anim->skinMatrices));
                    boneAddr = bAlloc.gpuAddress;
                }

                const Material* fallbackMat = assets.getMaterial(mr.material);
                const bool primaryIsWater = (fallbackMat && fallbackMat->isWater);

                // Register static opaque meshes (architecture, landscape, trees, rocks, props) in Hardware DXR 1.1 TLAS!
                // Skinned characters keep razor-sharp skinned CSM shadows without bind-pose ray self-intersection.
                const bool isTerrain = (fallbackMat && fallbackMat->isTerrainSplat);
                if (wantDxr && !isSkinned && !primaryIsWater && (mr.castShadows || isTerrain))
                {
                    m_rtInstances.push_back(rhi::RtInstanceInput{
                        .mesh         = mesh,
                        .worldMatrix  = tr.worldMatrix,
                        .instanceId   = e.index,
                        .instanceMask = 0xFF,
                        .isOpaque     = true
                    });
                }

                AABB worldBox = mesh->bounds().transformed(tr.worldMatrix);
                if (isSkinned && worldBox.isValid())
                {
                    worldBox.min -= Vec3(0.8f);
                    worldBox.max += Vec3(0.8f);
                }

                const Mat4 normalMat = tr.worldMatrix.inverse().transposed();
                const auto& subMeshes = mesh->subMeshes();

                auto pushSubmesh = [&](u32 idxStart, u32 idxCount, u32 matSlot, const std::string& defMatName) {
                    const Material* m = fallbackMat;
                    if (matSlot < mr.materialOverrides.size() && !mr.materialOverrides[matSlot].empty())
                    {
                        if (const auto* ov = assets.getMaterial(assets.findMaterial(mr.materialOverrides[matSlot]))) m = ov;
                    }
                    else if (mr.useMeshSubmeshMaterials && !defMatName.empty())
                    {
                        if (const auto* smMat = assets.getMaterial(assets.findMaterial(defMatName))) m = smMat;
                    }

                    const bool wire = mr.wireframe || (m && m->wireframe) || m_settings.wireframeMode;
                    const bool isWater = (m && m->isWater);
                    const bool isRefractive = (m && m->isRefractive && m_settings.refractivePassEnabled && !wire);
                    const bool alphaTestShadow = (m && m->alphaCutoff > 0.01f);
                    const bool dblSided = (m && m->doubleSided);
                    bool isForwardOnly = isWater || wire || isRefractive;

                    ID3D12PipelineState* pso = m_gbufSolidPso.Get();
                    if (isWater)
                    {
                        pso = m_pbrWaterPso.Get();
                    }
                    else if (isRefractive)
                    {
                        pso = m_refractivePso.Get();
                    }
                    else if (wire)
                    {
                        pso = m_pbrWireframePso.Get();
                    }
                    else if (m && !m->prismShaderName.empty())
                    {
                        if (auto it = m_customMaterialPsos.find(m->prismShaderName); it != m_customMaterialPsos.end())
                        {
                            pso = it->second.Get();
                            isForwardOnly = true;
                        }
                    }
                    else if (dblSided)
                    {
                        pso = m_gbufDoubleSidedPso.Get();
                    }

                    u32 flags = 0u;
                    if (isSkinned) flags |= kMatFlagSkinned;
                    if (m && m->isTerrainSplat) flags |= kMatFlagTerrainSplat;
                    if (isWater) flags |= kMatFlagWater;
                    if (m && m->windStrength > 0.001f) flags |= kMatFlagFoliageWind;
                    if (m)
                    {
                        switch (m->shadingModel)
                        {
                        case ShadingModel::StylizedToon: flags |= kMatFlagShadingToon; break;
                        case ShadingModel::Foliage:      flags |= kMatFlagShadingFoliage; break;
                        case ShadingModel::Unlit:        flags |= kMatFlagShadingUnlit; break;
                        default: break;
                        }
                    }

                    const bool hasOutline = (!wire && !isWater && !isRefractive && m && m->outlineWidth > 0.001f);
                    const f32 camDistSq = worldBox.isValid()
                        ? (worldBox.center() - camera.position).lengthSq()
                        : (tr.worldPosition - camera.position).lengthSq();

                    // Eligible non-skinned opaque submeshes are collected for automatic Hardware GPU Instancing!
                    const bool canInstance = m_settings.hardwareInstancingEnabled &&
                        !isForwardOnly && !isSkinned && (e != selectedEntity) && !(m && m->isTerrainSplat);
                    if (canInstance)
                    {
                        instCandidates.push_back(InstCandidate{
                            .pso             = pso,
                            .mesh            = mesh,
                            .material        = m,
                            .indexStart      = idxStart,
                            .indexCount      = idxCount,
                            .world           = tr.worldMatrix,
                            .normalMat       = normalMat,
                            .colorTint       = mr.colorTint,
                            .worldAabb       = worldBox,
                            .castShadows     = mr.castShadows && !isWater && !isRefractive,
                            .doubleSided     = dblSided,
                            .alphaTestShadow = alphaTestShadow,
                            .hasOutline      = hasOutline,
                            .camDistSq       = camDistSq
                        });
                        return;
                    }

                    ObjectCBData obj{};
                    obj.world        = tr.worldMatrix;
                    obj.normalMatrix = normalMat;
                    obj.baseColor    = m ? Vec4(m->baseColor.x * mr.colorTint.x,
                                                m->baseColor.y * mr.colorTint.y,
                                                m->baseColor.z * mr.colorTint.z,
                                                m->baseColor.w * mr.colorTint.w)
                                         : mr.colorTint;
                    obj.pbrParams    = m ? Vec4(m->metallic, m->roughness, m->ao, m->normalStrength)
                                         : Vec4(0.0f, 0.5f, 1.0f, 0.0f);
                    obj.emissiveAndStrength  = m ? Vec4(m->emissiveColor, m->emissiveStrength) : Vec4(0, 0, 0, 0);
                    obj.uvAndSelection       = Vec4(m ? m->uvTiling.x : 1.0f, m ? m->uvTiling.y : 1.0f,
                                                    (e == selectedEntity) ? 1.0f : 0.0f, wire ? 1.0f : 0.0f);
                    obj.clearcoatAndUvOffset = m ? Vec4(m->clearcoat, m->clearcoatRoughness, m->uvOffset.x, m->uvOffset.y)
                                                 : Vec4(0.0f, 0.1f, 0.0f, 0.0f);
                    obj.specialParams        = m ? Vec4(m->subsurfaceStrength, m->windStrength, isWater ? 0.14f : 0.0f, 0.0f)
                                                 : Vec4(0.0f);
                    obj.textureIndices[0]    = m ? assets.bindlessIndexOf(m->albedoTexture, fallbackWhiteIdx) : fallbackWhiteIdx;
                    obj.textureIndices[1]    = m ? assets.bindlessIndexOf(m->normalTexture, fallbackNormalIdx) : fallbackNormalIdx;
                    obj.textureIndices[2]    = m ? assets.bindlessIndexOf(m->metallicRoughnessTexture, fallbackWhiteIdx) : fallbackWhiteIdx;
                    obj.textureIndices[3]    = flags;
                    obj.styleParams0         = m ? Vec4(m->toonSteps, m->toonSmoothness, m->rimStrength, m->foliageTranslucency)
                                                 : Vec4(3.0f, 0.08f, 0.45f, 0.0f);
                    obj.styleParams1         = m ? Vec4(m->outlineColor, m->outlineWidth)
                                                 : Vec4(0.10f, 0.06f, 0.08f, 0.0f);

                    DrawItem di{
                        .pso             = pso,
                        .mesh            = mesh,
                        .material        = m,
                        .indexStart      = idxStart,
                        .indexCount      = idxCount,
                        .objCbAddr       = m_uploadRing.allocateConstant(frameSlot, obj).gpuAddress,
                        .bonePaletteAddr = boneAddr,
                        .worldAabb       = worldBox,
                        .castShadows     = mr.castShadows && !isWater && !isRefractive,
                        .wireframe       = wire,
                        .doubleSided     = dblSided,
                        .isWater         = isWater,
                        .isRefractive    = isRefractive,
                        .alphaTestShadow = alphaTestShadow,
                        .isForwardOnly   = isForwardOnly,
                        .hasOutline      = hasOutline,
                        .isSkinned       = isSkinned,
                        .cameraDistSq    = camDistSq
                    };
                    if (isWater)           m_waterItems.push_back(di);
                    else if (isRefractive) m_refractiveItems.push_back(di);
                    else                   m_opaqueItems.push_back(di);
                };

                if (subMeshes.empty())
                {
                    pushSubmesh(0, mesh->indexCount(), 0, "");
                }
                else
                {
                    for (const auto& sm : subMeshes)
                    {
                        if (sm.indexCount == 0) continue;
                        pushSubmesh(sm.indexStart, sm.indexCount, sm.materialSlot, sm.defaultMaterialName);
                    }
                }
            });

        // Automatic Hardware GPU Instanced Draw Batching (groups repeated Mesh+Submesh+Material into single DrawIndexedInstanced!)
        u32 totalInstancedObjs = 0;
        if (!instCandidates.empty())
        {
            std::sort(instCandidates.begin(), instCandidates.end(), [](const InstCandidate& a, const InstCandidate& b) {
                if (a.pso != b.pso) return a.pso < b.pso;
                if (a.mesh != b.mesh) return a.mesh < b.mesh;
                if (a.indexStart != b.indexStart) return a.indexStart < b.indexStart;
                if (a.indexCount != b.indexCount) return a.indexCount < b.indexCount;
                if (a.material != b.material) return a.material < b.material;
                return a.castShadows < b.castShadows;
            });

            usize i = 0;
            while (i < instCandidates.size())
            {
                const auto& head = instCandidates[i];
                usize j = i + 1;
                while (j < instCandidates.size() &&
                       instCandidates[j].pso == head.pso &&
                       instCandidates[j].mesh == head.mesh &&
                       instCandidates[j].indexStart == head.indexStart &&
                       instCandidates[j].indexCount == head.indexCount &&
                       instCandidates[j].material == head.material &&
                       instCandidates[j].castShadows == head.castShadows)
                {
                    ++j;
                }

                const Material* m = head.material;
                u32 flags = 0u;
                if (m && m->windStrength > 0.001f) flags |= kMatFlagFoliageWind;
                if (m)
                {
                    switch (m->shadingModel)
                    {
                    case ShadingModel::StylizedToon: flags |= kMatFlagShadingToon; break;
                    case ShadingModel::Foliage:      flags |= kMatFlagShadingFoliage; break;
                    case ShadingModel::Unlit:        flags |= kMatFlagShadingUnlit; break;
                    default: break;
                    }
                }

                const usize runLen = j - i;
                if (runLen >= 2)
                {
                    const u32 instBase = static_cast<u32>(m_gpuInstances.size());
                    AABB combBox{};
                    f32 minDistSq = 1e30f;
                    for (usize k = i; k < j; ++k)
                    {
                        const auto& c = instCandidates[k];
                        m_gpuInstances.push_back(GpuInstanceData{ c.world, c.normalMat, c.colorTint });
                        if (c.worldAabb.isValid())
                        {
                            combBox.expand(c.worldAabb.min);
                            combBox.expand(c.worldAabb.max);
                        }
                        minDistSq = (std::min)(minDistSq, c.camDistSq);
                    }

                    ObjectCBData obj{};
                    obj.world                = Mat4::identity();
                    obj.normalMatrix         = Mat4::identity();
                    obj.baseColor            = m ? m->baseColor : Vec4(1.0f, 1.0f, 1.0f, 1.0f);
                    obj.pbrParams            = m ? Vec4(m->metallic, m->roughness, m->ao, m->normalStrength)
                                                 : Vec4(0.0f, 0.5f, 1.0f, 0.0f);
                    obj.emissiveAndStrength  = m ? Vec4(m->emissiveColor, m->emissiveStrength) : Vec4(0, 0, 0, 0);
                    obj.uvAndSelection       = Vec4(m ? m->uvTiling.x : 1.0f, m ? m->uvTiling.y : 1.0f, 0.0f, 0.0f);
                    obj.clearcoatAndUvOffset = m ? Vec4(m->clearcoat, m->clearcoatRoughness, m->uvOffset.x, m->uvOffset.y)
                                                 : Vec4(0.0f, 0.1f, 0.0f, 0.0f);
                    obj.specialParams        = m ? Vec4(m->subsurfaceStrength, m->windStrength, 0.0f, static_cast<f32>(instBase))
                                                 : Vec4(0.0f, 0.0f, 0.0f, static_cast<f32>(instBase));
                    obj.textureIndices[0]    = m ? assets.bindlessIndexOf(m->albedoTexture, fallbackWhiteIdx) : fallbackWhiteIdx;
                    obj.textureIndices[1]    = m ? assets.bindlessIndexOf(m->normalTexture, fallbackNormalIdx) : fallbackNormalIdx;
                    obj.textureIndices[2]    = m ? assets.bindlessIndexOf(m->metallicRoughnessTexture, fallbackWhiteIdx) : fallbackWhiteIdx;
                    obj.textureIndices[3]    = flags | kMatFlagInstanced;
                    obj.styleParams0         = m ? Vec4(m->toonSteps, m->toonSmoothness, m->rimStrength, m->foliageTranslucency)
                                                 : Vec4(3.0f, 0.08f, 0.45f, 0.0f);
                    obj.styleParams1         = m ? Vec4(m->outlineColor, m->outlineWidth)
                                                 : Vec4(0.10f, 0.06f, 0.08f, 0.0f);

                    m_instancedBatches.push_back(InstancedBatch{
                        .pso             = head.pso,
                        .mesh            = head.mesh,
                        .material        = m,
                        .indexStart      = head.indexStart,
                        .indexCount      = head.indexCount,
                        .objCbAddr       = m_uploadRing.allocateConstant(frameSlot, obj).gpuAddress,
                        .instanceBase    = instBase,
                        .instanceCount   = static_cast<u32>(runLen),
                        .combinedAabb    = combBox,
                        .castShadows     = head.castShadows,
                        .doubleSided     = head.doubleSided,
                        .alphaTestShadow = head.alphaTestShadow,
                        .hasOutline      = head.hasOutline,
                        .minCamDistSq    = minDistSq
                    });
                    totalInstancedObjs += static_cast<u32>(runLen);
                }
                else
                {
                    ObjectCBData obj{};
                    obj.world        = head.world;
                    obj.normalMatrix = head.normalMat;
                    obj.baseColor    = m ? Vec4(m->baseColor.x * head.colorTint.x,
                                                m->baseColor.y * head.colorTint.y,
                                                m->baseColor.z * head.colorTint.z,
                                                m->baseColor.w * head.colorTint.w)
                                         : head.colorTint;
                    obj.pbrParams    = m ? Vec4(m->metallic, m->roughness, m->ao, m->normalStrength)
                                         : Vec4(0.0f, 0.5f, 1.0f, 0.0f);
                    obj.emissiveAndStrength  = m ? Vec4(m->emissiveColor, m->emissiveStrength) : Vec4(0, 0, 0, 0);
                    obj.uvAndSelection       = Vec4(m ? m->uvTiling.x : 1.0f, m ? m->uvTiling.y : 1.0f, 0.0f, 0.0f);
                    obj.clearcoatAndUvOffset = m ? Vec4(m->clearcoat, m->clearcoatRoughness, m->uvOffset.x, m->uvOffset.y)
                                                 : Vec4(0.0f, 0.1f, 0.0f, 0.0f);
                    obj.specialParams        = m ? Vec4(m->subsurfaceStrength, m->windStrength, 0.0f, 0.0f)
                                                 : Vec4(0.0f);
                    obj.textureIndices[0]    = m ? assets.bindlessIndexOf(m->albedoTexture, fallbackWhiteIdx) : fallbackWhiteIdx;
                    obj.textureIndices[1]    = m ? assets.bindlessIndexOf(m->normalTexture, fallbackNormalIdx) : fallbackNormalIdx;
                    obj.textureIndices[2]    = m ? assets.bindlessIndexOf(m->metallicRoughnessTexture, fallbackWhiteIdx) : fallbackWhiteIdx;
                    obj.textureIndices[3]    = flags;
                    obj.styleParams0         = m ? Vec4(m->toonSteps, m->toonSmoothness, m->rimStrength, m->foliageTranslucency)
                                                 : Vec4(3.0f, 0.08f, 0.45f, 0.0f);
                    obj.styleParams1         = m ? Vec4(m->outlineColor, m->outlineWidth)
                                                 : Vec4(0.10f, 0.06f, 0.08f, 0.0f);

                    m_opaqueItems.push_back(DrawItem{
                        .pso             = head.pso,
                        .mesh            = head.mesh,
                        .material        = m,
                        .indexStart      = head.indexStart,
                        .indexCount      = head.indexCount,
                        .objCbAddr       = m_uploadRing.allocateConstant(frameSlot, obj).gpuAddress,
                        .bonePaletteAddr = identityBoneAlloc.gpuAddress,
                        .worldAabb       = head.worldAabb,
                        .castShadows     = head.castShadows,
                        .wireframe       = false,
                        .doubleSided     = head.doubleSided,
                        .isWater         = false,
                        .isRefractive    = false,
                        .alphaTestShadow = head.alphaTestShadow,
                        .isForwardOnly   = false,
                        .hasOutline      = head.hasOutline,
                        .isSkinned       = false,
                        .cameraDistSq    = head.camDistSq
                    });
                }
                i = j;
            }
        }

        // Upload contiguous GPU instance buffer (always allocate at least 1 dummy entry for strict D3D12 GBV safety)
        if (m_gpuInstances.empty())
        {
            m_gpuInstances.push_back(GpuInstanceData{ Mat4::identity(), Mat4::identity(), { 1.0f, 1.0f, 1.0f, 1.0f } });
        }
        const auto instancesAlloc = m_uploadRing.allocate(frameSlot, m_gpuInstances.size() * sizeof(GpuInstanceData), 16);
        std::memcpy(instancesAlloc.cpuPtr, m_gpuInstances.data(), m_gpuInstances.size() * sizeof(GpuInstanceData));
        const D3D12_GPU_VIRTUAL_ADDRESS instancesGpuAddr = instancesAlloc.gpuAddress;

        // Sort instanced batches front-to-back per PSO too
        if (m_settings.earlyZFrontToBackSort)
        {
            std::sort(m_instancedBatches.begin(), m_instancedBatches.end(), [](const InstancedBatch& a, const InstancedBatch& b) {
                if (a.pso != b.pso) return a.pso < b.pso;
                return a.minCamDistSq < b.minCamDistSq;
            });
        }

        // GPU Efficiency Sort: Minimize PSO switches AND draw front-to-back for Hardware Early-Z overdraw rejection!
        if (m_settings.earlyZFrontToBackSort)
        {
            std::sort(m_opaqueItems.begin(), m_opaqueItems.end(), [](const DrawItem& a, const DrawItem& b) {
                if (a.pso != b.pso) return a.pso < b.pso;
                return a.cameraDistSq < b.cameraDistSq;
            });
        }
        else
        {
            std::sort(m_opaqueItems.begin(), m_opaqueItems.end(), [](const DrawItem& a, const DrawItem& b) {
                if (a.pso != b.pso) return a.pso < b.pso;
                if (a.mesh != b.mesh) return a.mesh < b.mesh;
                return a.material < b.material;
            });
        }

        // =====================================================================
        // PASS 0.5: Hardware DXR 1.1 TLAS Build (Triple-Buffered RT Acceleration Structure)
        // =====================================================================
        bool dxrActiveThisFrame = false;
        if (wantDxr && !m_rtInstances.empty())
        {
            m_cmdCtx.beginGpuPass("DXR_TLASBuild");
            dxrActiveThisFrame = m_rtScene.buildTlas(m_cmdCtx, frameSlot, m_rtInstances);
            m_cmdCtx.endGpuPass();
        }

        // Gather Dynamic Scene Lights (up to 128 deferred Point & Spot lights) + Allocate 32-Tile Local Shadow Atlas!
        m_gpuLights.clear();
        m_localShadowTiles.clear();
        struct LocalLightCandidate
        {
            usize gpuIndex{ 0 };
            ecs::LightType type{ ecs::LightType::Point };
            Vec3 pos{};
            Vec3 dir{};
            f32 range{ 16.0f };
            f32 outerConeDeg{ 32.0f };
            f32 camDistSq{ 0.0f };
        };
        std::vector<LocalLightCandidate> spotShadowCands;
        std::vector<LocalLightCandidate> pointShadowCands;

        reg.each<ecs::TransformComponent, ecs::LightComponent>(
            [&](ecs::EntityId e, const auto& tr, const auto& lc) {
                const auto* tag = reg.tryGet<ecs::TagComponent>(e);
                if ((tag && !tag->active) || !lc.enabled) return;
                if (m_gpuLights.size() >= 128) return;

                const usize idx = m_gpuLights.size();
                GpuLightData gl{};
                gl.positionAndType   = Vec4(tr.worldPosition, static_cast<f32>(static_cast<u32>(lc.type)));
                gl.directionAndRange = Vec4(tr.forward(), lc.range);
                gl.colorAndIntensity = Vec4(lc.color, lc.intensity);
                gl.spotParams        = Vec4(std::cos(lc.innerConeDeg * kDegToRad),
                                            std::cos(lc.outerConeDeg * kDegToRad),
                                            -1.0f, // Shadow tile base index (-1 = unshadowed)
                                            lc.castShadows ? 1.0f : 0.0f);
                m_gpuLights.push_back(gl);

                if (m_settings.localShadowsEnabled && lc.castShadows && lc.intensity > 0.25f)
                {
                    LocalLightCandidate cand{
                        .gpuIndex = idx, .type = lc.type, .pos = tr.worldPosition, .dir = tr.forward(),
                        .range = (std::max)(lc.range, 2.0f), .outerConeDeg = std::clamp(lc.outerConeDeg, 8.0f, 82.0f),
                        .camDistSq = (tr.worldPosition - camera.position).lengthSq()
                    };
                    if (lc.type == ecs::LightType::Spot)       spotShadowCands.push_back(cand);
                    else if (lc.type == ecs::LightType::Point) pointShadowCands.push_back(cand);
                }
            });

        // Prioritize closest Spot lights (1 tile each, up to 8) then closest Point lights (6 cube-face tiles each, up to 4 = 24 tiles!)
        auto byCamDist = [](const LocalLightCandidate& a, const LocalLightCandidate& b) { return a.camDistSq < b.camDistSq; };
        std::sort(spotShadowCands.begin(), spotShadowCands.end(), byCamDist);
        std::sort(pointShadowCands.begin(), pointShadowCands.end(), byCamDist);

        auto pushAtlasTile = [&](const Mat4& vpMat) -> u32 {
            const u32 tIdx = static_cast<u32>(m_localShadowTiles.size());
            const f32 col  = static_cast<f32>(tIdx % 8u);
            const f32 row  = static_cast<f32>(tIdx / 8u);
            m_localShadowTiles.push_back(LocalShadowTileData{
                .viewProj = vpMat,
                .uvBounds = Vec4(col / 8.0f, row / 4.0f, 1.0f / 8.0f, 1.0f / 4.0f)
            });
            return tIdx;
        };

        for (const auto& sc : spotShadowCands)
        {
            if (m_localShadowTiles.size() + 1u > kMaxLocalShadowTiles) break;
            const Vec3 up = (std::abs(sc.dir.y) > 0.96f) ? Vec3::unitZ() : Vec3::unitY();
            const Mat4 lView = Mat4::lookAtLH(sc.pos, sc.pos + sc.dir, up);
            const Mat4 lProj = Mat4::perspectiveLH((std::min)(160.0f, sc.outerConeDeg * 2.1f) * kDegToRad, 1.0f, 0.25f, sc.range);
            const u32 tileIdx = pushAtlasTile(lView * lProj);
            m_gpuLights[sc.gpuIndex].spotParams.z = static_cast<f32>(tileIdx);
        }

        static constexpr Vec3 kCubeDirs[6] = {
            {  1,  0,  0 }, { -1,  0,  0 },
            {  0,  1,  0 }, {  0, -1,  0 },
            {  0,  0,  1 }, {  0,  0, -1 }
        };
        static constexpr Vec3 kCubeUps[6] = {
            {  0,  1,  0 }, {  0,  1,  0 },
            {  0,  0, -1 }, {  0,  0,  1 },
            {  0,  1,  0 }, {  0,  1,  0 }
        };
        for (const auto& pc : pointShadowCands)
        {
            if (m_localShadowTiles.size() + 6u > kMaxLocalShadowTiles) break;
            const u32 baseTile = static_cast<u32>(m_localShadowTiles.size());
            const Mat4 pProj = Mat4::perspectiveLH(90.6f * kDegToRad, 1.0f, 0.25f, pc.range);
            for (int f = 0; f < 6; ++f)
            {
                const Mat4 pView = Mat4::lookAtLH(pc.pos, pc.pos + kCubeDirs[f], kCubeUps[f]);
                pushAtlasTile(pView * pProj);
            }
            m_gpuLights[pc.gpuIndex].spotParams.z = static_cast<f32>(baseTile);
        }

        const u32 localTileCount = static_cast<u32>(m_localShadowTiles.size());
        if (m_localShadowTiles.empty()) m_localShadowTiles.push_back(LocalShadowTileData{});
        const auto localTilesAlloc = m_uploadRing.allocate(frameSlot, m_localShadowTiles.size() * sizeof(LocalShadowTileData), 16);
        std::memcpy(localTilesAlloc.cpuPtr, m_localShadowTiles.data(), m_localShadowTiles.size() * sizeof(LocalShadowTileData));

        const u32 lightCount = static_cast<u32>(m_gpuLights.size());
        if (m_gpuLights.empty()) m_gpuLights.push_back(GpuLightData{});
        const auto lightsAlloc = m_uploadRing.allocate(frameSlot, m_gpuLights.size() * sizeof(GpuLightData), 16);
        std::memcpy(lightsAlloc.cpuPtr, m_gpuLights.data(), m_gpuLights.size() * sizeof(GpuLightData));

        // 4-Cascade Shadow Atlas matrices
        const f32 baseHalf = (std::max)(env.shadowOrthoHalfSize, 12.0f);
        const std::array<f32, 4> cascadeSplits = { 12.0f, 30.0f, 68.0f, 165.0f };
        const std::array<f32, 4> cascadeRadii  = { 11.0f, 24.0f, 52.0f, (std::max)(baseHalf * 3.8f, 110.0f) };
        const std::array<f32, 4> cascadeFwdOff = { 6.0f,  18.0f, 40.0f, 68.0f };

        std::array<Mat4, 4> cascadeVPs{};
        const u32 tileRes = kShadowMapSize / 2;
        for (u32 c = 0; c < 4; ++c)
        {
            const Vec3 focus = camera.position + camera.forward * cascadeFwdOff[c];
            cascadeVPs[c] = computeCascadeLightViewProj(sunDir, focus, cascadeRadii[c], tileRes);
        }

        FrameCBData frameCB{};
        frameCB.view                  = camera.view;
        frameCB.proj                  = activeProj;
        frameCB.viewProj              = viewProj;
        frameCB.invViewProj           = viewProj.inverse();
        for (u32 c = 0; c < 4; ++c) frameCB.cascadeViewProj[c] = cascadeVPs[c];
        frameCB.cascadeSplits         = { cascadeSplits[0], cascadeSplits[1], cascadeSplits[2], cascadeSplits[3] };
        frameCB.cameraPosAndTime      = Vec4(camera.position, elapsedTime);
        frameCB.sunDirAndIntensity    = Vec4(sunDir, env.sunIntensity);
        frameCB.sunColorAndShadowBias = Vec4(env.sunColor, env.shadowBias);
        frameCB.skyZenithAndAmbient   = Vec4(env.skyZenith, env.ambientIblStrength);
        frameCB.skyHorizonAndFogStart = Vec4(env.skyHorizon, env.fogStart);
        frameCB.groundColorAndFogDens = Vec4(env.groundBounce, env.fogDensity);
        frameCB.shadowParams          = Vec4(1.0f / static_cast<f32>(kShadowMapSize),
                                             env.shadowStrength,
                                             env.shadowsEnabled ? 1.0f : 0.0f,
                                             env.shadowNormalBias);
        frameCB.cloudAndWindParams    = Vec4(env.cloudCoverage, env.cloudSpeed, env.windStrength, env.waterLevel);
        frameCB.lightMeta[0]          = lightCount;
        frameCB.lightMeta[1]          = static_cast<u32>(m_settings.debugViewMode);
        frameCB.lightMeta[2]          = 4u;
        frameCB.lightMeta[3]          = 1u;
        frameCB.weatherParams         = Vec4(env.snowCoverage, env.weatherWetness, env.pomStrength, env.snowTrailDepth);
        frameCB.snowTrailBounds       = Vec4(m_snowTrailCenterXZ.x, m_snowTrailCenterXZ.y, 44.0f, env.snowTrailEnabled ? 1.0f : 0.0f);
        frameCB.playerPosAndRadius    = Vec4(playerWorldPos, 1.35f);
        const auto frameCbAlloc = m_uploadRing.allocateConstant(frameSlot, frameCB);

        u32 shadowDraws = 0, mainDraws = 0, totalTris = 0;

        // =====================================================================
        // PASS 1: 4-Cascade Directional Shadow Atlas
        // =====================================================================
        if (env.shadowsEnabled)
        {
            m_cmdCtx.beginGpuPass("CSMShadows");
            m_cmdCtx.transition(m_shadowMap.native(), m_shadowMap.state(), D3D12_RESOURCE_STATE_DEPTH_WRITE);
            m_cmdCtx.flushBarriers();

            const D3D12_CPU_DESCRIPTOR_HANDLE shDsv = m_shadowMap.dsv().cpu;
            cmd->OMSetRenderTargets(0, nullptr, FALSE, &shDsv);
            cmd->ClearDepthStencilView(shDsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);

            cmd->SetGraphicsRootSignature(m_shadowRS.Get());
            cmd->SetGraphicsRootDescriptorTable(3, m_device.srvHeap().handleAt(0).gpu);
            cmd->SetGraphicsRootShaderResourceView(4, instancesGpuAddr);
            cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

            for (u32 c = 0; c < 4; ++c)
            {
                const LONG ox = static_cast<LONG>((c % 2) * tileRes);
                const LONG oy = static_cast<LONG>((c / 2) * tileRes);
                const D3D12_VIEWPORT qVp{ static_cast<f32>(ox), static_cast<f32>(oy), static_cast<f32>(tileRes), static_cast<f32>(tileRes), 0.0f, 1.0f };
                const D3D12_RECT qSc{ ox, oy, ox + static_cast<LONG>(tileRes), oy + static_cast<LONG>(tileRes) };
                cmd->RSSetViewports(1, &qVp);
                cmd->RSSetScissorRects(1, &qSc);

                const auto shCb = m_uploadRing.allocateConstant(frameSlot, ShadowCBData{ cascadeVPs[c], { elapsedTime, env.windStrength, 0.45f, 0.0f } });
                cmd->SetGraphicsRootConstantBufferView(0, shCb.gpuAddress);

                ID3D12PipelineState* boundShPso = nullptr;
                const Mesh* boundShadowMesh = nullptr;
                for (const auto& item : m_opaqueItems)
                {
                    if (!item.castShadows) continue;
                    ID3D12PipelineState* targetShPso = item.alphaTestShadow ? m_shadowAlphaTestPso.Get() : m_shadowPso.Get();
                    if (targetShPso != boundShPso) { cmd->SetPipelineState(targetShPso); boundShPso = targetShPso; }
                    if (item.mesh != boundShadowMesh)
                    {
                        const auto vbv = item.mesh->vertexBufferView();
                        const auto ibv = item.mesh->indexBufferView();
                        cmd->IASetVertexBuffers(0, 1, &vbv);
                        cmd->IASetIndexBuffer(&ibv);
                        boundShadowMesh = item.mesh;
                    }
                    cmd->SetGraphicsRootConstantBufferView(1, item.objCbAddr);
                    cmd->SetGraphicsRootShaderResourceView(2, item.bonePaletteAddr);
                    cmd->DrawIndexedInstanced(item.indexCount, 1, item.indexStart, 0, 0);
                    ++shadowDraws;
                }
                for (const auto& batch : m_instancedBatches)
                {
                    if (!batch.castShadows) continue;
                    ID3D12PipelineState* targetShPso = batch.alphaTestShadow ? m_shadowAlphaTestPso.Get() : m_shadowPso.Get();
                    if (targetShPso != boundShPso) { cmd->SetPipelineState(targetShPso); boundShPso = targetShPso; }
                    if (batch.mesh != boundShadowMesh)
                    {
                        const auto vbv = batch.mesh->vertexBufferView();
                        const auto ibv = batch.mesh->indexBufferView();
                        cmd->IASetVertexBuffers(0, 1, &vbv);
                        cmd->IASetIndexBuffer(&ibv);
                        boundShadowMesh = batch.mesh;
                    }
                    cmd->SetGraphicsRootConstantBufferView(1, batch.objCbAddr);
                    cmd->SetGraphicsRootShaderResourceView(2, identityBoneAlloc.gpuAddress);
                    cmd->DrawIndexedInstanced(batch.indexCount, batch.instanceCount, batch.indexStart, 0, 0);
                    ++shadowDraws;
                }
            }

            m_cmdCtx.transition(m_shadowMap.native(), m_shadowMap.state(),
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();
        }
        else
        {
            m_cmdCtx.transition(m_shadowMap.native(), m_shadowMap.state(),
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
        }

        // =====================================================================
        // PASS 1.5: 32-Tile Local Point/Spot Shadow Atlas (Frustum-Culled per Tile!)
        // =====================================================================
        if (m_settings.localShadowsEnabled && localTileCount > 0)
        {
            m_cmdCtx.beginGpuPass("LocalShadowAtlas");
            m_cmdCtx.transition(m_localShadowAtlas.native(), m_localShadowAtlas.state(), D3D12_RESOURCE_STATE_DEPTH_WRITE);
            m_cmdCtx.flushBarriers();

            const D3D12_CPU_DESCRIPTOR_HANDLE lDsv = m_localShadowAtlas.dsv().cpu;
            cmd->OMSetRenderTargets(0, nullptr, FALSE, &lDsv);
            cmd->ClearDepthStencilView(lDsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);

            cmd->SetGraphicsRootSignature(m_shadowRS.Get());
            cmd->SetGraphicsRootDescriptorTable(3, m_device.srvHeap().handleAt(0).gpu);
            cmd->SetGraphicsRootShaderResourceView(4, instancesGpuAddr);
            cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

            for (u32 t = 0; t < localTileCount; ++t)
            {
                const LONG ox = static_cast<LONG>((t % 8u) * kLocalShadowTileSize);
                const LONG oy = static_cast<LONG>((t / 8u) * kLocalShadowTileSize);
                const D3D12_VIEWPORT lVp{ static_cast<f32>(ox), static_cast<f32>(oy),
                                          static_cast<f32>(kLocalShadowTileSize), static_cast<f32>(kLocalShadowTileSize), 0.0f, 1.0f };
                const D3D12_RECT lSc{ ox, oy, ox + static_cast<LONG>(kLocalShadowTileSize), oy + static_cast<LONG>(kLocalShadowTileSize) };
                cmd->RSSetViewports(1, &lVp);
                cmd->RSSetScissorRects(1, &lSc);

                const Frustum tileFrustum = Frustum::fromViewProj(m_localShadowTiles[t].viewProj);
                const auto shCb = m_uploadRing.allocateConstant(frameSlot, ShadowCBData{
                    m_localShadowTiles[t].viewProj, { elapsedTime, env.windStrength, 0.45f, 0.0f }
                });
                cmd->SetGraphicsRootConstantBufferView(0, shCb.gpuAddress);

                ID3D12PipelineState* boundShPso = nullptr;
                const Mesh* boundShadowMesh = nullptr;
                for (const auto& item : m_opaqueItems)
                {
                    if (!item.castShadows) continue;
                    if (item.worldAabb.isValid() && !tileFrustum.intersects(item.worldAabb)) continue;
                    ID3D12PipelineState* targetShPso = item.alphaTestShadow ? m_shadowAlphaTestPso.Get() : m_shadowPso.Get();
                    if (targetShPso != boundShPso) { cmd->SetPipelineState(targetShPso); boundShPso = targetShPso; }
                    if (item.mesh != boundShadowMesh)
                    {
                        const auto vbv = item.mesh->vertexBufferView();
                        const auto ibv = item.mesh->indexBufferView();
                        cmd->IASetVertexBuffers(0, 1, &vbv);
                        cmd->IASetIndexBuffer(&ibv);
                        boundShadowMesh = item.mesh;
                    }
                    cmd->SetGraphicsRootConstantBufferView(1, item.objCbAddr);
                    cmd->SetGraphicsRootShaderResourceView(2, item.bonePaletteAddr);
                    cmd->DrawIndexedInstanced(item.indexCount, 1, item.indexStart, 0, 0);
                    ++shadowDraws;
                }
                for (const auto& batch : m_instancedBatches)
                {
                    if (!batch.castShadows) continue;
                    if (batch.combinedAabb.isValid() && !tileFrustum.intersects(batch.combinedAabb)) continue;
                    ID3D12PipelineState* targetShPso = batch.alphaTestShadow ? m_shadowAlphaTestPso.Get() : m_shadowPso.Get();
                    if (targetShPso != boundShPso) { cmd->SetPipelineState(targetShPso); boundShPso = targetShPso; }
                    if (batch.mesh != boundShadowMesh)
                    {
                        const auto vbv = batch.mesh->vertexBufferView();
                        const auto ibv = batch.mesh->indexBufferView();
                        cmd->IASetVertexBuffers(0, 1, &vbv);
                        cmd->IASetIndexBuffer(&ibv);
                        boundShadowMesh = batch.mesh;
                    }
                    cmd->SetGraphicsRootConstantBufferView(1, batch.objCbAddr);
                    cmd->SetGraphicsRootShaderResourceView(2, identityBoneAlloc.gpuAddress);
                    cmd->DrawIndexedInstanced(batch.indexCount, batch.instanceCount, batch.indexStart, 0, 0);
                    ++shadowDraws;
                }
            }

            m_cmdCtx.transition(m_localShadowAtlas.native(), m_localShadowAtlas.state(),
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();
        }
        else
        {
            m_cmdCtx.transition(m_localShadowAtlas.native(), m_localShadowAtlas.state(),
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
        }

        // =====================================================================
        // PASS 2: Deferred PBR G-Buffer Geometry Pass (4 High-Precision MRTs + Depth)
        // =====================================================================
        const D3D12_VIEWPORT vp{ 0.0f, 0.0f, static_cast<f32>(vpExt.width), static_cast<f32>(vpExt.height), 0.0f, 1.0f };
        const D3D12_RECT scissor{ 0, 0, static_cast<LONG>(vpExt.width), static_cast<LONG>(vpExt.height) };
        const D3D12_CPU_DESCRIPTOR_HANDLE hdrRtv  = m_hdrColor.rtv().cpu;
        const D3D12_CPU_DESCRIPTOR_HANDLE mainDsv = m_mainDepth.dsv().cpu;
        const D3D12_CPU_DESCRIPTOR_HANDLE gbufRtvs[4] = {
            m_gbufAlbedoMetal.rtv().cpu,
            m_gbufNormalRough.rtv().cpu,
            m_gbufEmissiveAo.rtv().cpu,
            m_gbufSurfaceMeta.rtv().cpu
        };

        m_cmdCtx.beginGpuPass("GBufferPass");
        m_cmdCtx.transition(m_gbufAlbedoMetal.native(), m_gbufAlbedoMetal.state(), D3D12_RESOURCE_STATE_RENDER_TARGET);
        m_cmdCtx.transition(m_gbufNormalRough.native(), m_gbufNormalRough.state(), D3D12_RESOURCE_STATE_RENDER_TARGET);
        m_cmdCtx.transition(m_gbufEmissiveAo.native(),  m_gbufEmissiveAo.state(),  D3D12_RESOURCE_STATE_RENDER_TARGET);
        m_cmdCtx.transition(m_gbufSurfaceMeta.native(), m_gbufSurfaceMeta.state(), D3D12_RESOURCE_STATE_RENDER_TARGET);
        m_cmdCtx.transition(m_mainDepth.native(),       m_mainDepth.state(),       D3D12_RESOURCE_STATE_DEPTH_WRITE);
        m_cmdCtx.flushBarriers();

        const f32 clrAlb[4]  = { 0.0f, 0.0f, 0.0f, 0.0f };
        const f32 clrNorm[4] = { 0.0f, 1.0f, 0.0f, 1.0f };
        const f32 clrEm[4]   = { 0.0f, 0.0f, 0.0f, 1.0f };
        const f32 clrMeta[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        cmd->OMSetRenderTargets(4, gbufRtvs, FALSE, &mainDsv);
        cmd->ClearRenderTargetView(gbufRtvs[0], clrAlb,  0, nullptr);
        cmd->ClearRenderTargetView(gbufRtvs[1], clrNorm, 0, nullptr);
        cmd->ClearRenderTargetView(gbufRtvs[2], clrEm,   0, nullptr);
        cmd->ClearRenderTargetView(gbufRtvs[3], clrMeta, 0, nullptr);
        cmd->ClearDepthStencilView(mainDsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
        cmd->RSSetViewports(1, &vp);
        cmd->RSSetScissorRects(1, &scissor);

        cmd->SetGraphicsRootSignature(m_pbrRS.Get());
        cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        cmd->SetGraphicsRootConstantBufferView(0, frameCbAlloc.gpuAddress);
        cmd->SetGraphicsRootShaderResourceView(2, lightsAlloc.gpuAddress);
        cmd->SetGraphicsRootDescriptorTable(3, m_shadowMap.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(4, m_device.srvHeap().handleAt(0).gpu);
        cmd->SetGraphicsRootDescriptorTable(6, m_brdfLut.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(7, m_envMap.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(8, m_snowTrailMap.srv().gpu);
        cmd->SetGraphicsRootShaderResourceView(9, instancesGpuAddr);

        ID3D12PipelineState* boundPso = nullptr;
        const Mesh* boundMesh = nullptr;
        for (const auto& item : m_opaqueItems)
        {
            if (item.isForwardOnly) continue;
            if (m_settings.frustumCulling && !frustum.intersects(item.worldAabb))
            {
                ++culledCount;
                continue;
            }
            if (item.pso != boundPso)
            {
                cmd->SetPipelineState(item.pso);
                boundPso = item.pso;
            }
            if (item.mesh != boundMesh)
            {
                const auto vbv = item.mesh->vertexBufferView();
                const auto ibv = item.mesh->indexBufferView();
                cmd->IASetVertexBuffers(0, 1, &vbv);
                cmd->IASetIndexBuffer(&ibv);
                boundMesh = item.mesh;
            }
            cmd->SetGraphicsRootConstantBufferView(1, item.objCbAddr);
            cmd->SetGraphicsRootShaderResourceView(5, item.bonePaletteAddr);
            cmd->DrawIndexedInstanced(item.indexCount, 1, item.indexStart, 0, 0);
            ++mainDraws;
            totalTris += item.indexCount / 3;
        }
        // Hardware-Instanced Batches (multiple identical meshes drawn in ONE DrawIndexedInstanced call!)
        for (const auto& batch : m_instancedBatches)
        {
            if (m_settings.frustumCulling && batch.combinedAabb.isValid() && !frustum.intersects(batch.combinedAabb))
            {
                culledCount += batch.instanceCount;
                continue;
            }
            if (batch.pso != boundPso)
            {
                cmd->SetPipelineState(batch.pso);
                boundPso = batch.pso;
            }
            if (batch.mesh != boundMesh)
            {
                const auto vbv = batch.mesh->vertexBufferView();
                const auto ibv = batch.mesh->indexBufferView();
                cmd->IASetVertexBuffers(0, 1, &vbv);
                cmd->IASetIndexBuffer(&ibv);
                boundMesh = batch.mesh;
            }
            cmd->SetGraphicsRootConstantBufferView(1, batch.objCbAddr);
            cmd->SetGraphicsRootShaderResourceView(5, identityBoneAlloc.gpuAddress);
            cmd->DrawIndexedInstanced(batch.indexCount, batch.instanceCount, batch.indexStart, 0, 0);
            ++mainDraws;
            totalTris += (batch.indexCount / 3) * batch.instanceCount;
        }
        m_cmdCtx.endGpuPass();

        // Transition Depth to read-only SRV so Deferred Decals, DXR 1.1, Volumetric Fog, GTAO & Deferred Lighting can read it!
        m_cmdCtx.transition(m_mainDepth.native(), m_mainDepth.state(),
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

        // =====================================================================
        // PASS 2.5: True Deferred PBR 3D Box Decals (Blends into G-Buffer Albedo & Emissive BEFORE Lighting!)
        // =====================================================================
        {
            u32 decalDrawn = 0;
            const D3D12_CPU_DESCRIPTOR_HANDLE decalRtvs[2] = { gbufRtvs[0], gbufRtvs[2] };
            reg.each<ecs::TransformComponent, ecs::DecalComponent>(
                [&](ecs::EntityId e, const auto& tr, const auto& dc) {
                    const auto* tag = reg.tryGet<ecs::TagComponent>(e);
                    if ((tag && !tag->active) || !dc.enabled || dc.color.w <= 0.001f) return;
                    if (decalDrawn == 0)
                    {
                        m_cmdCtx.beginGpuPass("DeferredDecals");
                        m_cmdCtx.flushBarriers();
                        cmd->OMSetRenderTargets(2, decalRtvs, FALSE, nullptr);
                        cmd->RSSetViewports(1, &vp);
                        cmd->RSSetScissorRects(1, &scissor);
                        cmd->SetGraphicsRootSignature(m_decalRS.Get());
                        cmd->SetPipelineState(m_decalPso.Get());
                        cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                        cmd->SetGraphicsRootDescriptorTable(1, m_mainDepth.srv().gpu);
                    }

                    DecalCBData dcb{};
                    dcb.viewProj          = viewProj;
                    dcb.invViewProj       = frameCB.invViewProj;
                    dcb.decalWorld        = tr.worldMatrix;
                    dcb.decalInvWorld     = tr.worldMatrix.inverse();
                    dcb.colorAndOpacity   = dc.color;
                    dcb.emissiveAndKind   = Vec4(dc.emissiveColor * dc.emissiveStrength, static_cast<f32>(static_cast<u32>(dc.kind)));
                    dcb.screenSizeAndTime = Vec4(static_cast<f32>(vpExt.width), static_cast<f32>(vpExt.height), elapsedTime, 0.0f);
                    const auto dAlloc = m_uploadRing.allocateConstant(frameSlot, dcb);
                    cmd->SetGraphicsRootConstantBufferView(0, dAlloc.gpuAddress);
                    cmd->DrawInstanced(36, 1, 0, 0);
                    ++decalDrawn;
                    ++mainDraws;
                    totalTris += 12;
                });
            if (decalDrawn > 0) m_cmdCtx.endGpuPass();
        }

        // Transition all 4 G-Buffer MRTs to SRV for DXR 1.1 & Deferred Lighting!
        m_cmdCtx.transition(m_gbufAlbedoMetal.native(), m_gbufAlbedoMetal.state(),
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        m_cmdCtx.transition(m_gbufNormalRough.native(), m_gbufNormalRough.state(),
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        m_cmdCtx.transition(m_gbufEmissiveAo.native(),  m_gbufEmissiveAo.state(),
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        m_cmdCtx.transition(m_gbufSurfaceMeta.native(), m_gbufSurfaceMeta.state(),
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

        // =====================================================================
        // PASS 3: Hardware DXR 1.1 Inline RayQuery (Exact G-Buffer Normal/Roughness GI + Shadows + Reflections)
        // =====================================================================
        if (dxrActiveThisFrame)
        {
            m_cmdCtx.beginGpuPass("DXR_RaytracedGI");
            const Extent2u rtExt = m_rtGiA.extent();
            const u32 gx = (rtExt.width + 7) / 8;
            const u32 gy = (rtExt.height + 7) / 8;

            Vec4 nearestTorch{ 0.0f, 0.0f, 0.0f, 0.0f };
            f32 bestLightDistSq = 1e9f;
            for (u32 li = 0; li < lightCount; ++li)
            {
                const auto& gl = m_gpuLights[li];
                const Vec3 lp{ gl.positionAndType.x, gl.positionAndType.y, gl.positionAndType.z };
                const f32 dSq = (lp - camera.position).lengthSq();
                if (gl.directionAndRange.w > 1.0f && gl.colorAndIntensity.w > 0.5f && dSq < bestLightDistSq)
                {
                    bestLightDistSq = dSq;
                    nearestTorch = Vec4(lp, gl.directionAndRange.w);
                }
            }

            m_cmdCtx.transition(m_rtGiA.native(),   m_rtGiA.state(),   D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_rtReflA.native(), m_rtReflA.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            RtGiCBData rcb{};
            rcb.invViewProj           = unjitteredViewProj.inverse();
            rcb.viewProj              = unjitteredViewProj;
            rcb.cameraPosAndTime      = Vec4(camera.position, elapsedTime);
            rcb.sunDirAndSoftness     = Vec4(sunDir, m_settings.rtShadowSoftness);
            rcb.rtParams              = Vec4(m_settings.rtAoRadius,
                                             static_cast<f32>(m_frameIndex),
                                             m_settings.rtSoftShadows ? 1.0f : 0.0f,
                                             m_settings.rtAmbientOcclusion ? 1.0f : 0.0f);
            rcb.texSizeAndStep        = Vec4(static_cast<f32>(rtExt.width), static_cast<f32>(rtExt.height), 1.0f,
                                             m_settings.rtReflectionsEnabled ? 1.0f : 0.0f);
            rcb.localLightPosAndRange = nearestTorch;
            const auto rtCbAlloc      = m_uploadRing.allocateConstant(frameSlot, rcb);

            // Step 1: Hardware DXR 1.1 Trace (cs_6_5) reading EXACT G-Buffer Albedo & WorldNormal/Roughness!
            cmd->SetComputeRootSignature(m_rtGiRS.Get());
            cmd->SetPipelineState(m_rtGiPso.Get());
            cmd->SetComputeRootConstantBufferView(0, rtCbAlloc.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, m_rtScene.tlasSrv(frameSlot).gpu);
            cmd->SetComputeRootDescriptorTable(2, m_mainDepth.srv().gpu);
            cmd->SetComputeRootDescriptorTable(3, m_gbufAlbedoMetal.srv().gpu);
            cmd->SetComputeRootDescriptorTable(4, m_envMap.srv().gpu);
            cmd->SetComputeRootDescriptorTable(5, m_gbufNormalRough.srv().gpu);
            cmd->SetComputeRootDescriptorTable(6, m_rtGiA.uav().gpu);
            cmd->SetComputeRootDescriptorTable(7, m_rtReflA.uav().gpu);
            cmd->Dispatch(gx, gy, 1);

            // Step 2 & 3: 5x5 A-Trous Spatial Denoise on RTGI
            cmd->SetComputeRootSignature(m_rtDenoiseRS.Get());
            cmd->SetPipelineState(m_rtDenoisePso.Get());

            m_cmdCtx.transition(m_rtGiA.native(), m_rtGiA.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_rtGiB.native(), m_rtGiB.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();
            cmd->SetComputeRootConstantBufferView(0, rtCbAlloc.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, m_mainDepth.srv().gpu);
            cmd->SetComputeRootDescriptorTable(2, m_rtGiA.srv().gpu);
            cmd->SetComputeRootDescriptorTable(3, m_rtGiB.uav().gpu);
            cmd->Dispatch(gx, gy, 1);

            m_cmdCtx.transition(m_rtGiB.native(), m_rtGiB.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_rtGiA.native(), m_rtGiA.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();
            rcb.texSizeAndStep.z = 2.0f;
            const auto rtCbPass2 = m_uploadRing.allocateConstant(frameSlot, rcb);
            cmd->SetComputeRootConstantBufferView(0, rtCbPass2.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, m_mainDepth.srv().gpu);
            cmd->SetComputeRootDescriptorTable(2, m_rtGiB.srv().gpu);
            cmd->SetComputeRootDescriptorTable(3, m_rtGiA.uav().gpu);
            cmd->Dispatch(gx, gy, 1);

            // Step 4: 5x5 A-Trous Spatial Denoise on Glossy Reflections
            if (m_settings.rtReflectionsEnabled)
            {
                m_cmdCtx.transition(m_rtReflA.native(), m_rtReflA.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.transition(m_rtReflB.native(), m_rtReflB.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                m_cmdCtx.flushBarriers();
                cmd->SetComputeRootConstantBufferView(0, rtCbAlloc.gpuAddress);
                cmd->SetComputeRootDescriptorTable(1, m_mainDepth.srv().gpu);
                cmd->SetComputeRootDescriptorTable(2, m_rtReflA.srv().gpu);
                cmd->SetComputeRootDescriptorTable(3, m_rtReflB.uav().gpu);
                cmd->Dispatch(gx, gy, 1);
            }

            m_cmdCtx.transition(m_rtGiA.native(),   m_rtGiA.state(),   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_rtReflB.native(), m_rtReflB.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();
        }
        else
        {
            m_cmdCtx.transition(m_rtGiA.native(),   m_rtGiA.state(),   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_rtReflB.native(), m_rtReflB.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
        }

        // =====================================================================
        // PASS 3.5: 3D Volumetric Fog & Local Point/Spot (Flashlight!) + Sun Light Shafts
        // =====================================================================
        const bool runVolFog = m_settings.volumetricFogEnabled && env.volumetricFogDensity > 1e-5f;
        if (runVolFog)
        {
            m_cmdCtx.beginGpuPass("VolumetricFog");
            const Extent2u vExt = m_volFogA.extent();
            const u32 vgx = (vExt.width + 7) / 8;
            const u32 vgy = (vExt.height + 7) / 8;

            m_cmdCtx.transition(m_volFogA.native(), m_volFogA.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_volFogB.native(), m_volFogB.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();

            VolumetricFogCBData vcb{};
            vcb.invViewProj = unjitteredViewProj.inverse();
            for (u32 c = 0; c < 4; ++c) vcb.cascadeViewProj[c] = cascadeVPs[c];
            vcb.cascadeSplits         = frameCB.cascadeSplits;
            vcb.cameraPosAndTime      = Vec4(camera.position, elapsedTime);
            vcb.sunDirAndIntensity    = Vec4(sunDir, env.sunIntensity);
            vcb.sunColorAndAniso      = Vec4(env.sunColor, env.volumetricAnisotropy);
            vcb.volParams             = Vec4(env.volumetricFogDensity, env.volumetricHeightFalloff, env.volumetricMaxDistance, static_cast<f32>(m_frameIndex));
            vcb.ambientFogAndLightCnt = Vec4(env.skyHorizon, static_cast<f32>(lightCount));
            vcb.texSizeAndInv         = Vec4(static_cast<f32>(vExt.width), static_cast<f32>(vExt.height),
                                             1.0f / static_cast<f32>(vExt.width), 1.0f / static_cast<f32>(vExt.height));
            const auto vAlloc = m_uploadRing.allocateConstant(frameSlot, vcb);

            cmd->SetComputeRootSignature(m_volFogRS.Get());
            cmd->SetPipelineState(m_volFogGenPso.Get());
            cmd->SetComputeRootConstantBufferView(0, vAlloc.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, m_mainDepth.srv().gpu);
            cmd->SetComputeRootDescriptorTable(2, m_shadowMap.srv().gpu);
            cmd->SetComputeRootShaderResourceView(3, lightsAlloc.gpuAddress);
            cmd->SetComputeRootDescriptorTable(4, m_volFogB.srv().gpu);
            cmd->SetComputeRootDescriptorTable(5, m_volFogA.uav().gpu);
            cmd->Dispatch(vgx, vgy, 1);

            m_cmdCtx.transition(m_volFogA.native(), m_volFogA.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_volFogB.native(), m_volFogB.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            cmd->SetPipelineState(m_volFogBlurPso.Get());
            cmd->SetComputeRootConstantBufferView(0, vAlloc.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, m_mainDepth.srv().gpu);
            cmd->SetComputeRootDescriptorTable(2, m_shadowMap.srv().gpu);
            cmd->SetComputeRootShaderResourceView(3, lightsAlloc.gpuAddress);
            cmd->SetComputeRootDescriptorTable(4, m_volFogA.srv().gpu);
            cmd->SetComputeRootDescriptorTable(5, m_volFogB.uav().gpu);
            cmd->Dispatch(vgx, vgy, 1);

            m_cmdCtx.transition(m_volFogB.native(), m_volFogB.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();
        }
        else
        {
            m_cmdCtx.transition(m_volFogB.native(), m_volFogB.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
        }

        // =====================================================================
        // PASS 4: Compute GTAO (Screen-Space Ambient Occlusion + Bilateral Blur)
        // =====================================================================
        if (m_settings.ssaoEnabled && m_settings.ssaoIntensity > 0.001f)
        {
            m_cmdCtx.beginGpuPass("ComputeGTAO");
            const Extent2u sExt = m_ssaoRaw.extent();
            const u32 gx = (sExt.width + 7) / 8;
            const u32 gy = (sExt.height + 7) / 8;

            cmd->SetComputeRootSignature(m_ssaoRS.Get());
            m_cmdCtx.transition(m_ssaoRaw.native(),  m_ssaoRaw.state(),  D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_ssaoBlur.native(), m_ssaoBlur.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();

            SsaoCBData scb{};
            scb.invProj          = camera.proj.inverse();
            scb.texSizeAndRadius = { static_cast<f32>(sExt.width), static_cast<f32>(sExt.height), m_settings.ssaoRadius, m_settings.ssaoIntensity };
            scb.blurDirAndDepth  = { 1.0f / static_cast<f32>(sExt.width), 0.0f, m_settings.ssaoBias, 0.0f };
            const auto genCb = m_uploadRing.allocateConstant(frameSlot, scb);

            cmd->SetPipelineState(m_ssaoGenPso.Get());
            cmd->SetComputeRootConstantBufferView(0, genCb.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, m_mainDepth.srv().gpu);
            cmd->SetComputeRootDescriptorTable(2, m_ssaoBlur.srv().gpu);
            cmd->SetComputeRootDescriptorTable(3, m_ssaoRaw.uav().gpu);
            cmd->Dispatch(gx, gy, 1);

            m_cmdCtx.transition(m_ssaoRaw.native(),  m_ssaoRaw.state(),  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_ssaoBlur.native(), m_ssaoBlur.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            cmd->SetPipelineState(m_ssaoBlurPso.Get());
            cmd->SetComputeRootConstantBufferView(0, genCb.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, m_mainDepth.srv().gpu);
            cmd->SetComputeRootDescriptorTable(2, m_ssaoRaw.srv().gpu);
            cmd->SetComputeRootDescriptorTable(3, m_ssaoBlur.uav().gpu);
            cmd->Dispatch(gx, gy, 1);

            m_cmdCtx.transition(m_ssaoBlur.native(), m_ssaoBlur.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_ssaoRaw.native(),  m_ssaoRaw.state(),  D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            scb.blurDirAndDepth = { 0.0f, 1.0f / static_cast<f32>(sExt.height), m_settings.ssaoBias, 0.0f };
            const auto blurVCb = m_uploadRing.allocateConstant(frameSlot, scb);
            cmd->SetComputeRootConstantBufferView(0, blurVCb.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, m_mainDepth.srv().gpu);
            cmd->SetComputeRootDescriptorTable(2, m_ssaoBlur.srv().gpu);
            cmd->SetComputeRootDescriptorTable(3, m_ssaoRaw.uav().gpu);
            cmd->Dispatch(gx, gy, 1);

            m_cmdCtx.transition(m_ssaoRaw.native(), m_ssaoRaw.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();
        }
        else
        {
            m_cmdCtx.transition(m_ssaoRaw.native(), m_ssaoRaw.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
        }

        // Compute projected screen-space Sun UV once (shared by Deferred Contact Shadows & PostProcess God-Rays)
        f32 sunUvX = 0.5f, sunUvY = 0.2f, activeGodRays = 0.0f;
        {
            const f32 sunAlign = Vec3::dot(camera.forward, sunDir);
            if (sunAlign > 0.05f)
            {
                const Vec3 sunWorld = camera.position + sunDir * 400.0f;
                const Vec4 sunClip  = unjitteredViewProj.transformVec4({ sunWorld.x, sunWorld.y, sunWorld.z, 1.0f });
                if (sunClip.w > 0.001f)
                {
                    sunUvX = (sunClip.x / sunClip.w) * 0.5f + 0.5f;
                    sunUvY = -(sunClip.y / sunClip.w) * 0.5f + 0.5f;
                    if (m_settings.godRaysEnabled && m_settings.godRayIntensity > 0.001f)
                        activeGodRays = m_settings.godRayIntensity * std::clamp((sunAlign - 0.05f) * 2.2f, 0.0f, 1.0f);
                }
            }
        }

        // =====================================================================
        // PASS 5: Fullscreen Deferred PBR Lighting (128 Lights + CSM + IBL + Roughness-Filtered DXR 1.1)
        // =====================================================================
        m_cmdCtx.beginGpuPass("DeferredLighting");
        m_cmdCtx.transition(m_hdrColor.native(), m_hdrColor.state(), D3D12_RESOURCE_STATE_RENDER_TARGET);
        m_cmdCtx.flushBarriers();

        const f32 clearHdr[4] = { 0.05f, 0.06f, 0.08f, 1.0f };
        cmd->OMSetRenderTargets(1, &hdrRtv, FALSE, nullptr);
        cmd->ClearRenderTargetView(hdrRtv, clearHdr, 0, nullptr);
        cmd->RSSetViewports(1, &vp);
        cmd->RSSetScissorRects(1, &scissor);

        DeferredParamsCBData defCb{};
        defCb.dxrWeights        = Vec4((dxrActiveThisFrame && m_settings.rtSoftShadows) ? m_settings.rtShadowStrength : 0.0f,
                                       (dxrActiveThisFrame && m_settings.rtAmbientOcclusion) ? m_settings.rtAoStrength : 0.0f,
                                       (dxrActiveThisFrame && m_settings.rtAmbientOcclusion) ? m_settings.rtBounceStrength : 0.0f,
                                       (dxrActiveThisFrame && m_settings.rtReflectionsEnabled) ? m_settings.rtReflectionStrength : 0.0f);
        defCb.screenAndContact  = Vec4(1.0f / static_cast<f32>(vpExt.width), 1.0f / static_cast<f32>(vpExt.height),
                                       m_settings.contactShadowStrength,
                                       m_settings.ssaoEnabled ? m_settings.ssaoIntensity : 0.0f);
        defCb.sunScreenAndDebug = Vec4(sunUvX, sunUvY, static_cast<f32>(static_cast<u32>(m_settings.debugViewMode)), env.weatherWetness);
        defCb.interiorGiParams  = Vec4(m_settings.interiorSkyOcclusion,
                                       m_settings.localShadowsEnabled ? m_settings.localShadowStrength : 0.0f,
                                       m_settings.localBounceStrength,
                                       static_cast<f32>(localTileCount));
        const auto defCbAlloc   = m_uploadRing.allocateConstant(frameSlot, defCb);

        cmd->SetGraphicsRootSignature(m_deferredLightingRS.Get());
        cmd->SetPipelineState(m_deferredLightingPso.Get());
        cmd->SetGraphicsRootConstantBufferView(0, frameCbAlloc.gpuAddress);
        cmd->SetGraphicsRootConstantBufferView(1, defCbAlloc.gpuAddress);
        cmd->SetGraphicsRootDescriptorTable(2,  m_gbufAlbedoMetal.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(3,  m_gbufNormalRough.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(4,  m_gbufEmissiveAo.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(5,  m_gbufSurfaceMeta.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(6,  m_mainDepth.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(7,  m_shadowMap.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(8,  m_brdfLut.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(9,  m_envMap.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(10, m_rtGiA.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(11, m_rtReflB.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(12, m_ssaoRaw.srv().gpu);
        cmd->SetGraphicsRootShaderResourceView(13, lightsAlloc.gpuAddress);
        cmd->SetGraphicsRootDescriptorTable(14, m_localShadowAtlas.srv().gpu);
        cmd->SetGraphicsRootShaderResourceView(15, localTilesAlloc.gpuAddress);
        cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        cmd->DrawInstanced(3, 1, 0, 0);
        m_cmdCtx.endGpuPass();

        // =====================================================================
        // PASS 5.5: Separable Screen-Space Subsurface Scattering (SSSSS) + Opaque Scene Copy for Refraction!
        // =====================================================================
        if (m_settings.sssEnabled && m_settings.sssStrength > 0.01f && m_settings.debugViewMode == DebugViewMode::Lit)
        {
            m_cmdCtx.beginGpuPass("SeparableSSS");
            m_cmdCtx.transition(m_hdrColor.native(),        m_hdrColor.state(),        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_sssScratch.native(),      m_sssScratch.state(),      D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_opaqueSceneCopy.native(), m_opaqueSceneCopy.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            const u32 sssGx = (vpExt.width + 7) / 8;
            const u32 sssGy = (vpExt.height + 7) / 8;
            const f32 fovScale = static_cast<f32>(vpExt.height) * 0.5f * std::abs(camera.proj.m._22);

            SssCBData sssCb{};
            sssCb.texSizeAndStrength = Vec4(static_cast<f32>(vpExt.width), static_cast<f32>(vpExt.height),
                                            m_settings.sssStrength, m_settings.sssWorldRadius);
            sssCb.projParams         = Vec4(camera.proj.m._33, camera.proj.m._43, fovScale, 0.0f);
            const auto sssAllocH = m_uploadRing.allocateConstant(frameSlot, sssCb);

            cmd->SetComputeRootSignature(m_sssRS.Get());
            cmd->SetPipelineState(m_sssHorizPso.Get());
            cmd->SetComputeRootConstantBufferView(0, sssAllocH.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, m_hdrColor.srv().gpu);
            cmd->SetComputeRootDescriptorTable(2, m_mainDepth.srv().gpu);
            cmd->SetComputeRootDescriptorTable(3, m_gbufSurfaceMeta.srv().gpu);
            cmd->SetComputeRootDescriptorTable(4, m_sssScratch.uav().gpu);
            cmd->Dispatch(sssGx, sssGy, 1);

            m_cmdCtx.transition(m_sssScratch.native(), m_sssScratch.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();

            sssCb.projParams.w = 1.0f;
            const auto sssAllocV = m_uploadRing.allocateConstant(frameSlot, sssCb);
            cmd->SetPipelineState(m_sssVertPso.Get());
            cmd->SetComputeRootConstantBufferView(0, sssAllocV.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, m_sssScratch.srv().gpu);
            cmd->SetComputeRootDescriptorTable(2, m_mainDepth.srv().gpu);
            cmd->SetComputeRootDescriptorTable(3, m_gbufSurfaceMeta.srv().gpu);
            cmd->SetComputeRootDescriptorTable(4, m_opaqueSceneCopy.uav().gpu);
            cmd->Dispatch(sssGx, sssGy, 1);

            // Copy SSSSS result back into m_hdrColor while leaving m_opaqueSceneCopy ready for Refractive Ice/Glass!
            m_cmdCtx.transition(m_opaqueSceneCopy.native(), m_opaqueSceneCopy.state(), D3D12_RESOURCE_STATE_COPY_SOURCE);
            m_cmdCtx.transition(m_hdrColor.native(),        m_hdrColor.state(),        D3D12_RESOURCE_STATE_COPY_DEST);
            m_cmdCtx.flushBarriers();
            cmd->CopyResource(m_hdrColor.native(), m_opaqueSceneCopy.native());

            m_cmdCtx.transition(m_hdrColor.native(),        m_hdrColor.state(),        D3D12_RESOURCE_STATE_RENDER_TARGET);
            m_cmdCtx.transition(m_opaqueSceneCopy.native(), m_opaqueSceneCopy.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();
        }
        else if (!m_refractiveItems.empty())
        {
            m_cmdCtx.transition(m_hdrColor.native(),        m_hdrColor.state(),        D3D12_RESOURCE_STATE_COPY_SOURCE);
            m_cmdCtx.transition(m_opaqueSceneCopy.native(), m_opaqueSceneCopy.state(), D3D12_RESOURCE_STATE_COPY_DEST);
            m_cmdCtx.flushBarriers();
            cmd->CopyResource(m_opaqueSceneCopy.native(), m_hdrColor.native());
            m_cmdCtx.transition(m_hdrColor.native(),        m_hdrColor.state(),        D3D12_RESOURCE_STATE_RENDER_TARGET);
            m_cmdCtx.transition(m_opaqueSceneCopy.native(), m_opaqueSceneCopy.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
        }
        else
        {
            m_cmdCtx.transition(m_opaqueSceneCopy.native(), m_opaqueSceneCopy.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
        }

        // =====================================================================
        // PASS 5.8: Real-Time GPU Strand-Based Hair Verlet Physics Simulation
        // =====================================================================
        struct ActiveHairDraw
        {
            bool active{ false };
            u32  strandCount{ 0 };
            u32  segments{ 8 };
            f32  baseWidth{ 0.011f };
            Vec3 rootColor{ 0.14f, 0.07f, 0.04f };
            Vec3 tipColor{ 0.34f, 0.17f, 0.09f };
        } activeHair{};

        if (m_settings.hairSimulationEnabled && m_hairParticleBuffer)
        {
            reg.each<ecs::TransformComponent, ecs::HairStrandComponent>(
                [&](ecs::EntityId e, const ecs::TransformComponent& tr, const ecs::HairStrandComponent& hs) {
                    if (activeHair.active || !hs.enabled) return;
                    const auto* tag = reg.tryGet<ecs::TagComponent>(e);
                    if (tag && !tag->active) return;

                    // Locate animated Head bone world transform for seamless skeletal ponytail tracking!
                    Vec3 headModelPos{ 0.0f, 1.62f, 0.0f };
                    if (const auto* anim = reg.tryGet<ecs::AnimatorComponent>(e); anim && anim->hasValidPose)
                    {
                        if (const Skeleton* skel = assets.getSkeleton(anim->skeleton))
                        {
                            const i32 hIdx = skel->findBone(hs.attachBoneName);
                            if (hIdx >= 0 && static_cast<usize>(hIdx) < anim->boneModelPositions.size())
                            {
                                headModelPos = anim->boneModelPositions[static_cast<usize>(hIdx)];
                            }
                        }
                    }
                    const Vec3 headWorldPos = tr.worldMatrix.transformPoint(headModelPos);
                    const Mat4 headWorld = Mat4::rotation(tr.worldRotation) * Mat4::translation(headWorldPos);

                    const u32 strands = std::clamp<u32>(hs.strandCount, 32u, kMaxHairStrands);
                    const u32 segs    = std::clamp<u32>(hs.segmentsPerStrand, 4u, kHairSegments);

                    m_cmdCtx.beginGpuPass("HairSimCS");
                    m_cmdCtx.transition(m_hairParticleBuffer.Get(), m_hairBufferState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                    m_cmdCtx.flushBarriers();

                    HairSimCBData hcb{};
                    hcb.headWorld    = headWorld;
                    hcb.simParams    = Vec4(1.0f / 60.0f, elapsedTime, env.windStrength * hs.windScale, m_hairSimInitialized ? 0.0f : 1.0f);
                    hcb.headSphere   = Vec4(headWorldPos + Vec3{ 0.0f, -0.02f, 0.0f }, 0.145f);
                    hcb.strandConfig = Vec4(static_cast<f32>(strands), static_cast<f32>(segs), hs.strandLength, hs.damping);
                    const auto hAlloc = m_uploadRing.allocateConstant(frameSlot, hcb);

                    cmd->SetComputeRootSignature(m_hairSimRS.Get());
                    cmd->SetPipelineState(m_hairSimPso.Get());
                    cmd->SetComputeRootConstantBufferView(0, hAlloc.gpuAddress);
                    cmd->SetComputeRootUnorderedAccessView(1, m_hairParticleBuffer->GetGPUVirtualAddress());
                    cmd->Dispatch((strands + 63u) / 64u, 1, 1);

                    m_cmdCtx.transition(m_hairParticleBuffer.Get(), m_hairBufferState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                    m_cmdCtx.flushBarriers();
                    m_cmdCtx.endGpuPass();

                    m_hairSimInitialized  = true;
                    activeHair.active     = true;
                    activeHair.strandCount = strands;
                    activeHair.segments   = segs;
                    activeHair.baseWidth  = hs.baseWidth;
                    activeHair.rootColor  = hs.rootColor;
                    activeHair.tipColor   = hs.tipColor;
                });
        }

        // =====================================================================
        // PASS 6: Forward Pass (Prism Custom, GPU Grass, Marschner Strand Hair, Sky, Water, Refractive Ice, StormWall, VFX, Gizmos)
        // =====================================================================
        m_cmdCtx.transition(m_mainDepth.native(), m_mainDepth.state(), D3D12_RESOURCE_STATE_DEPTH_WRITE);
        m_cmdCtx.flushBarriers();
        cmd->OMSetRenderTargets(1, &hdrRtv, FALSE, &mainDsv);
        cmd->RSSetViewports(1, &vp);
        cmd->RSSetScissorRects(1, &scissor);

        // 6a. Forward-Only Custom Prism Material Shaders & Wireframe Meshes
        {
            bool startedFwd = false;
            boundPso = nullptr;
            boundMesh = nullptr;
            for (const auto& item : m_opaqueItems)
            {
                if (!item.isForwardOnly) continue;
                if (m_settings.frustumCulling && !frustum.intersects(item.worldAabb)) { ++culledCount; continue; }
                if (!startedFwd)
                {
                    m_cmdCtx.beginGpuPass("ForwardCustom");
                    cmd->SetGraphicsRootSignature(m_pbrRS.Get());
                    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                    cmd->SetGraphicsRootConstantBufferView(0, frameCbAlloc.gpuAddress);
                    cmd->SetGraphicsRootShaderResourceView(2, lightsAlloc.gpuAddress);
                    cmd->SetGraphicsRootDescriptorTable(3, m_shadowMap.srv().gpu);
                    cmd->SetGraphicsRootDescriptorTable(4, m_device.srvHeap().handleAt(0).gpu);
                    cmd->SetGraphicsRootDescriptorTable(6, m_brdfLut.srv().gpu);
                    cmd->SetGraphicsRootDescriptorTable(7, m_envMap.srv().gpu);
                    cmd->SetGraphicsRootDescriptorTable(8, m_snowTrailMap.srv().gpu);
                    cmd->SetGraphicsRootShaderResourceView(9, instancesGpuAddr);
                    startedFwd = true;
                }
                if (item.pso != boundPso) { cmd->SetPipelineState(item.pso); boundPso = item.pso; }
                if (item.mesh != boundMesh)
                {
                    const auto vbv = item.mesh->vertexBufferView();
                    const auto ibv = item.mesh->indexBufferView();
                    cmd->IASetVertexBuffers(0, 1, &vbv);
                    cmd->IASetIndexBuffer(&ibv);
                    boundMesh = item.mesh;
                }
                cmd->SetGraphicsRootConstantBufferView(1, item.objCbAddr);
                cmd->SetGraphicsRootShaderResourceView(5, item.bonePaletteAddr);
                cmd->DrawIndexedInstanced(item.indexCount, 1, item.indexStart, 0, 0);
                ++mainDraws;
                totalTris += item.indexCount / 3;
            }
            if (startedFwd) m_cmdCtx.endGpuPass();
        }

        // 6a2. Per-Material Inverted-Hull Ink Silhouette Outlines (zero GPU cost when no material requests outlineWidth > 0!)
        if (m_settings.stylizedOutlinesEnabled && m_outlinePso && m_settings.debugViewMode == DebugViewMode::Lit)
        {
            bool startedOutlines = false;
            const Mesh* boundOutMesh = nullptr;
            auto beginOutlines = [&]() {
                if (startedOutlines) return;
                m_cmdCtx.beginGpuPass("StylizedOutlines");
                cmd->SetGraphicsRootSignature(m_outlineRS.Get());
                cmd->SetPipelineState(m_outlinePso.Get());
                cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                cmd->SetGraphicsRootConstantBufferView(0, frameCbAlloc.gpuAddress);
                cmd->SetGraphicsRootShaderResourceView(3, instancesGpuAddr);
                startedOutlines = true;
            };
            for (const auto& item : m_opaqueItems)
            {
                if (!item.hasOutline || item.isForwardOnly) continue;
                if (m_settings.frustumCulling && !frustum.intersects(item.worldAabb)) continue;
                beginOutlines();
                if (item.mesh != boundOutMesh)
                {
                    const auto vbv = item.mesh->vertexBufferView();
                    const auto ibv = item.mesh->indexBufferView();
                    cmd->IASetVertexBuffers(0, 1, &vbv);
                    cmd->IASetIndexBuffer(&ibv);
                    boundOutMesh = item.mesh;
                }
                cmd->SetGraphicsRootConstantBufferView(1, item.objCbAddr);
                cmd->SetGraphicsRootShaderResourceView(2, item.bonePaletteAddr);
                cmd->DrawIndexedInstanced(item.indexCount, 1, item.indexStart, 0, 0);
                ++mainDraws;
                totalTris += item.indexCount / 3;
            }
            for (const auto& batch : m_instancedBatches)
            {
                if (!batch.hasOutline) continue;
                if (m_settings.frustumCulling && batch.combinedAabb.isValid() && !frustum.intersects(batch.combinedAabb)) continue;
                beginOutlines();
                if (batch.mesh != boundOutMesh)
                {
                    const auto vbv = batch.mesh->vertexBufferView();
                    const auto ibv = batch.mesh->indexBufferView();
                    cmd->IASetVertexBuffers(0, 1, &vbv);
                    cmd->IASetIndexBuffer(&ibv);
                    boundOutMesh = batch.mesh;
                }
                cmd->SetGraphicsRootConstantBufferView(1, batch.objCbAddr);
                cmd->SetGraphicsRootShaderResourceView(2, identityBoneAlloc.gpuAddress);
                cmd->DrawIndexedInstanced(batch.indexCount, batch.instanceCount, batch.indexStart, 0, 0);
                ++mainDraws;
                totalTris += (batch.indexCount / 3) * batch.instanceCount;
            }
            if (startedOutlines) m_cmdCtx.endGpuPass();
        }

        // 6b. Single-Draw-Call GPU Instanced Interactive Meadow Grass
        if (env.enableGpuGrass && scene.landscape().active)
        {
            if (m_grassBufferDirty) rebuildGrassBladeBuffer(scene);
            if (m_grassBladeCount > 0 && m_grassBladeBuffer)
            {
                m_cmdCtx.beginGpuPass("GPUInstancedGrass");
                cmd->SetGraphicsRootSignature(m_grassRS.Get());
                cmd->SetPipelineState(m_grassPso.Get());
                cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                cmd->SetGraphicsRootConstantBufferView(0, frameCbAlloc.gpuAddress);
                cmd->SetGraphicsRootShaderResourceView(1, m_grassBladeBuffer->GetGPUVirtualAddress());
                cmd->SetGraphicsRootDescriptorTable(2, m_shadowMap.srv().gpu);
                cmd->DrawInstanced(15, m_grassBladeCount, 0, 0);
                ++mainDraws;
                totalTris += m_grassBladeCount * 5;
                m_cmdCtx.endGpuPass();
            }
        }

        // 6b2. GPU Strand-Based Hair Marschner Anisotropic Ribbons!
        if (activeHair.active && m_settings.debugViewMode == DebugViewMode::Lit)
        {
            m_cmdCtx.beginGpuPass("HairMarschner");
            HairRenderCBData hrcb{};
            hrcb.rootColorAndWidth = Vec4(activeHair.rootColor, activeHair.baseWidth);
            hrcb.tipColorAndCount  = Vec4(activeHair.tipColor, static_cast<f32>(activeHair.segments));
            hrcb.hairShadingParams = Vec4(-0.08f, 0.14f, 64.0f, 0.65f);
            const auto hrAlloc = m_uploadRing.allocateConstant(frameSlot, hrcb);

            cmd->SetGraphicsRootSignature(m_hairRenderRS.Get());
            cmd->SetPipelineState(m_hairRenderPso.Get());
            cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            cmd->SetGraphicsRootConstantBufferView(0, frameCbAlloc.gpuAddress);
            cmd->SetGraphicsRootConstantBufferView(1, hrAlloc.gpuAddress);
            cmd->SetGraphicsRootShaderResourceView(2, m_hairParticleBuffer->GetGPUVirtualAddress());
            cmd->SetGraphicsRootShaderResourceView(3, lightsAlloc.gpuAddress);
            const u32 hairVerts = activeHair.strandCount * (activeHair.segments - 1u) * 6u;
            cmd->DrawInstanced(hairVerts, 1, 0, 0);
            ++mainDraws;
            totalTris += hairVerts / 3u;
            m_cmdCtx.endGpuPass();
        }

        // 6c. Photorealistic Sky Atmosphere & 3D Raymarched Volumetric Clouds
        m_cmdCtx.beginGpuPass("SkyAndClouds");
        cmd->SetGraphicsRootSignature(m_skyRS.Get());
        cmd->SetPipelineState(m_skyPso.Get());
        cmd->SetGraphicsRootConstantBufferView(0, frameCbAlloc.gpuAddress);
        cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        cmd->DrawInstanced(3, 1, 0, 0);
        m_cmdCtx.endGpuPass();

        // 6d. Beer-Lambert Gerstner Water Surface
        if (!m_waterItems.empty())
        {
            m_cmdCtx.beginGpuPass("WaterSurface");
            cmd->SetGraphicsRootSignature(m_pbrRS.Get());
            cmd->SetPipelineState(m_pbrWaterPso.Get());
            cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            cmd->SetGraphicsRootConstantBufferView(0, frameCbAlloc.gpuAddress);
            cmd->SetGraphicsRootShaderResourceView(2, lightsAlloc.gpuAddress);
            cmd->SetGraphicsRootDescriptorTable(3, m_shadowMap.srv().gpu);
            cmd->SetGraphicsRootDescriptorTable(4, m_device.srvHeap().handleAt(0).gpu);
            cmd->SetGraphicsRootDescriptorTable(6, m_brdfLut.srv().gpu);
            cmd->SetGraphicsRootDescriptorTable(7, m_envMap.srv().gpu);
            cmd->SetGraphicsRootDescriptorTable(8, m_snowTrailMap.srv().gpu);
            cmd->SetGraphicsRootShaderResourceView(9, instancesGpuAddr);

            for (const auto& item : m_waterItems)
            {
                const auto vbv = item.mesh->vertexBufferView();
                const auto ibv = item.mesh->indexBufferView();
                cmd->SetGraphicsRootConstantBufferView(1, item.objCbAddr);
                cmd->SetGraphicsRootShaderResourceView(5, item.bonePaletteAddr);
                cmd->IASetVertexBuffers(0, 1, &vbv);
                cmd->IASetIndexBuffer(&ibv);
                cmd->DrawIndexedInstanced(item.indexCount, 1, item.indexStart, 0, 0);
                ++mainDraws;
                totalTris += item.indexCount / 3;
            }
            m_cmdCtx.endGpuPass();
        }

        // 6d2. Refractive Glacial Ice, Crystal & Architectural Glass Pass (Chromatic Dispersion Refraction!)
        if (!m_refractiveItems.empty() && m_settings.debugViewMode == DebugViewMode::Lit)
        {
            m_cmdCtx.beginGpuPass("RefractiveIceGlass");
            cmd->SetGraphicsRootSignature(m_refractiveRS.Get());
            cmd->SetPipelineState(m_refractivePso.Get());
            cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            cmd->SetGraphicsRootConstantBufferView(0, frameCbAlloc.gpuAddress);
            cmd->SetGraphicsRootDescriptorTable(2, m_opaqueSceneCopy.srv().gpu);
            cmd->SetGraphicsRootDescriptorTable(3, m_envMap.srv().gpu);
            cmd->SetGraphicsRootShaderResourceView(4, lightsAlloc.gpuAddress);

            const Mesh* boundRefrMesh = nullptr;
            for (const auto& item : m_refractiveItems)
            {
                if (m_settings.frustumCulling && item.worldAabb.isValid() && !frustum.intersects(item.worldAabb))
                {
                    ++culledCount;
                    continue;
                }
                if (item.mesh != boundRefrMesh)
                {
                    const auto vbv = item.mesh->vertexBufferView();
                    const auto ibv = item.mesh->indexBufferView();
                    cmd->IASetVertexBuffers(0, 1, &vbv);
                    cmd->IASetIndexBuffer(&ibv);
                    boundRefrMesh = item.mesh;
                }
                cmd->SetGraphicsRootConstantBufferView(1, item.objCbAddr);
                cmd->DrawIndexedInstanced(item.indexCount, 1, item.indexStart, 0, 0);
                ++mainDraws;
                totalTris += item.indexCount / 3;
            }
            m_cmdCtx.endGpuPass();
        }

        // 6e. 3D Animated Plasma Storm Barrier Wall (Battle Royale Shrinking Safe Zone!)
        if (const auto& sz = scene.stormZone(); sz.active && sz.currentRadius > 0.5f)
        {
            m_cmdCtx.beginGpuPass("StormWall");
            StormWallCBData scb{};
            scb.viewProj           = viewProj;
            scb.centerAndRadius    = Vec4(sz.center, sz.currentRadius);
            scb.colorAndTime       = Vec4(sz.wallColor, elapsedTime);
            scb.heightAndIntensity = Vec4(sz.baseY, sz.wallHeight, 0.72f, 1.0f);
            const auto stAlloc = m_uploadRing.allocateConstant(frameSlot, scb);
            cmd->SetGraphicsRootSignature(m_stormWallRS.Get());
            cmd->SetPipelineState(m_stormWallPso.Get());
            cmd->SetGraphicsRootConstantBufferView(0, stAlloc.gpuAddress);
            cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            cmd->DrawInstanced(96 * 6, 1, 0, 0);
            ++mainDraws;
            totalTris += 192;
            m_cmdCtx.endGpuPass();
        }

        // 6f. Ember HDR GPU-Instanced Particle VFX Pass
        m_addParticles.clear();
        m_alphaParticles.clear();
        EmberVFXSystem::gatherGpuInstances(scene, m_addParticles, m_alphaParticles);
        const u32 totalParticles = static_cast<u32>(m_addParticles.size() + m_alphaParticles.size());
        if (totalParticles > 0)
        {
            m_cmdCtx.beginGpuPass("EmberVFX");
            const Vec3 camRight = Vec3{ camera.view.m._11, camera.view.m._21, camera.view.m._31 }.normalized();
            const Vec3 camUp    = Vec3{ camera.view.m._12, camera.view.m._22, camera.view.m._32 }.normalized();
            const auto ptCb = m_uploadRing.allocateConstant(frameSlot, ParticleCBData{
                viewProj, Vec4(camRight, 0.0f), Vec4(camUp, 0.0f)
            });

            cmd->SetGraphicsRootSignature(m_particleRS.Get());
            cmd->SetGraphicsRootConstantBufferView(0, ptCb.gpuAddress);
            cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

            auto drawBatch = [&](const std::vector<GpuParticleInstance>& batch, ID3D12PipelineState* pso) {
                if (batch.empty()) return;
                const u64 bytes = batch.size() * sizeof(GpuParticleInstance);
                const auto alloc = m_uploadRing.allocate(frameSlot, bytes, 16);
                std::memcpy(alloc.cpuPtr, batch.data(), static_cast<usize>(bytes));
                cmd->SetPipelineState(pso);
                cmd->SetGraphicsRootShaderResourceView(1, alloc.gpuAddress);
                cmd->DrawInstanced(6, static_cast<UINT>(batch.size()), 0, 0);
                ++mainDraws;
            };
            drawBatch(m_alphaParticles, m_particleAlphaPso.Get());
            drawBatch(m_addParticles,   m_particleAdditivePso.Get());
            m_cmdCtx.endGpuPass();
        }

        // 6g. Debug Lines, Skeleton Bones, Build Holograms, Tracers & 3D Transform Gizmos
        drawDebugVisualization(scene, assets, selectedEntity, debugRenderer);

        const auto& depthLines   = debugRenderer.depthTestedVertices();
        const auto& overlayLines = debugRenderer.overlayVertices();
        if (!depthLines.empty() || !overlayLines.empty())
        {
            m_cmdCtx.beginGpuPass("DebugAndGizmos");
            cmd->SetGraphicsRootSignature(m_debugLineRS.Get());
            cmd->SetGraphicsRootConstantBufferView(0, frameCbAlloc.gpuAddress);
            cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_LINELIST);

            auto submitLines = [&](const std::vector<DebugLineVertex>& verts, ID3D12PipelineState* pso) {
                if (verts.empty()) return;
                const u64 bytes = verts.size() * sizeof(DebugLineVertex);
                const auto alloc = m_uploadRing.allocate(frameSlot, bytes, 16);
                std::memcpy(alloc.cpuPtr, verts.data(), static_cast<usize>(bytes));
                D3D12_VERTEX_BUFFER_VIEW vbv{ alloc.gpuAddress, static_cast<UINT>(bytes), sizeof(DebugLineVertex) };
                cmd->SetPipelineState(pso);
                cmd->IASetVertexBuffers(0, 1, &vbv);
                cmd->DrawInstanced(static_cast<UINT>(verts.size()), 1, 0, 0);
            };
            submitLines(depthLines,   m_debugLineDepthPso.Get());
            submitLines(overlayLines, m_debugLineOverlayPso.Get());
            m_cmdCtx.endGpuPass();
        }

        // Transition HDR Color & Main Depth to SRV for TAA Resolve, Bloom & PostProcess
        m_cmdCtx.transition(m_hdrColor.native(),  m_hdrColor.state(),
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        m_cmdCtx.transition(m_mainDepth.native(), m_mainDepth.state(),
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

        // =====================================================================
        // PASS 8.5: Temporal Anti-Aliasing (TAA) + Velocity Camera Motion Blur
        // =====================================================================
        rhi::GpuTexture& prevTaa = (m_taaWriteIdx == 0u) ? m_taaHistoryB : m_taaHistoryA;
        rhi::GpuTexture& curTaa  = (m_taaWriteIdx == 0u) ? m_taaHistoryA : m_taaHistoryB;
        {
            m_cmdCtx.beginGpuPass("TAAResolve");
            m_cmdCtx.transition(prevTaa.native(), prevTaa.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(curTaa.native(),  curTaa.state(),  D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            TaaCBData tcb{};
            tcb.invViewProj      = unjitteredViewProj.inverse();
            tcb.prevViewProj     = m_taaHistoryValid ? m_prevUnjitteredViewProj : unjitteredViewProj;
            tcb.screenSizeAndInv = Vec4(static_cast<f32>(vpExt.width), static_cast<f32>(vpExt.height),
                                        1.0f / static_cast<f32>(vpExt.width), 1.0f / static_cast<f32>(vpExt.height));
            tcb.taaParams        = Vec4(0.10f,
                                        m_taaHistoryValid ? 0.0f : 1.0f,
                                        m_settings.motionBlurStrength,
                                        m_settings.taaEnabled ? 1.0f : 0.0f);
            const auto tAlloc = m_uploadRing.allocateConstant(frameSlot, tcb);

            cmd->SetComputeRootSignature(m_taaRS.Get());
            cmd->SetPipelineState(m_taaPso.Get());
            cmd->SetComputeRootConstantBufferView(0, tAlloc.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, m_hdrColor.srv().gpu);
            cmd->SetComputeRootDescriptorTable(2, prevTaa.srv().gpu);
            cmd->SetComputeRootDescriptorTable(3, m_mainDepth.srv().gpu);
            cmd->SetComputeRootDescriptorTable(4, curTaa.uav().gpu);
            cmd->Dispatch((vpExt.width + 7) / 8, (vpExt.height + 7) / 8, 1);

            m_cmdCtx.transition(curTaa.native(), curTaa.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();

            m_prevUnjitteredViewProj = unjitteredViewProj;
            m_taaHistoryValid = true;
            m_taaWriteIdx ^= 1u;
        }

        // =====================================================================
        // PASS 8.7: Physically-Based Circular Bokeh Depth of Field (16-tap Vogel Disk)
        // =====================================================================
        const bool runBokeh = m_settings.bokehDofEnabled && m_settings.bokehAperture > 0.01f && m_settings.debugViewMode == DebugViewMode::Lit;
        if (runBokeh)
        {
            m_cmdCtx.beginGpuPass("BokehDoF");
            m_cmdCtx.transition(m_sssScratch.native(), m_sssScratch.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            BokehDofCBData dofCb{};
            dofCb.texSizeAndFocus = Vec4(static_cast<f32>(vpExt.width), static_cast<f32>(vpExt.height),
                                         m_settings.bokehFocusDistance, m_settings.bokehAperture);
            dofCb.projAndLimits   = Vec4(camera.proj.m._33, camera.proj.m._43, 14.0f, m_settings.bokehFocusRange);
            const auto dofAlloc = m_uploadRing.allocateConstant(frameSlot, dofCb);

            cmd->SetComputeRootSignature(m_bokehDofRS.Get());
            cmd->SetPipelineState(m_bokehDofPso.Get());
            cmd->SetComputeRootConstantBufferView(0, dofAlloc.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, curTaa.srv().gpu);
            cmd->SetComputeRootDescriptorTable(2, m_mainDepth.srv().gpu);
            cmd->SetComputeRootDescriptorTable(3, m_sssScratch.uav().gpu);
            cmd->Dispatch((vpExt.width + 7) / 8, (vpExt.height + 7) / 8, 1);

            m_cmdCtx.transition(m_sssScratch.native(), m_sssScratch.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();
        }
        rhi::GpuTexture& finalHdr = runBokeh ? m_sssScratch : curTaa;

        // =====================================================================
        // PASS 8.8: GPU Luminance Histogram Auto-Exposure / Eye Adaptation!
        // =====================================================================
        {
            if (!m_autoExpSeeded)
            {
                u32 zeroHist[64]{};
                f32 initExp[4] = { 1.0f, 0.25f, 0.0f, 0.0f };
                const auto zhAlloc = m_uploadRing.allocate(frameSlot, sizeof(zeroHist), 16);
                const auto ieAlloc = m_uploadRing.allocate(frameSlot, sizeof(initExp), 16);
                std::memcpy(zhAlloc.cpuPtr, zeroHist, sizeof(zeroHist));
                std::memcpy(ieAlloc.cpuPtr, initExp, sizeof(initExp));
                m_cmdCtx.transition(m_autoExpHistogramBuffer.Get(), m_autoExpHistState, D3D12_RESOURCE_STATE_COPY_DEST);
                m_cmdCtx.transition(m_autoExpValueBuffer.Get(),     m_autoExpValState,  D3D12_RESOURCE_STATE_COPY_DEST);
                m_cmdCtx.flushBarriers();
                cmd->CopyBufferRegion(m_autoExpHistogramBuffer.Get(), 0, m_uploadRing.native(), zhAlloc.offset, sizeof(zeroHist));
                cmd->CopyBufferRegion(m_autoExpValueBuffer.Get(),     0, m_uploadRing.native(), ieAlloc.offset, sizeof(initExp));
                m_autoExpSeeded = true;
            }

            if (m_settings.autoExposureEnabled && m_settings.debugViewMode == DebugViewMode::Lit)
            {
                m_cmdCtx.beginGpuPass("AutoExposure");
                m_cmdCtx.transition(m_autoExpHistogramBuffer.Get(), m_autoExpHistState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                m_cmdCtx.transition(m_autoExpValueBuffer.Get(),     m_autoExpValState,  D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                m_cmdCtx.flushBarriers();

                AutoExpCBData aecb{};
                aecb.texSizeAndRange = Vec4(static_cast<f32>(vpExt.width), static_cast<f32>(vpExt.height), -8.0f, 1.0f / 12.0f);
                aecb.adaptParams     = Vec4(1.0f / 60.0f, 2.2f, 3.0f, m_settings.autoExposureKey);
                aecb.clampParams     = Vec4(m_settings.autoExposureMin, m_settings.autoExposureMax, 0.12f, 0.92f);
                const auto aeAlloc = m_uploadRing.allocateConstant(frameSlot, aecb);

                cmd->SetComputeRootSignature(m_autoExpRS.Get());
                cmd->SetPipelineState(m_autoExpHistPso.Get());
                cmd->SetComputeRootConstantBufferView(0, aeAlloc.gpuAddress);
                cmd->SetComputeRootDescriptorTable(1, finalHdr.srv().gpu);
                cmd->SetComputeRootUnorderedAccessView(2, m_autoExpHistogramBuffer->GetGPUVirtualAddress());
                cmd->SetComputeRootUnorderedAccessView(3, m_autoExpValueBuffer->GetGPUVirtualAddress());
                cmd->Dispatch(((vpExt.width / 2) + 15) / 16, ((vpExt.height / 2) + 15) / 16, 1);

                m_cmdCtx.uavBarrier(m_autoExpHistogramBuffer.Get());
                m_cmdCtx.flushBarriers();

                cmd->SetPipelineState(m_autoExpAdaptPso.Get());
                cmd->Dispatch(1, 1, 1);

                m_cmdCtx.transition(m_autoExpValueBuffer.Get(), m_autoExpValState, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.flushBarriers();
                m_cmdCtx.endGpuPass();
            }
            else
            {
                m_cmdCtx.transition(m_autoExpValueBuffer.Get(), m_autoExpValState, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.flushBarriers();
            }
        }

        // =====================================================================
        // PASS 9: Compute Shader HDR Bloom (Reads TAA / Bokeh-resolved HDR Color)
        // =====================================================================
        if (m_settings.bloomEnabled && m_settings.bloomIntensity > 1e-4f)
        {
            m_cmdCtx.beginGpuPass("ComputeBloom");
            const Extent2u bExt = m_bloomA.extent();
            const u32 gx = (bExt.width + 7) / 8;
            const u32 gy = (bExt.height + 7) / 8;

            cmd->SetComputeRootSignature(m_bloomRS.Get());
            m_cmdCtx.transition(m_bloomA.native(), m_bloomA.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            BloomConstants bc{
                1.0f / static_cast<f32>(bExt.width),
                1.0f / static_cast<f32>(bExt.height),
                m_settings.bloomThreshold,
                m_settings.bloomSoftKnee,
                1.0f, 0.0f,
                m_settings.bloomRadius, 0.0f
            };
            cmd->SetPipelineState(m_bloomPrefilterPso.Get());
            cmd->SetComputeRoot32BitConstants(0, 8, &bc, 0);
            cmd->SetComputeRootDescriptorTable(1, finalHdr.srv().gpu);
            cmd->SetComputeRootDescriptorTable(2, m_bloomA.uav().gpu);
            cmd->Dispatch(gx, gy, 1);

            cmd->SetPipelineState(m_bloomBlurPso.Get());
            for (int pass = 0; pass < 2; ++pass)
            {
                bc.radius = m_settings.bloomRadius * (pass == 0 ? 1.0f : 2.0f);

                m_cmdCtx.transition(m_bloomA.native(), m_bloomA.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.transition(m_bloomB.native(), m_bloomB.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                m_cmdCtx.flushBarriers();
                bc.dirX = 1.0f; bc.dirY = 0.0f;
                cmd->SetComputeRoot32BitConstants(0, 8, &bc, 0);
                cmd->SetComputeRootDescriptorTable(1, m_bloomA.srv().gpu);
                cmd->SetComputeRootDescriptorTable(2, m_bloomB.uav().gpu);
                cmd->Dispatch(gx, gy, 1);

                m_cmdCtx.transition(m_bloomB.native(), m_bloomB.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.transition(m_bloomA.native(), m_bloomA.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                m_cmdCtx.flushBarriers();
                bc.dirX = 0.0f; bc.dirY = 1.0f;
                cmd->SetComputeRoot32BitConstants(0, 8, &bc, 0);
                cmd->SetComputeRootDescriptorTable(1, m_bloomB.srv().gpu);
                cmd->SetComputeRootDescriptorTable(2, m_bloomA.uav().gpu);
                cmd->Dispatch(gx, gy, 1);
            }

            m_cmdCtx.transition(m_bloomA.native(), m_bloomA.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();
        }
        else
        {
            m_cmdCtx.transition(m_bloomA.native(), m_bloomA.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
        }

        // =====================================================================
        // PASS 10: Cinematic Post-Process into Studio Viewport Rect
        // =====================================================================
        m_cmdCtx.beginGpuPass("PostProcess");
        ID3D12Resource* backBuffer = m_swapChain.currentBackBuffer();
        m_cmdCtx.transition(backBuffer, m_swapChain.currentState(), D3D12_RESOURCE_STATE_RENDER_TARGET);
        m_cmdCtx.flushBarriers();

        const D3D12_CPU_DESCRIPTOR_HANDLE bbRtv = m_swapChain.currentRtv();
        cmd->OMSetRenderTargets(1, &bbRtv, FALSE, nullptr);

        // Clear full backbuffer to deep obsidian studio chrome before blitting the 3D scene into targetViewport
        const f32 clearStudioBg[4] = { 0.043f, 0.051f, 0.071f, 1.0f };
        cmd->ClearRenderTargetView(bbRtv, clearStudioBg, 0, nullptr);

        const D3D12_VIEWPORT swapVp{ 0.0f, 0.0f, static_cast<f32>(swapExt.width), static_cast<f32>(swapExt.height), 0.0f, 1.0f };
        const D3D12_RECT swapScissor{ 0, 0, static_cast<LONG>(swapExt.width), static_cast<LONG>(swapExt.height) };
        D3D12_VIEWPORT ppVp = swapVp;
        D3D12_RECT ppSc = swapScissor;
        if (targetViewport.isValid())
        {
            const f32 vx = std::clamp(targetViewport.x, 0.0f, static_cast<f32>(swapExt.width - 1));
            const f32 vy = std::clamp(targetViewport.y, 0.0f, static_cast<f32>(swapExt.height - 1));
            const f32 vw = std::clamp(targetViewport.width, 1.0f, static_cast<f32>(swapExt.width) - vx);
            const f32 vh = std::clamp(targetViewport.height, 1.0f, static_cast<f32>(swapExt.height) - vy);
            ppVp = D3D12_VIEWPORT{ vx, vy, vw, vh, 0.0f, 1.0f };
            ppSc = D3D12_RECT{
                static_cast<LONG>(std::floor(vx)),
                static_cast<LONG>(std::floor(vy)),
                static_cast<LONG>(std::ceil(vx + vw)),
                static_cast<LONG>(std::ceil(vy + vh))
            };
        }
        cmd->RSSetViewports(1, &ppVp);
        cmd->RSSetScissorRects(1, &ppSc);

        PostProcessCBData pp{};
        pp.exposure            = m_settings.exposure;
        pp.bloomIntensity      = m_settings.bloomEnabled ? m_settings.bloomIntensity : 0.0f;
        pp.vignetteStrength    = m_settings.vignetteStrength;
        pp.gamma               = m_settings.gamma;
        pp.tonemapMode         = static_cast<u32>(m_settings.tonemapMode);
        pp.chromaticAberration = m_settings.chromaticAberration;
        pp.contrast            = m_settings.contrast;
        pp.saturation          = m_settings.saturation;
        pp.invScreenX          = 1.0f / static_cast<f32>(vpExt.width);
        pp.invScreenY          = 1.0f / static_cast<f32>(vpExt.height);
        pp.fxaaEnabled         = m_settings.fxaaEnabled ? 1.0f : 0.0f;
        pp.ssaoStrength        = m_settings.ssaoEnabled ? m_settings.ssaoIntensity : 0.0f;
        pp.sunScreenX          = sunUvX;
        pp.sunScreenY          = sunUvY;
        pp.godRayIntensity     = activeGodRays;
        pp.dofStrength         = m_settings.dofStrength;
        pp.dofFocusDepth       = m_settings.dofFocusDepth;
        pp.colorTemperature    = m_settings.colorTemperature;
        pp.debugViewMode       = static_cast<u32>(m_settings.debugViewMode);
        pp.casSharpening       = m_settings.casSharpening;
        pp.rtShadowStrength    = (dxrActiveThisFrame && m_settings.rtSoftShadows) ? m_settings.rtShadowStrength : 0.0f;
        pp.rtAoStrength        = (dxrActiveThisFrame && m_settings.rtAmbientOcclusion) ? m_settings.rtAoStrength : 0.0f;
        pp.rtBounceStrength    = (dxrActiveThisFrame && m_settings.rtAmbientOcclusion) ? m_settings.rtBounceStrength : 0.0f;
        pp.volFogStrength      = runVolFog ? m_settings.volumetricFogStrength : 0.0f;
        pp.rtReflStrength      = (dxrActiveThisFrame && m_settings.rtReflectionsEnabled) ? m_settings.rtReflectionStrength : 0.0f;
        pp.contactShadowStr    = m_settings.contactShadowStrength;
        pp.weatherWetness      = env.weatherWetness;
        pp.terrorPulse         = scene.terrorPulse();
        pp.autoExposureEnable  = (m_settings.autoExposureEnabled && m_settings.debugViewMode == DebugViewMode::Lit) ? 1.0f : 0.0f;
        pp.underwaterWeight    = (camera.position.y < env.waterLevel - 0.06f) ? 1.0f : 0.0f;
        pp.elapsedTime         = elapsedTime;
        pp.pad0                = 0.0f;
        const auto ppAlloc = m_uploadRing.allocateConstant(frameSlot, pp);

        cmd->SetGraphicsRootSignature(m_postProcessRS.Get());
        cmd->SetPipelineState(m_postProcessPso.Get());
        cmd->SetGraphicsRootConstantBufferView(0, ppAlloc.gpuAddress);
        cmd->SetGraphicsRootDescriptorTable(1, finalHdr.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(2, m_bloomA.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(3, m_ssaoRaw.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(4, m_mainDepth.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(5, m_rtGiA.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(6, m_volFogB.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(7, m_rtReflB.srv().gpu);
        cmd->SetGraphicsRootShaderResourceView(8, m_autoExpValueBuffer->GetGPUVirtualAddress());
        cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        cmd->DrawInstanced(3, 1, 0, 0);
        m_cmdCtx.endGpuPass();

        // =====================================================================
        // PASS 11: Native DirectX 12 AcheronUI Studio Pass (always native resolution!)
        // =====================================================================
        if (uiPassCallback)
        {
            m_cmdCtx.beginGpuPass("AcheronUI");
            cmd->RSSetViewports(1, &swapVp);
            cmd->RSSetScissorRects(1, &swapScissor);
            cmd->SetDescriptorHeaps(1, heaps);
            uiPassCallback(cmd, frameSlot);
            m_cmdCtx.endGpuPass();
        }

        m_cmdCtx.transition(backBuffer, m_swapChain.currentState(), D3D12_RESOURCE_STATE_PRESENT);
        m_cmdCtx.endFrameAndSubmit(frameSlot);

        if (!screenshotOutPath.empty())
        {
            m_cmdCtx.waitForFrame(frameSlot);
            if (rhi::saveTextureToBmp(m_device, backBuffer, m_swapChain.currentState(),
                                      swapExt.width, swapExt.height, screenshotOutPath))
            {
                ACH_LOG_INFO("Renderer", "Saved screenshot to '{}'.", screenshotOutPath);
            }
        }

        m_stats.drawCalls             = mainDraws;
        m_stats.shadowDrawCalls       = shadowDraws;
        m_stats.triangles             = totalTris;
        m_stats.culledObjects         = culledCount;
        m_stats.activeLights          = lightCount;
        m_stats.activeParticles       = totalParticles;
        m_stats.debugLines            = static_cast<u32>((depthLines.size() + overlayLines.size()) / 2);
        m_stats.blasCount             = m_rtScene.cachedBlasCount();
        m_stats.tlasInstances         = dxrActiveThisFrame ? m_rtScene.lastInstanceCount() : 0u;
        m_stats.localShadowTilesUsed  = localTileCount;
        m_stats.hairStrandCount       = activeHair.active ? activeHair.strandCount : 0u;
        m_stats.instancedBatches      = static_cast<u32>(m_instancedBatches.size());
        m_stats.totalInstancedObjects = totalInstancedObjs;
        m_stats.internalWidth         = vpExt.width;
        m_stats.internalHeight        = vpExt.height;
        m_stats.dxrSupported          = m_rtScene.isSupported();
        m_stats.dxrActive             = dxrActiveThisFrame;
        m_stats.earlyZSorted          = m_settings.earlyZFrontToBackSort;
        m_stats.uploadRingUsedBytes   = m_uploadRing.usedBytes(frameSlot);
    }
}
