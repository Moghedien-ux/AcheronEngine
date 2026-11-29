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
        constexpr u32 kMatFlagSkinned      = 1u;
        constexpr u32 kMatFlagTerrainSplat = 2u;
        constexpr u32 kMatFlagWater        = 4u;
        constexpr u32 kMatFlagFoliageWind  = 8u;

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
            Vec4 cameraPosAndTime;
            Vec4 sunDirAndSoftness;
            Vec4 rtParams;
            Vec4 texSizeAndStep;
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
        m_rtInstances.reserve(256);
        m_gpuLights.reserve(64);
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

        m_shadowMap = rhi::GpuTexture::createDepthStencil(
            m_device, kShadowMapSize, kShadowMapSize,
            DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_R32_FLOAT,
            L"Acheron_CSMShadowAtlas");

        const auto ext = m_swapChain.extent();
        createRenderTargets(ext.width, ext.height);

        m_stats.dxrSupported = m_rtScene.isSupported();
        ACH_LOG_INFO("Renderer", "DX12 Engine 6.0 Pipeline ready ({}x{}, DXR 1.1: {}, Pre-Integrated IBL, 3D Volumetric Clouds, 4-Cascade CSM, CAS + FXAA).",
            ext.width, ext.height, m_rtScene.isSupported() ? "ENABLED" : "Fallback");
    }

    SceneRenderer::~SceneRenderer()
    {
        m_cmdCtx.waitForAllFrames();
        m_device.waitForGpuIdle();
    }

    void SceneRenderer::createRootSignatures()
    {
        // 1. Shadow Depth Root Signature
        {
            D3D12_ROOT_PARAMETER1 params[3]{};
            params[0].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
            params[0].Descriptor.ShaderRegister = 0;
            params[0].ShaderVisibility          = D3D12_SHADER_VISIBILITY_VERTEX;

            params[1].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
            params[1].Descriptor.ShaderRegister = 1;
            params[1].ShaderVisibility          = D3D12_SHADER_VISIBILITY_VERTEX;

            params[2].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_SRV;
            params[2].Descriptor.ShaderRegister = 2;
            params[2].Descriptor.RegisterSpace  = 0;
            params[2].ShaderVisibility          = D3D12_SHADER_VISIBILITY_VERTEX;

            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{};
            desc.Version                = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1.NumParameters = _countof(params);
            desc.Desc_1_1.pParameters   = params;
            desc.Desc_1_1.Flags         = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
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

            D3D12_ROOT_PARAMETER1 params[8]{};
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

            D3D12_STATIC_SAMPLER_DESC samplers[3] = {
                makeStaticSampler(0, D3D12_FILTER_ANISOTROPIC, D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_SHADER_VISIBILITY_PIXEL, 16),
                makeStaticSampler(1, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_PIXEL),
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

        // 7. Hardware DXR 1.1 RTGI & A-Trous Denoiser Root Signature (b0 + t0 + t1 + u0 + s0)
        {
            D3D12_DESCRIPTOR_RANGE1 srv0Range{};
            srv0Range.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            srv0Range.NumDescriptors     = 1;
            srv0Range.BaseShaderRegister = 0;
            srv0Range.Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_NONE;

            D3D12_DESCRIPTOR_RANGE1 srv1Range{};
            srv1Range.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            srv1Range.NumDescriptors     = 1;
            srv1Range.BaseShaderRegister = 1;
            srv1Range.Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;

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
            params[1].DescriptorTable.pDescriptorRanges   = &srv0Range;
            params[1].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;

            params[2].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[2].DescriptorTable.NumDescriptorRanges = 1;
            params[2].DescriptorTable.pDescriptorRanges   = &srv1Range;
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
            m_rtGiRS = rhi::createRootSignature(m_device.device(), desc, L"RS_DXR_RaytracedGI");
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

        // 10. Post-Processing Root Signature (b0 CBV + t0 hdr + t1 bloom + t2 ssao + t3 depth + t4 rtgi)
        {
            D3D12_DESCRIPTOR_RANGE1 ranges[5]{};
            for (u32 i = 0; i < 5; ++i)
            {
                ranges[i].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
                ranges[i].NumDescriptors     = 1;
                ranges[i].BaseShaderRegister = i;
                ranges[i].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            }

            D3D12_ROOT_PARAMETER1 params[6]{};
            params[0].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
            params[0].Descriptor.ShaderRegister = 0;
            params[0].ShaderVisibility          = D3D12_SHADER_VISIBILITY_PIXEL;

            for (u32 i = 0; i < 5; ++i)
            {
                params[i + 1].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                params[i + 1].DescriptorTable.NumDescriptorRanges = 1;
                params[i + 1].DescriptorTable.pDescriptorRanges   = &ranges[i];
                params[i + 1].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_PIXEL;
            }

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
    }

    bool SceneRenderer::compilePipelines()
    {
        auto shVS     = m_shaderCompiler.compileFromFile(L"ShadowDepth.hlsl",        L"VSMain",    L"vs_6_0");
        auto pbrVS    = m_shaderCompiler.compileFromFile(L"PBRForward.hlsl",         L"VSMain",    L"vs_6_0");
        auto pbrPS    = m_shaderCompiler.compileFromFile(L"PBRForward.hlsl",         L"PSMain",    L"ps_6_0");
        auto skyVS    = m_shaderCompiler.compileFromFile(L"SkyAtmosphere.hlsl",      L"VSMain",    L"vs_6_0");
        auto skyPS    = m_shaderCompiler.compileFromFile(L"SkyAtmosphere.hlsl",      L"PSMain",    L"ps_6_0");
        auto ptVS     = m_shaderCompiler.compileFromFile(L"Particles.hlsl",          L"VSMain",    L"vs_6_0");
        auto ptPS     = m_shaderCompiler.compileFromFile(L"Particles.hlsl",          L"PSMain",    L"ps_6_0");
        auto dbgVS    = m_shaderCompiler.compileFromFile(L"DebugLines.hlsl",         L"VSMain",    L"vs_6_0");
        auto dbgPS    = m_shaderCompiler.compileFromFile(L"DebugLines.hlsl",         L"PSMain",    L"ps_6_0");
        auto iblLutCS = m_shaderCompiler.compileFromFile(L"IBLPrefilter.hlsl",       L"CSBrdfLut", L"cs_6_0");
        auto iblEnvCS = m_shaderCompiler.compileFromFile(L"IBLPrefilter.hlsl",       L"CSEnvMap",  L"cs_6_0");
        auto rtDnCS   = m_shaderCompiler.compileFromFile(L"RaytracedGIDenoise.hlsl", L"CSDenoise", L"cs_6_0");
        auto ssaoCS   = m_shaderCompiler.compileFromFile(L"SSAO.hlsl",               L"CSMain",    L"cs_6_0");
        auto ssaoBlCS = m_shaderCompiler.compileFromFile(L"SSAO.hlsl",               L"CSBlur",    L"cs_6_0");
        auto blPreCS  = m_shaderCompiler.compileFromFile(L"BloomPrefilter.hlsl",     L"CSMain",    L"cs_6_0");
        auto blBlrCS  = m_shaderCompiler.compileFromFile(L"BloomBlur.hlsl",          L"CSMain",    L"cs_6_0");
        auto ppVS     = m_shaderCompiler.compileFromFile(L"PostProcess.hlsl",        L"VSMain",    L"vs_6_0");
        auto ppPS     = m_shaderCompiler.compileFromFile(L"PostProcess.hlsl",        L"PSMain",    L"ps_6_0");

        if (!shVS || !pbrVS || !pbrPS || !skyVS || !skyPS || !ptVS || !ptPS || !dbgVS || !dbgPS ||
            !iblLutCS || !iblEnvCS || !rtDnCS || !ssaoCS || !ssaoBlCS || !blPreCS || !blBlrCS || !ppVS || !ppPS)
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

        // Shadow Depth PSO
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

        // Compute IBL, DXR 1.1, GTAO & Bloom PSOs
        m_iblBrdfLutPso     = rhi::createComputePso(m_device.device(), m_iblRS.Get(),   *iblLutCS, L"PSO_IBL_BrdfLut");
        m_iblEnvMapPso      = rhi::createComputePso(m_device.device(), m_iblRS.Get(),   *iblEnvCS, L"PSO_IBL_EnvMap");
        m_rtGiPso           = std::move(newRtGiPso);
        m_rtDenoisePso      = rhi::createComputePso(m_device.device(), m_rtGiRS.Get(),  *rtDnCS,   L"PSO_DXR_Denoise");
        m_ssaoGenPso        = rhi::createComputePso(m_device.device(), m_ssaoRS.Get(),  *ssaoCS,   L"PSO_GTAO_Gen");
        m_ssaoBlurPso       = rhi::createComputePso(m_device.device(), m_ssaoRS.Get(),  *ssaoBlCS, L"PSO_GTAO_Blur");
        m_bloomPrefilterPso = rhi::createComputePso(m_device.device(), m_bloomRS.Get(), *blPreCS,  L"PSO_BloomPrefilterCS");
        m_bloomBlurPso      = rhi::createComputePso(m_device.device(), m_bloomRS.Get(), *blBlrCS,  L"PSO_BloomBlurCS");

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

    void SceneRenderer::onResize(u32 width, u32 height)
    {
        if (width == 0 || height == 0) return;
        m_cmdCtx.waitForAllFrames();
        m_device.waitForGpuIdle();
        m_swapChain.resize(width, height);
        createRenderTargets(width, height);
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

        const u32 frameSlot = m_frameIndex % kFramesInFlight;
        ++m_frameIndex;

        m_cmdCtx.beginFrame(frameSlot);
        m_uploadRing.resetFrame(frameSlot);

        ID3D12GraphicsCommandList* cmd = m_cmdCtx.cmdList();
        const Extent2u vpExt = m_swapChain.extent();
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

            m_cmdCtx.transition(m_envMap.native(), m_envMap.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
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
            m_cmdCtx.transition(m_envMap.native(),  m_envMap.state(),  D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
        }

        // Fallback identity bone palette for non-skinned meshes
        std::array<Mat4, kMaxBones> identityBones{};
        for (auto& m : identityBones) m = Mat4::identity();
        const auto identityBoneAlloc = m_uploadRing.allocate(frameSlot, sizeof(identityBones), 16);
        std::memcpy(identityBoneAlloc.cpuPtr, identityBones.data(), sizeof(identityBones));

        // Reuse persistent zero-allocation scratch vectors!
        m_opaqueItems.clear();
        m_waterItems.clear();
        m_rtInstances.clear();

        const Mat4 viewProj = camera.view * camera.proj;
        const Frustum frustum = Frustum::fromViewProj(viewProj);
        u32 culledCount = 0;

        const u32 fallbackWhiteIdx  = assets.bindlessIndexOf(assets.whiteTexture(), 0);
        const u32 fallbackNormalIdx = assets.bindlessIndexOf(assets.flatNormalTexture(), 1);
        const bool wantDxr = m_rtScene.isSupported() && m_rtGiPso && m_settings.raytracingEnabled &&
                             (m_settings.rtSoftShadows || m_settings.rtAmbientOcclusion);

        reg.each<ecs::TransformComponent, ecs::MeshRendererComponent>(
            [&](ecs::EntityId e, const auto& tr, const auto& mr) {
                const auto* tag = reg.tryGet<ecs::TagComponent>(e);
                if ((tag && !tag->active) || !mr.visible) return;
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
                    const bool dblSided = (m && m->doubleSided);

                    ID3D12PipelineState* pso = m_pbrSolidPso.Get();
                    if (isWater)
                    {
                        pso = m_pbrWaterPso.Get();
                    }
                    else if (wire)
                    {
                        pso = m_pbrWireframePso.Get();
                    }
                    else if (m && !m->prismShaderName.empty())
                    {
                        if (auto it = m_customMaterialPsos.find(m->prismShaderName); it != m_customMaterialPsos.end())
                            pso = it->second.Get();
                    }
                    else if (dblSided)
                    {
                        pso = m_pbrDoubleSidedPso.Get();
                    }

                    u32 flags = 0u;
                    if (isSkinned) flags |= kMatFlagSkinned;
                    if (m && m->isTerrainSplat) flags |= kMatFlagTerrainSplat;
                    if (isWater) flags |= kMatFlagWater;
                    if (m && m->windStrength > 0.001f) flags |= kMatFlagFoliageWind;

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

                    DrawItem di{
                        .pso             = pso,
                        .mesh            = mesh,
                        .material        = m,
                        .indexStart      = idxStart,
                        .indexCount      = idxCount,
                        .objCbAddr       = m_uploadRing.allocateConstant(frameSlot, obj).gpuAddress,
                        .bonePaletteAddr = boneAddr,
                        .worldAabb       = worldBox,
                        .castShadows     = mr.castShadows && !isWater,
                        .wireframe       = wire,
                        .doubleSided     = dblSided,
                        .isWater         = isWater
                    };
                    if (isWater) m_waterItems.push_back(di);
                    else         m_opaqueItems.push_back(di);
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

        // High-Performance State-Change Minimization: Sort draw items by (PSO -> Mesh -> Material)!
        std::sort(m_opaqueItems.begin(), m_opaqueItems.end(), [](const DrawItem& a, const DrawItem& b) {
            if (a.pso != b.pso) return a.pso < b.pso;
            if (a.mesh != b.mesh) return a.mesh < b.mesh;
            return a.material < b.material;
        });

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

        // Gather Dynamic Scene Lights (zero-allocation scratch vector)
        m_gpuLights.clear();
        reg.each<ecs::TransformComponent, ecs::LightComponent>(
            [&](ecs::EntityId e, const auto& tr, const auto& lc) {
                const auto* tag = reg.tryGet<ecs::TagComponent>(e);
                if ((tag && !tag->active) || !lc.enabled) return;
                if (m_gpuLights.size() >= 64) return;

                GpuLightData gl{};
                gl.positionAndType   = Vec4(tr.worldPosition, static_cast<f32>(static_cast<u32>(lc.type)));
                gl.directionAndRange = Vec4(tr.forward(), lc.range);
                gl.colorAndIntensity = Vec4(lc.color, lc.intensity);
                gl.spotParams        = Vec4(std::cos(lc.innerConeDeg * kDegToRad),
                                            std::cos(lc.outerConeDeg * kDegToRad),
                                            lc.castShadows ? 1.0f : 0.0f, 0.0f);
                m_gpuLights.push_back(gl);
            });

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
        frameCB.proj                  = camera.proj;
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
            cmd->SetPipelineState(m_shadowPso.Get());
            cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

            for (u32 c = 0; c < 4; ++c)
            {
                const LONG ox = static_cast<LONG>((c % 2) * tileRes);
                const LONG oy = static_cast<LONG>((c / 2) * tileRes);
                const D3D12_VIEWPORT qVp{ static_cast<f32>(ox), static_cast<f32>(oy), static_cast<f32>(tileRes), static_cast<f32>(tileRes), 0.0f, 1.0f };
                const D3D12_RECT qSc{ ox, oy, ox + static_cast<LONG>(tileRes), oy + static_cast<LONG>(tileRes) };
                cmd->RSSetViewports(1, &qVp);
                cmd->RSSetScissorRects(1, &qSc);

                const auto shCb = m_uploadRing.allocateConstant(frameSlot, ShadowCBData{ cascadeVPs[c], { elapsedTime, env.windStrength, 0.0f, 0.0f } });
                cmd->SetGraphicsRootConstantBufferView(0, shCb.gpuAddress);

                const Mesh* boundShadowMesh = nullptr;
                for (const auto& item : m_opaqueItems)
                {
                    if (!item.castShadows) continue;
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
            }

            m_cmdCtx.transition(m_shadowMap.native(), m_shadowMap.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();
        }
        else
        {
            m_cmdCtx.transition(m_shadowMap.native(), m_shadowMap.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
        }

        // =====================================================================
        // PASS 2: Main HDR PBR Forward Pass (Sorted by PSO & Mesh + Pre-Integrated IBL)
        // =====================================================================
        m_cmdCtx.beginGpuPass("PBRForward");
        m_cmdCtx.transition(m_hdrColor.native(), m_hdrColor.state(), D3D12_RESOURCE_STATE_RENDER_TARGET);
        m_cmdCtx.transition(m_mainDepth.native(), m_mainDepth.state(), D3D12_RESOURCE_STATE_DEPTH_WRITE);
        m_cmdCtx.flushBarriers();

        const D3D12_CPU_DESCRIPTOR_HANDLE hdrRtv  = m_hdrColor.rtv().cpu;
        const D3D12_CPU_DESCRIPTOR_HANDLE mainDsv = m_mainDepth.dsv().cpu;
        const f32 clearHdr[4] = { 0.05f, 0.06f, 0.08f, 1.0f };
        cmd->OMSetRenderTargets(1, &hdrRtv, FALSE, &mainDsv);
        cmd->ClearRenderTargetView(hdrRtv, clearHdr, 0, nullptr);
        cmd->ClearDepthStencilView(mainDsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);

        const D3D12_VIEWPORT vp{ 0.0f, 0.0f, static_cast<f32>(vpExt.width), static_cast<f32>(vpExt.height), 0.0f, 1.0f };
        const D3D12_RECT scissor{ 0, 0, static_cast<LONG>(vpExt.width), static_cast<LONG>(vpExt.height) };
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

        ID3D12PipelineState* boundPso = nullptr;
        const Mesh* boundMesh = nullptr;
        for (const auto& item : m_opaqueItems)
        {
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
        m_cmdCtx.endGpuPass();

        // =====================================================================
        // PASS 3: Photorealistic Sky Atmosphere & 3D Raymarched Volumetric Clouds
        // =====================================================================
        m_cmdCtx.beginGpuPass("SkyAndClouds");
        cmd->SetGraphicsRootSignature(m_skyRS.Get());
        cmd->SetPipelineState(m_skyPso.Get());
        cmd->SetGraphicsRootConstantBufferView(0, frameCbAlloc.gpuAddress);
        cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        cmd->DrawInstanced(3, 1, 0, 0);
        m_cmdCtx.endGpuPass();

        // =====================================================================
        // PASS 4: Beer-Lambert Gerstner Water Surface
        // =====================================================================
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

        // =====================================================================
        // PASS 5: Ember HDR GPU-Instanced Particle VFX Pass
        // =====================================================================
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

        // =====================================================================
        // PASS 6: Debug Lines, Skeleton Bones, Brush Cursor & 3D Transform Gizmos
        // =====================================================================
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

        // Transition HDR Color & Main Depth to SRV for DXR 1.1 RTGI, Compute GTAO, Bloom & PostProcess
        m_cmdCtx.transition(m_hdrColor.native(), m_hdrColor.state(),
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        m_cmdCtx.transition(m_mainDepth.native(), m_mainDepth.state(),
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

        // =====================================================================
        // PASS 7: Hardware DXR 1.1 Inline RayQuery (RT Soft Shadows + RTAO + Sky Bounce GI) + A-Trous Denoiser
        // =====================================================================
        if (dxrActiveThisFrame)
        {
            m_cmdCtx.beginGpuPass("DXR_RaytracedGI");
            const Extent2u rtExt = m_rtGiA.extent();
            const u32 gx = (rtExt.width + 7) / 8;
            const u32 gy = (rtExt.height + 7) / 8;

            cmd->SetComputeRootSignature(m_rtGiRS.Get());
            m_cmdCtx.transition(m_rtGiA.native(), m_rtGiA.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            RtGiCBData rcb{};
            rcb.invViewProj       = frameCB.invViewProj;
            rcb.cameraPosAndTime  = Vec4(camera.position, elapsedTime);
            rcb.sunDirAndSoftness = Vec4(sunDir, m_settings.rtShadowSoftness);
            rcb.rtParams          = Vec4(m_settings.rtAoRadius,
                                         static_cast<f32>(m_frameIndex),
                                         m_settings.rtSoftShadows ? 1.0f : 0.0f,
                                         m_settings.rtAmbientOcclusion ? 1.0f : 0.0f);
            rcb.texSizeAndStep    = Vec4(static_cast<f32>(rtExt.width), static_cast<f32>(rtExt.height), 1.0f, 0.0f);
            const auto rtCbAlloc  = m_uploadRing.allocateConstant(frameSlot, rcb);

            // Step 1: Hardware DXR 1.1 Trace (cs_6_5) -> m_rtGiA
            cmd->SetPipelineState(m_rtGiPso.Get());
            cmd->SetComputeRootConstantBufferView(0, rtCbAlloc.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, m_rtScene.tlasSrv(frameSlot).gpu);
            cmd->SetComputeRootDescriptorTable(2, m_mainDepth.srv().gpu);
            cmd->SetComputeRootDescriptorTable(3, m_rtGiA.uav().gpu);
            cmd->Dispatch(gx, gy, 1);

            // Step 2: 5x5 A-Trous Depth-Aware Denoise Pass 1 (step = 1) m_rtGiA -> m_rtGiB
            m_cmdCtx.transition(m_rtGiA.native(), m_rtGiA.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_rtGiB.native(), m_rtGiB.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            cmd->SetPipelineState(m_rtDenoisePso.Get());
            cmd->SetComputeRootConstantBufferView(0, rtCbAlloc.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, m_mainDepth.srv().gpu);
            cmd->SetComputeRootDescriptorTable(2, m_rtGiA.srv().gpu);
            cmd->SetComputeRootDescriptorTable(3, m_rtGiB.uav().gpu);
            cmd->Dispatch(gx, gy, 1);

            // Step 3: 5x5 A-Trous Depth-Aware Denoise Pass 2 (step = 2) m_rtGiB -> m_rtGiA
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

            m_cmdCtx.transition(m_rtGiA.native(), m_rtGiA.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();
        }
        else
        {
            m_cmdCtx.transition(m_rtGiA.native(), m_rtGiA.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
        }

        // =====================================================================
        // PASS 8: Compute GTAO (Screen-Space Ambient Occlusion + Bilateral Blur)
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

        // =====================================================================
        // PASS 9: Compute Shader HDR Bloom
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
            cmd->SetComputeRootDescriptorTable(1, m_hdrColor.srv().gpu);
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

        D3D12_VIEWPORT ppVp = vp;
        D3D12_RECT ppSc = scissor;
        if (targetViewport.isValid())
        {
            const f32 vx = std::clamp(targetViewport.x, 0.0f, static_cast<f32>(vpExt.width - 1));
            const f32 vy = std::clamp(targetViewport.y, 0.0f, static_cast<f32>(vpExt.height - 1));
            const f32 vw = std::clamp(targetViewport.width, 1.0f, static_cast<f32>(vpExt.width) - vx);
            const f32 vh = std::clamp(targetViewport.height, 1.0f, static_cast<f32>(vpExt.height) - vy);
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

        f32 sunUvX = 0.5f, sunUvY = 0.2f, activeGodRays = 0.0f;
        if (m_settings.godRaysEnabled && m_settings.godRayIntensity > 0.001f)
        {
            const f32 sunAlign = Vec3::dot(camera.forward, sunDir);
            if (sunAlign > 0.05f)
            {
                const Vec3 sunWorld = camera.position + sunDir * 400.0f;
                const Vec4 sunClip  = viewProj.transformVec4({ sunWorld.x, sunWorld.y, sunWorld.z, 1.0f });
                if (sunClip.w > 0.001f)
                {
                    sunUvX = (sunClip.x / sunClip.w) * 0.5f + 0.5f;
                    sunUvY = -(sunClip.y / sunClip.w) * 0.5f + 0.5f;
                    activeGodRays = m_settings.godRayIntensity * std::clamp((sunAlign - 0.05f) * 2.2f, 0.0f, 1.0f);
                }
            }
        }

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
        const auto ppAlloc = m_uploadRing.allocateConstant(frameSlot, pp);

        cmd->SetGraphicsRootSignature(m_postProcessRS.Get());
        cmd->SetPipelineState(m_postProcessPso.Get());
        cmd->SetGraphicsRootConstantBufferView(0, ppAlloc.gpuAddress);
        cmd->SetGraphicsRootDescriptorTable(1, m_hdrColor.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(2, m_bloomA.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(3, m_ssaoRaw.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(4, m_mainDepth.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(5, m_rtGiA.srv().gpu);
        cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        cmd->DrawInstanced(3, 1, 0, 0);
        m_cmdCtx.endGpuPass();

        // =====================================================================
        // PASS 11: Native DirectX 12 AcheronUI Studio Pass
        // =====================================================================
        if (uiPassCallback)
        {
            m_cmdCtx.beginGpuPass("AcheronUI");
            cmd->RSSetViewports(1, &vp);
            cmd->RSSetScissorRects(1, &scissor);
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
                                      vpExt.width, vpExt.height, screenshotOutPath))
            {
                ACH_LOG_INFO("Renderer", "Saved screenshot to '{}'.", screenshotOutPath);
            }
        }

        m_stats.drawCalls           = mainDraws;
        m_stats.shadowDrawCalls     = shadowDraws;
        m_stats.triangles           = totalTris;
        m_stats.culledObjects       = culledCount;
        m_stats.activeLights        = lightCount;
        m_stats.activeParticles     = totalParticles;
        m_stats.debugLines          = static_cast<u32>((depthLines.size() + overlayLines.size()) / 2);
        m_stats.blasCount           = m_rtScene.cachedBlasCount();
        m_stats.tlasInstances       = dxrActiveThisFrame ? m_rtScene.lastInstanceCount() : 0u;
        m_stats.dxrSupported        = m_rtScene.isSupported();
        m_stats.dxrActive           = dxrActiveThisFrame;
        m_stats.uploadRingUsedBytes = m_uploadRing.usedBytes(frameSlot);
    }
}
