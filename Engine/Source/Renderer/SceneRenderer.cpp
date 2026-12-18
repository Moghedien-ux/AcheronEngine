#include <Acheron/Renderer/SceneRenderer.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Core/Profiler.h>
#include <Acheron/ECS/Components.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <sstream>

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
        constexpr u32 kMatFlagShadingEye     = 256u;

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
            Mat4 unjitteredViewProj;
            Mat4 prevViewProj;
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
            Vec4 inputSizeAndInv;
            Vec4 jitterAndTsr;
        };

        struct alignas(16) DeferredParamsCBData
        {
            Vec4 dxrWeights;        // rtShadowStr, rtAoStr, rtBounceStr, rtReflStr
            Vec4 screenAndContact;  // invW, invH, contactShadowStr, ssaoStr
            Vec4 sunScreenAndDebug; // sunUvX, sunUvY, debugViewMode, weatherWetness
            Vec4 interiorGiParams;  // interiorSkyOcclusion, localShadowStr, localBounceStr, localTileCount
            Vec4 cloudShadowParams; // camWorldX, camWorldZ, invCloudShadowSpan, cloudShadowStr
            Vec4 aerialParams;      // aerialPerspectiveStr, fogStart, fogDensity, unused
        };

        struct alignas(16) GpuCullBatchData
        {
            Vec4 aabbMin;
            Vec4 aabbMax;
            u32  drawMeta[4];
        };

        struct alignas(16) GpuCullCBData
        {
            Mat4 prevViewProj;
            Vec4 frustumPlanes[6];
            Vec4 hizParams;
            u32  batchMeta[4];
        };

        struct alignas(16) CloudCBData
        {
            Mat4 invViewProj;
            Mat4 prevViewProj;
            Vec4 camPosAndTime;
            Vec4 sunDirAndInt;
            Vec4 sunColorAndCov;
            Vec4 zenithAndType;
            Vec4 horizonAndAlt;
            Vec4 groundAndThick;
            Vec4 windAndShadow;
            Vec4 texAndFrame;
        };

        struct alignas(16) WindFieldCBData
        {
            Vec4 centerAndExtent;
            Vec4 baseWind;
            Vec4 impulses[8];
        };

        struct alignas(16) OceanParamsCBData
        {
            Vec4 waves;       // waveAmp, choppiness, foamStr, waterLevel
            Vec4 screenTime;  // invW, invH, elapsedTime, cloudShadowStr
            Vec4 cloudCenter; // camX, camZ, invSpan, unused
        };

        struct alignas(16) OceanSimCBData
        {
            Vec4 simTimeAndWind;
            Vec4 windDirAndPatch;
            Vec4 rippleCenterMove;
            Vec4 rippleImpulse;
        };

        struct alignas(16) SssCBData
        {
            Vec4 texSizeAndStrength; // w, h, sssStrength, sssWorldRadius
            Vec4 projParams;         // proj[2][2], proj[3][2], fovScale, axis
        };

        struct alignas(16) HairSimCBData
        {
            Mat4 headWorld;
            Vec4 simParams;           // dt, elapsedTime, windStrength, resetFlag
            Vec4 headSphere;          // center.xyz, radius
            Vec4 strandConfig;        // strandCount, segmentsPerStrand, strandLength, damping
            Vec4 windCenterAndScale;  // windFieldCenterXZ.xy, windFieldScale (1/160), windScale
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
            Vec4 opticsParams;       // anamorphicAspect, catsEyeStrength, pad, pad
        };

        struct alignas(16) MeshletPassCBData
        {
            Vec4 frustumPlanes[6];
            Mat4 hiZViewProj;
            u32  meshletRange[4];    // firstMeshlet, meshletCount, doubleSided, debugViewMode
            Vec4 lodParams;          // projScaleY, lodErrorThresholdPx, maxWorldScale, lodCrossfadeWidthPx
            u32  cullFlags[4];       // frustumEnable, coneEnable, hiZEnable, pad
            Vec4 hizMipDims;         // mip0W, mip0H, hizBias, unused
            u32  instanceRange[4];   // instanceBase, instanceCount, isInstanced, pad
        };

        struct alignas(16) AtmoCBData
        {
            Vec4 sunDirAndInt;
            Vec4 sunColorAndTime;
            Vec4 zenithAndRayleigh;
            Vec4 horizonAndMie;
            Vec4 groundAndCamY;
            Vec4 dims;
            Mat4 invViewProj;
            Vec4 camPosAndMaxDist;
        };

        struct alignas(16) VrsCBData
        {
            u32 screenW;
            u32 screenH;
            u32 tileSize;
            u32 tilesX;
            f32 varianceThreshold;
            f32 motionThresholdPx;
            f32 hasPrevHdr;
            f32 tilesY;
        };

        struct alignas(16) SkyAtmoCBData
        {
            Vec4 params;               // x: physicalAtmoEnable, y: nightSkyEnable, z: auroraStrength, w: trueSunIntensity
            Vec4 trueSunDirAndNightW;  // xyz: true sunDir, w: nightWeight
            Vec4 moonDirAndPhase;      // xyz: moonDir, w: lunar phase (0..1)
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

        struct alignas(16) FroxelCBData
        {
            Mat4 invViewProj;
            Mat4 prevViewProj;
            Mat4 cascadeVP[4];
            Vec4 cascadeSplits;
            Vec4 camPosAndTime;
            Vec4 camForwardAndHist;
            Vec4 sunDirAndInt;
            Vec4 sunColAndAniso;
            Vec4 fogParams;
            Vec4 skyAndLights;
            Vec4 cloudAndFrame;
            Vec4 gridDims;
            Vec4 localShadowParams;
        };

        struct alignas(16) ClusterCullCBData
        {
            Mat4 view;
            Mat4 invProj;
            Vec4 zParams;
            u32  dims[4];
        };

        struct alignas(16) DdgiCBData
        {
            Vec4 originAndSpacingX;
            Vec4 gridDimsAndSpacingY;
            Vec4 sunDirAndInt;
            Vec4 sunColAndFrame;
            Vec4 hysteresisAndAtlas;
            int  scrollOffset[4];
            int  scrollDelta[4];
            Vec4 relocationParams;
        };

        struct alignas(16) GrassCullCBData
        {
            Vec4 frustumPlanes[6];
            Mat4 hizViewProj;
            Vec4 camPosAndMaxDist;
            Vec4 hizMipDims;
            u32  counts[4];
        };

        struct alignas(16) SkinComputeCBData
        {
            u32 vertexCount;
            u32 boneCount;
            u32 hasBones;
            u32 pad;
        };

        struct alignas(16) ProbeBakeCBData
        {
            Vec4 probePosAndFlags;
            Vec4 sunDirAndInt;
            Vec4 sunColAndCounts;
            Vec4 skyZenithAndLightCnt;
            Vec4 skyHorizonAndAmb;
            Vec4 groundColorAndHasDxr;
        };

        struct alignas(16) ClusterDdgiCBData
        {
            Vec4 clusterDimsAndEnable;
            Vec4 clusterZRange;
            Vec4 ddgiOriginAndSpacingX;
            Vec4 ddgiDimsAndSpacingY;
            Vec4 ssgiParams;
            int  ddgiScrollOffset[4];
            Vec4 terrainShadowBounds;
            // Acheron 23.0 — Far DDGI Cascade & Local Reflection Probes
            Vec4 ddgiFarOriginAndSpacingX;
            Vec4 ddgiFarDimsAndSpacingY;
            int  ddgiFarScrollOffset[4];
            Vec4 reflProbeCountAndFlags;
            Vec4 reflProbePosRadius[4];
            Vec4 reflProbeBoxExtents[4];
        };

        struct alignas(16) TerrainQuadNodeData
        {
            f32 minX;
            f32 minZ;
            f32 sizeX;
            f32 sizeZ;
            f32 minY;
            f32 maxY;
            u32 lodLevel;
            u32 parentIndex;
        };

        struct alignas(16) TerrainCullCBData
        {
            Mat4 prevViewProj;
            Vec4 frustumPlanes[6];
            Vec4 cameraPosAndNodeCount;
            Vec4 lodRanges0;
            Vec4 lodRanges1;
            Vec4 hizParams;
        };

        struct alignas(16) TerrainRenderCBData
        {
            Vec4 terrainBounds;
            Vec4 terrainTexelWorld;
            Vec4 terrainPbrParams;
            Vec4 terrainStyleParams0;
            u32  terrainMeta[4];
        };

        struct alignas(16) TerrainCascadeCBData
        {
            Mat4 customShadowVP{ Mat4::identity() };
            u32  cascadeIdx{ 0 };
            u32  useCustomVP{ 0 };
            u32  pad[2]{ 0, 0 };
        };

        struct alignas(16) VsmMarkCBData
        {
            std::array<Mat4, 4> clipmapViewProj;
            Vec4 params;            // x: enable, y: pagesPerAxis (16), z: atlasPagesPerAxis (16), w: pageTexels (128)
            Vec4 clipmapTexelWorld;
            i32  toroidalOrigin[4][4]; // per clipmap: originPageX, originPageY, screenW (in [0]), screenH (in [0])
            u32  markMeta[4];          // x: frameIndex, y: totalPages (1024), z: unused, w: unused
        };

        struct alignas(16) VtBakeCBData
        {
            Vec4 terrainBounds;
            Vec4 terrainSize; // x: worldWidth, y: worldDepth, z: snowCoverage, w: waterLevel
            u32  bakeMeta[4]; // x: jobCount, y: feedbackSlots (5440), z: matFlags, w: atlasPagesPerAxis (16)
        };

        struct VtBakeJob
        {
            u32 tileX{ 0 };
            u32 tileY{ 0 };
            u32 mip{ 0 };
            u32 physPage{ 0 };
        };

        struct alignas(16) VisDrawDesc
        {
            Mat4 world{ Mat4::identity() };
            Mat4 normalMatrix{ Mat4::identity() };
            Vec4 baseColor{ 1.0f, 1.0f, 1.0f, 1.0f };
            Vec4 pbrParams{ 0.0f, 0.5f, 1.0f, 0.0f };
            Vec4 emissiveAndStrength{ 0.0f, 0.0f, 0.0f, 0.0f };
            Vec4 uvAndSelection{ 1.0f, 1.0f, 0.0f, 0.0f };
            Vec4 clearcoatAndUvOffset{ 0.0f, 0.1f, 0.0f, 0.0f };
            Vec4 specialParams{ 0.0f, 0.0f, 0.0f, 0.0f };
            u32  textureIndices[4]{ 0u, 1u, 0u, 0u };
            Vec4 styleParams0{ 3.0f, 0.08f, 0.45f, 0.0f };
            Vec4 styleParams1{ 0.1f, 0.06f, 0.08f, 0.0f };
            Mat4 prevWorld{ Mat4::identity() };
            Vec4 heroBrdfParams{ 0.0f, 0.0f, 0.0f, 0.0f };
            u32  visMeta[4]{ 0u, 0u, 0u, 0u }; // x: isInstanced, y: instanceBase, z: doubleSided, w: reserved
            Vec4 visExtra{ 1.0f, 0.0f, 0.0f, 0.0f }; // x: maxWorldScale
        };
        static_assert(sizeof(VisDrawDesc) == 384, "VisDrawDesc must match HLSL layout");

        struct alignas(16) VisClusterJob
        {
            u32 drawIndex{ 0 };
            u32 meshletIndex{ 0 };
            u32 instanceIndex{ 0 };
            u32 pad{ 0 };
        };

        struct alignas(16) VisCullCBData
        {
            Vec4 frustumPlanes[6]{};
            Mat4 hiZViewProj{ Mat4::identity() };
            Vec4 lodParams{ 1080.0f, 0.8f, 6.0f, 1.0f };
            Vec4 hizMipDims{ 960.0f, 540.0f, 0.0025f, 0.0f };
            u32  cullMeta[4]{ 0u, 1920u, 1080u, 7u };
        };

        struct alignas(16) VisShadeCBData
        {
            u32 shadeMeta[4]{ 0u, 0u, 0u, 0u };
        };

        struct alignas(16) VisDepthCBData
        {
            u32 visScreen[4]{ 0u, 0u, 0u, 0u };
        };

        struct alignas(16) ParticleCBData
        {
            Mat4 viewProj;
            Vec4 camRight;
            Vec4 camUp;
            Vec4 camForwardAndSoftDist;
            Vec4 camPosAndFogFar;
            Vec4 sunDirAndInt;
            Vec4 sunColorAndTime;
            Vec4 skyAmbientAndFogEn;
        };

        struct alignas(16) ParticleSimCBData
        {
            Mat4 viewProj;
            Mat4 invViewProj;
            Vec4 camPosAndDt;
            Vec4 timeAndWind;
            Vec4 windCenterAndScale;
            Vec4 spawnOriginAndRad;
            Vec4 baseColorAndMode;
            Vec4 screenSizeAndDepth;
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
            Mat4 prevViewProj;
            Vec4 svgfParams;
            Vec4 rtSunColAndMaxMat;
        };

        struct alignas(16) SsaoCBData
        {
            Mat4 invProj;
            Mat4 view;
            Vec4 texSizeAndRadius;
            Vec4 blurDirAndDepth;
            Mat4 invViewProj;
            Mat4 prevViewProj;
            Mat4 invView;
        };

        struct BloomConstants
        {
            f32 invDstX, invDstY;
            f32 threshold, softKnee;
            f32 isFirstMip, upsampleRadius;
            f32 bloomMix, pad;
        };

        struct alignas(16) SsrPassCB
        {
            Mat4  gViewProj;
            Mat4  gInvViewProj;
            Mat4  gPrevViewProj;
            Vec4  gCameraPosAndTime;
            Vec4  gScreenAndFade;
            Vec4  gRayStepAndMax;
            Vec4  gRoughnessParams;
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
            f32 ssrStrength;

            f32 autoExposureEnable;
            f32 underwaterWeight;
            f32 elapsedTime;
            f32 lensGlareStrength;
            f32 colorLutStrength;
            f32 colorLutBlend;
            f32 lensGhostStrength;
            f32 filmGrainStrength;
            f32 localExposureStrength;
            f32 purkinjeStrength;
            f32 lensDirtStrength;
            f32 sunColorR;
            f32 sunColorG;
            f32 sunColorB;
            f32 sunOpticsWeight;
            Vec4 hdr10Params;
        };

        struct alignas(16) MotionBlurCBData
        {
            Vec4 screenAndInv;
            Vec4 tileDimsAndParams;
            Vec4 depthAndFrame;
        };

        struct alignas(16) WorldScatterCBData
        {
            Vec4 frustumPlanes[6];
            Vec4 camPosAndMaxDist;
            Vec4 terrainBounds;
            Vec4 gridOriginAndStep;
            Vec4 scaleAndSlope;
            Vec4 altWaterAlign;
            u32  drawAndSeed[4];
            Vec4 jitterAndPad;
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
        m_rtMaterials.reserve(256);
        m_gpuLights.reserve(1024);
        m_localShadowTiles.reserve(kMaxLocalShadowTiles);
        m_addParticles.reserve(512);
        m_alphaParticles.reserve(512);

        // Acheron 12.0: GPU timestamp profiler + frame graph pass ordering
        m_gpuTimestamps.initialize(16u, 1000000u);
        const u32 resShadow = m_frameGraph.addResource({ "ShadowMap", FrameGraphResourceKind::Depth, 0u, 2048u, 2048u });
        const u32 resGbuf = m_frameGraph.addResource({ "GBuffer", FrameGraphResourceKind::Color, 0u, 1u, 1u });
        const u32 resHdr = m_frameGraph.addResource({ "HDR", FrameGraphResourceKind::Color, 0u, 1u, 1u });
        const u32 resFinal = m_frameGraph.addResource({ "Final", FrameGraphResourceKind::Color, 0u, 1u, 1u });
        m_frameGraph.addPass({ "Shadow", {}, { resShadow } });
        m_frameGraph.addPass({ "GBuffer", { resShadow }, { resGbuf } });
        m_frameGraph.addPass({ "Lighting", { resGbuf }, { resHdr } });
        m_frameGraph.addPass({ "Post", { resHdr }, { resFinal } });
        std::string fgError;
        (void)m_frameGraph.topologicalOrder(m_passOrder, fgError);

        // Acheron 12.0: bindless resource table for render targets / buffers
        m_bindless.initialize(256u);
        m_bindless.add("ShadowMap");
        m_bindless.add("GBufferAlbedo");
        m_bindless.add("GBufferNormal");
        m_bindless.add("HDR");
        m_bindless.add("Final");
        m_bindless.add("DepthMain");

        // Acheron 12.0: virtual shadow map (8x8 light-space pages, 64-page budget)
        m_vsm.initialize(8u, 8u, 64u);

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

        // Persistent 512x512 R16F Real-Time Deformable Snow/Mud Trail Map & Acheron 11.0 Wind / Cloud Shadow Maps
        m_snowTrailMap = rhi::GpuTexture::createRenderTarget(
            m_device, 512, 512, DXGI_FORMAT_R16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 0.0f }, true, L"Acheron_SnowTrailMap");
        m_windFieldMap = rhi::GpuTexture::createRenderTarget(
            m_device, 128, 128, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 0.0f, 0.5f, 0.0f }, true, L"Acheron_WindFieldMap");
        m_cloudShadowMap = rhi::GpuTexture::createRenderTarget(
            m_device, 256, 256, DXGI_FORMAT_R16_FLOAT,
            { 1.0f, 1.0f, 1.0f, 1.0f }, true, L"Acheron_CloudShadowMap");
        m_oceanDispMap = rhi::GpuTexture::createRenderTarget(
            m_device, 256, 256, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 0.0f }, true, L"Acheron_OceanDispMap");
        m_oceanNormalMap = rhi::GpuTexture::createRenderTarget(
            m_device, 256, 256, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 1.0f, 0.0f, 0.0f }, true, L"Acheron_OceanNormalMap");
        m_oceanFftTemp0 = rhi::GpuTexture::createStorage2D(
            m_device, 256, 256, DXGI_FORMAT_R32G32B32A32_FLOAT, L"Acheron_OceanFftTemp0");
        m_oceanFftTemp1 = rhi::GpuTexture::createStorage2D(
            m_device, 256, 256, DXGI_FORMAT_R32G32_FLOAT, L"Acheron_OceanFftTemp1");
        m_oceanDispScratch = rhi::GpuTexture::createStorage2D(
            m_device, 256, 256, DXGI_FORMAT_R16G16B16A16_FLOAT, L"Acheron_OceanDispScratch");
        m_waterRippleA = rhi::GpuTexture::createRenderTarget(
            m_device, 256, 256, DXGI_FORMAT_R16G16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 0.0f }, true, L"Acheron_WaterRippleA");
        m_waterRippleB = rhi::GpuTexture::createRenderTarget(
            m_device, 256, 256, DXGI_FORMAT_R16G16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 0.0f }, true, L"Acheron_WaterRippleB");
        m_colorLut3D = rhi::GpuTexture::createVolume3D(
            m_device, 32, 32, 32, DXGI_FORMAT_R8G8B8A8_UNORM, false, L"Acheron_ColorLut3D");
        m_colorLut3DTarget = rhi::GpuTexture::createVolume3D(
            m_device, 32, 32, 32, DXGI_FORMAT_R8G8B8A8_UNORM, false, L"Acheron_ColorLut3DTarget");
        m_terrainHeightMap = rhi::GpuTexture::createRenderTarget(
            m_device, 512, 512, DXGI_FORMAT_R32_FLOAT, { 0.0f, 0.0f, 0.0f, 0.0f }, false, L"Acheron_TerrainHeightMap");
        m_terrainSplatMap = rhi::GpuTexture::createRenderTarget(
            m_device, 512, 512, DXGI_FORMAT_R8G8B8A8_UNORM, { 1.0f, 0.0f, 0.0f, 0.0f }, false, L"Acheron_TerrainSplatMap");
        m_terrainHeightHash = 0;
        bakeColorGradingPreset(m_settings.colorGradingPreset, false);
        bakeColorGradingPreset(m_settings.colorGradingTargetPreset, true);
        m_atmoTransmittanceLut = rhi::GpuTexture::createRenderTarget(
            m_device, 256, 64, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 1.0f, 1.0f, 1.0f, 1.0f }, true, L"Acheron_AtmoTransmittanceLUT");
        m_atmoSkyViewLut = rhi::GpuTexture::createRenderTarget(
            m_device, 192, 108, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.25f, 0.45f, 0.85f, 1.0f }, true, L"Acheron_AtmoSkyViewLUT");
        m_atmoAerialLut = rhi::GpuTexture::createVolume3D(
            m_device, 32, 32, 32, DXGI_FORMAT_R16G16B16A16_FLOAT, true, L"Acheron_AtmoAerialLUT");

        // Acheron 13.0: Precomputed 3D Perlin-Worley Shape (128^3) + High-Frequency Worley Detail (32^3) Cloud Volumes
        m_cloudShape3D = rhi::GpuTexture::createVolume3D(
            m_device, 128, 128, 128, DXGI_FORMAT_R8G8B8A8_UNORM, true, L"Acheron_CloudShape3D");
        m_cloudDetail3D = rhi::GpuTexture::createVolume3D(
            m_device, 32, 32, 32, DXGI_FORMAT_R8G8B8A8_UNORM, true, L"Acheron_CloudDetail3D");
        m_cloudNoiseBaked = false;

        // Acheron 14.0: 3D Frustum Froxel Volumetric Fog (160x90x64) & World-Space DDGI Atlas (12x6x12 probes)
        m_froxelRawA = rhi::GpuTexture::createVolume3D(
            m_device, 160, 90, 64, DXGI_FORMAT_R16G16B16A16_FLOAT, true, L"Acheron_FroxelRawA");
        m_froxelRawB = rhi::GpuTexture::createVolume3D(
            m_device, 160, 90, 64, DXGI_FORMAT_R16G16B16A16_FLOAT, true, L"Acheron_FroxelRawB");
        m_froxelIntegrated = rhi::GpuTexture::createVolume3D(
            m_device, 160, 90, 64, DXGI_FORMAT_R16G16B16A16_FLOAT, true, L"Acheron_FroxelIntegrated");
        m_ddgiRayData = rhi::GpuTexture::createRenderTarget(
            m_device, 864, 32, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 100.0f }, true, L"Acheron_DdgiRayData");
        for (u32 i = 0; i < 2; ++i)
        {
            m_ddgiIrradiance[i] = rhi::GpuTexture::createRenderTarget(
                m_device, 288, 192, DXGI_FORMAT_R16G16B16A16_FLOAT,
                { 0.0f, 0.0f, 0.0f, 1.0f }, true, L"Acheron_DdgiIrradiance");
            m_ddgiDepth[i] = rhi::GpuTexture::createRenderTarget(
                m_device, 576, 384, DXGI_FORMAT_R16G16_FLOAT,
                { 40.0f, 1600.0f, 0.0f, 0.0f }, true, L"Acheron_DdgiDepth");
            m_ddgiFarIrradiance[i] = rhi::GpuTexture::createRenderTarget(
                m_device, 288, 192, DXGI_FORMAT_R16G16B16A16_FLOAT,
                { 0.0f, 0.0f, 0.0f, 1.0f }, true, L"Acheron_DdgiFarIrradiance");
            m_ddgiFarDepth[i] = rhi::GpuTexture::createRenderTarget(
                m_device, 576, 384, DXGI_FORMAT_R16G16_FLOAT,
                { 120.0f, 14400.0f, 0.0f, 0.0f }, true, L"Acheron_DdgiFarDepth");
        }
        m_localReflProbeAtlas = rhi::GpuTexture::createRenderTarget(
            m_device, 1024, 256, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 1.0f }, true, L"Acheron_LocalReflProbeAtlas");
        m_ddgiHistoryValid    = false;
        m_ddgiFarHistoryValid = false;
        m_reflProbesDirty     = true;

        m_shadowMap = rhi::GpuTexture::createDepthStencil(
            m_device, kShadowMapSize, kShadowMapSize,
            DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_R32_FLOAT,
            L"Acheron_CSMShadowAtlas");

        // 32-Tile (8x4 of 512x512) Local Point/Spot Shadow Atlas!
        m_localShadowAtlas = rhi::GpuTexture::createDepthStencil(
            m_device, kLocalShadowAtlasW, kLocalShadowAtlasH,
            DXGI_FORMAT_R32_TYPELESS, DXGI_FORMAT_D32_FLOAT, DXGI_FORMAT_R32_FLOAT,
            L"Acheron_LocalShadowAtlas");

        // Persistent GPU Default-Heap UAV/SRV Buffers for Strand Hair Physics, Histogram Auto-Exposure & GPU-Driven Culling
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
        m_indirectArgsBuf        = createUavBuffer(static_cast<u64>(kMaxGpuCullBatches) * sizeof(D3D12_DRAW_INDEXED_ARGUMENTS) + 256ull, L"Acheron_GpuCullIndirectArgs");
        m_cullCountersBuf        = createUavBuffer(256ull, L"Acheron_GpuCullCounters");
        m_meshletStatsBuf        = createUavBuffer(256ull, L"Acheron_MeshletStats");
        m_clusterGridBuf         = createUavBuffer(16ull * 9ull * 24ull * 8ull, L"Acheron_ClusterGrid");
        m_clusterIndicesBuf      = createUavBuffer(16ull * 9ull * 24ull * 64ull * sizeof(u32), L"Acheron_ClusterLightIndices");
        m_ddgiProbeOffsetsBuf    = createUavBuffer(864ull * 16ull, L"Acheron_DdgiProbeOffsets");
        m_ddgiFarProbeOffsetsBuf = createUavBuffer(864ull * 16ull, L"Acheron_DdgiFarProbeOffsets");
        m_gpuSimParticlesBuf     = createUavBuffer(4096ull * 64ull, L"Acheron_GpuSimParticles");
        m_gpuSimInstancesBuf     = createUavBuffer(4096ull * sizeof(GpuParticleInstance), L"Acheron_GpuSimParticleInstances");
        m_grassVisibleIdxBuf     = createUavBuffer(128000ull * sizeof(u32), L"Acheron_GrassVisibleIndices");
        m_grassIndirectArgsBuf   = createUavBuffer(256ull, L"Acheron_GrassIndirectArgs");
        m_indirectArgsPass2Buf   = createUavBuffer(static_cast<u64>(kMaxGpuCullBatches) * sizeof(D3D12_DRAW_INDEXED_ARGUMENTS) + 256ull, L"Acheron_GpuCullIndirectArgsPass2");
        m_occludedFlagsBuf       = createUavBuffer(static_cast<u64>(kMaxGpuCullBatches) * sizeof(u32) + 256ull, L"Acheron_GpuCullOccludedFlags");
        m_scatterInstancesBuf    = createUavBuffer(4096ull * sizeof(GpuInstanceData), L"Acheron_WorldScatterInstances");
        m_scatterIndirectArgsBuf = createUavBuffer(256ull, L"Acheron_WorldScatterIndirectArgs");
        m_terrainVisiblePatchesBuf = createUavBuffer(1024ull * 32ull, L"Acheron_TerrainVisiblePatches");
        m_terrainShadowPatchesBuf  = createUavBuffer(1024ull * 32ull, L"Acheron_TerrainShadowPatches");
        m_terrainIndirectArgsBuf   = createUavBuffer(256ull, L"Acheron_TerrainIndirectArgs");
        m_terrainStatsBuf          = createUavBuffer(256ull, L"Acheron_TerrainCdlodStats");
        if (!m_terrainNodesBuf)
        {
            D3D12_HEAP_PROPERTIES hp{ D3D12_HEAP_TYPE_DEFAULT };
            D3D12_RESOURCE_DESC rd{};
            rd.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
            rd.Width            = 1365ull * sizeof(TerrainQuadNodeData);
            rd.Height           = 1;
            rd.DepthOrArraySize = 1;
            rd.MipLevels        = 1;
            rd.SampleDesc.Count = 1;
            rd.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            rhi::checkHr(m_device.device()->CreateCommittedResource(
                &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&m_terrainNodesBuf)),
                "CreateCommittedResource TerrainNodes");
            m_terrainNodesBuf->SetName(L"Acheron_TerrainCdlodNodes");
            m_terrainNodesState = D3D12_RESOURCE_STATE_COMMON;
        }
        if (!m_terrainPatchIB)
        {
            std::vector<u32> patchIndices;
            patchIndices.reserve(16u * 16u * 6u);
            for (u32 gz = 0; gz < 16u; ++gz)
            {
                for (u32 gx = 0; gx < 16u; ++gx)
                {
                    const u32 i00 = gz * 17u + gx;
                    const u32 i10 = (gz + 1u) * 17u + gx;
                    const u32 i11 = i10 + 1u;
                    const u32 i01 = i00 + 1u;
                    patchIndices.push_back(i00); patchIndices.push_back(i10); patchIndices.push_back(i11);
                    patchIndices.push_back(i00); patchIndices.push_back(i11); patchIndices.push_back(i01);
                }
            }
            const u64 ibBytes = patchIndices.size() * sizeof(u32);
            D3D12_HEAP_PROPERTIES defHp{ D3D12_HEAP_TYPE_DEFAULT };
            D3D12_RESOURCE_DESC ibRd{};
            ibRd.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
            ibRd.Width            = ibBytes;
            ibRd.Height           = 1;
            ibRd.DepthOrArraySize = 1;
            ibRd.MipLevels        = 1;
            ibRd.SampleDesc.Count = 1;
            ibRd.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            rhi::checkHr(m_device.device()->CreateCommittedResource(
                &defHp, D3D12_HEAP_FLAG_NONE, &ibRd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&m_terrainPatchIB)),
                "CreateCommittedResource TerrainPatchIB");
            m_terrainPatchIB->SetName(L"Acheron_TerrainPatchIB");

            D3D12_HEAP_PROPERTIES upHp{ D3D12_HEAP_TYPE_UPLOAD };
            rhi::ComPtr<ID3D12Resource> ibStaging;
            rhi::checkHr(m_device.device()->CreateCommittedResource(
                &upHp, D3D12_HEAP_FLAG_NONE, &ibRd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&ibStaging)),
                "CreateTerrainPatchIBStaging");
            void* ibMapped = nullptr;
            D3D12_RANGE noRead{ 0, 0 };
            rhi::checkHr(ibStaging->Map(0, &noRead, &ibMapped), "MapTerrainPatchIB");
            std::memcpy(ibMapped, patchIndices.data(), ibBytes);
            ibStaging->Unmap(0, nullptr);

            m_device.executeImmediate([&](ID3D12GraphicsCommandList* immCmd) {
                immCmd->CopyBufferRegion(m_terrainPatchIB.Get(), 0, ibStaging.Get(), 0, ibBytes);
                D3D12_RESOURCE_BARRIER b{};
                b.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                b.Transition.pResource   = m_terrainPatchIB.Get();
                b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
                b.Transition.StateAfter  = D3D12_RESOURCE_STATE_INDEX_BUFFER;
                immCmd->ResourceBarrier(1, &b);
            });
            m_terrainPatchIbv.BufferLocation = m_terrainPatchIB->GetGPUVirtualAddress();
            m_terrainPatchIbv.SizeInBytes    = static_cast<UINT>(ibBytes);
            m_terrainPatchIbv.Format         = DXGI_FORMAT_R32_UINT;
        }
        m_hairBufferState        = D3D12_RESOURCE_STATE_COMMON;
        m_autoExpHistState       = D3D12_RESOURCE_STATE_COMMON;
        m_autoExpValState        = D3D12_RESOURCE_STATE_COMMON;
        m_indirectArgsState      = D3D12_RESOURCE_STATE_COMMON;
        m_cullCountersState      = D3D12_RESOURCE_STATE_COMMON;
        m_meshletStatsState      = D3D12_RESOURCE_STATE_COMMON;
        m_clusterGridState       = D3D12_RESOURCE_STATE_COMMON;
        m_clusterIndicesState    = D3D12_RESOURCE_STATE_COMMON;
        m_ddgiProbeOffsetsState  = D3D12_RESOURCE_STATE_COMMON;
        m_ddgiFarProbeOffsetsState = D3D12_RESOURCE_STATE_COMMON;
        m_gpuSimParticlesState   = D3D12_RESOURCE_STATE_COMMON;
        m_gpuSimInstancesState   = D3D12_RESOURCE_STATE_COMMON;
        m_grassVisibleIdxState   = D3D12_RESOURCE_STATE_COMMON;
        m_grassIndirectArgsState = D3D12_RESOURCE_STATE_COMMON;
        m_indirectArgsPass2State = D3D12_RESOURCE_STATE_COMMON;
        m_occludedFlagsState     = D3D12_RESOURCE_STATE_COMMON;
        m_scatterInstancesState  = D3D12_RESOURCE_STATE_COMMON;
        m_scatterIndirectArgsState = D3D12_RESOURCE_STATE_COMMON;
        m_terrainVisiblePatchesState = D3D12_RESOURCE_STATE_COMMON;
        m_terrainShadowPatchesState  = D3D12_RESOURCE_STATE_COMMON;
        m_terrainIndirectArgsState   = D3D12_RESOURCE_STATE_COMMON;
        m_terrainStatsState          = D3D12_RESOURCE_STATE_COMMON;

        for (u32 i = 0; i < kFramesInFlight; ++i)
        {
            D3D12_HEAP_PROPERTIES hp{ D3D12_HEAP_TYPE_READBACK };
            D3D12_RESOURCE_DESC rd{};
            rd.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
            rd.Width            = 256ull;
            rd.Height           = 1;
            rd.DepthOrArraySize = 1;
            rd.MipLevels        = 1;
            rd.SampleDesc.Count = 1;
            rd.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            rhi::checkHr(m_device.device()->CreateCommittedResource(
                &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&m_cullCountersReadback[i])),
                "CreateCommittedResource CullReadback");
            m_cullCountersReadback[i]->SetName(L"Acheron_GpuCullReadback");
            m_hasCullReadback[i] = false;

            rhi::checkHr(m_device.device()->CreateCommittedResource(
                &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&m_meshletStatsReadback[i])),
                "CreateCommittedResource MeshletStatsReadback");
            m_meshletStatsReadback[i]->SetName(L"Acheron_MeshletStatsReadback");
            m_hasMeshletStatsReadback[i] = false;

            rhi::checkHr(m_device.device()->CreateCommittedResource(
                &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&m_terrainStatsReadback[i])),
                "CreateCommittedResource TerrainStatsReadback");
            m_terrainStatsReadback[i]->SetName(L"Acheron_TerrainCdlodReadback");
            m_hasTerrainStatsReadback[i] = false;
        }

        // Acheron 12.0 / 26.0 — Streaming Virtual Texture & Multi-Clipmap VSM GPU resources
        m_vtPass.createResources(m_device, 64u, 64u, kVtAtlasPagesPerAxis, kVtAtlasPagesPerAxis, kVtTotalVirtualTiles);
        m_vsmPass.createResources(m_device, kVsmPagesPerAxis, kVsmPagesPerAxis, kVsmAtlasPagesPerAxis, kVsmAtlasPagesPerAxis, kVsmPageTexels);
        m_vtVirtualTiles.assign(kVtTotalVirtualTiles, VtVirtualTile{});
        m_vtPageTableCpu.assign(static_cast<size_t>(kVtTotalVirtualTiles) * 4u, 0u);
        for (u32 i = 0; i < kFramesInFlight; ++i)
        {
            D3D12_HEAP_PROPERTIES hp{ D3D12_HEAP_TYPE_READBACK };
            D3D12_RESOURCE_DESC rd{};
            rd.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
            rd.Width            = m_vtPass.feedbackBytes();
            rd.Height           = 1;
            rd.DepthOrArraySize = 1;
            rd.MipLevels        = 1;
            rd.SampleDesc.Count = 1;
            rd.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            rhi::checkHr(m_device.device()->CreateCommittedResource(
                &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&m_vtReadback[i])),
                "CreateCommittedResource VtReadback");
            m_vtReadback[i]->SetName(L"Acheron_VtReadback");
            m_hasVtReadback[i] = false;
        }

        // Acheron 26.0 — VSM Depth-Buffer Page-Mark buffer (1,024 uints = 4 KiB) + triple-buffered readback
        {
            const u64 markBytes = static_cast<u64>(kVsmTotalVirtualPages) * sizeof(u32);
            m_vsmMarkBuf = createUavBuffer(markBytes, L"Acheron_VsmMarkBuf");
            m_vsmMarkUav = m_device.srvHeap().allocate();
            D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
            uav.Format             = DXGI_FORMAT_R32_TYPELESS;
            uav.ViewDimension      = D3D12_UAV_DIMENSION_BUFFER;
            uav.Buffer.Flags       = D3D12_BUFFER_UAV_FLAG_RAW;
            uav.Buffer.NumElements = kVsmTotalVirtualPages;
            m_device.device()->CreateUnorderedAccessView(m_vsmMarkBuf.Get(), nullptr, &uav, m_vsmMarkUav.cpu);

            for (u32 i = 0; i < kFramesInFlight; ++i)
            {
                D3D12_HEAP_PROPERTIES hp{ D3D12_HEAP_TYPE_READBACK };
                D3D12_RESOURCE_DESC rd{};
                rd.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
                rd.Width            = markBytes;
                rd.Height           = 1;
                rd.DepthOrArraySize = 1;
                rd.MipLevels        = 1;
                rd.SampleDesc.Count = 1;
                rd.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
                rhi::checkHr(m_device.device()->CreateCommittedResource(
                    &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&m_vsmMarkReadback[i])),
                    "CreateCommittedResource VsmMarkReadback");
                m_vsmMarkReadback[i]->SetName(L"Acheron_VsmMarkReadback");
                m_hasVsmMarkReadback[i] = false;
            }
        }

        {
            D3D12_INDIRECT_ARGUMENT_DESC argDesc{};
            argDesc.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
            D3D12_COMMAND_SIGNATURE_DESC sigDesc{};
            sigDesc.ByteStride       = sizeof(D3D12_DRAW_INDEXED_ARGUMENTS);
            sigDesc.NumArgumentDescs = 1;
            sigDesc.pArgumentDescs   = &argDesc;
            rhi::checkHr(m_device.device()->CreateCommandSignature(
                &sigDesc, nullptr, IID_PPV_ARGS(&m_drawIndexedSig)),
                "CreateCommandSignature DrawIndexed");
            m_drawIndexedSig->SetName(L"Sig_DrawIndexedIndirect");
        }
        {
            D3D12_INDIRECT_ARGUMENT_DESC argDesc{};
            argDesc.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW;
            D3D12_COMMAND_SIGNATURE_DESC sigDesc{};
            sigDesc.ByteStride       = sizeof(D3D12_DRAW_ARGUMENTS);
            sigDesc.NumArgumentDescs = 1;
            sigDesc.pArgumentDescs   = &argDesc;
            rhi::checkHr(m_device.device()->CreateCommandSignature(
                &sigDesc, nullptr, IID_PPV_ARGS(&m_drawInstancedSig)),
                "CreateCommandSignature DrawInstanced");
            m_drawInstancedSig->SetName(L"Sig_DrawInstancedIndirect");
        }
        {
            D3D12_INDIRECT_ARGUMENT_DESC argDesc{};
            argDesc.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
            D3D12_COMMAND_SIGNATURE_DESC sigDesc{};
            sigDesc.ByteStride       = sizeof(D3D12_DISPATCH_ARGUMENTS);
            sigDesc.NumArgumentDescs = 1;
            sigDesc.pArgumentDescs   = &argDesc;
            rhi::checkHr(m_device.device()->CreateCommandSignature(
                &sigDesc, nullptr, IID_PPV_ARGS(&m_dispatchSig)),
                "CreateCommandSignature Dispatch");
            m_dispatchSig->SetName(L"Sig_DispatchIndirect");
        }

        // Acheron 27.0 — Visibility Buffer Cluster Lists, Indirect Args & Stats Readback
        m_visVisibleClustersBuf = createUavBuffer(static_cast<u64>(kMaxVisVisibleClusters) * 16ull, L"Acheron_VisVisibleClusters");
        m_visSwClusterListBuf   = createUavBuffer(static_cast<u64>(kMaxVisVisibleClusters) * sizeof(u32), L"Acheron_VisSwClusterList");
        m_visHwClusterListBuf   = createUavBuffer(static_cast<u64>(kMaxVisVisibleClusters) * sizeof(u32), L"Acheron_VisHwClusterList");
        m_visIndirectArgsBuf    = createUavBuffer(256ull, L"Acheron_VisIndirectArgs");
        m_visStatsBuf           = createUavBuffer(256ull, L"Acheron_VisStats");
        for (u32 i = 0; i < kFramesInFlight; ++i)
        {
            D3D12_HEAP_PROPERTIES hp{ D3D12_HEAP_TYPE_READBACK };
            D3D12_RESOURCE_DESC rd{};
            rd.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
            rd.Width            = 32ull;
            rd.Height           = 1;
            rd.DepthOrArraySize = 1;
            rd.MipLevels        = 1;
            rd.SampleDesc.Count = 1;
            rd.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            rhi::checkHr(m_device.device()->CreateCommittedResource(
                &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&m_visStatsReadback[i])),
                "CreateCommittedResource VisStatsReadback");
            m_visStatsReadback[i]->SetName(L"Acheron_VisStatsReadback");
            m_hasVisStatsReadback[i] = false;
        }

        const auto ext = m_swapChain.extent();
        createRenderTargets(ext.width, ext.height);

        m_stats.dxrSupported = m_rtScene.isSupported();
        ACH_LOG_INFO("Renderer", "DX12 Engine 15.0 Open-World Pipeline ready ({}x{}, Froxel, Clustered, DDGI+SSGI, TSR, Meshlets, Clouds, Ocean, DXR 1.1: {}).",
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

            D3D12_DESCRIPTOR_RANGE1 windRange{};
            windRange.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            windRange.NumDescriptors     = 1;
            windRange.BaseShaderRegister = 7; // gWindField : register(t7, space0)
            windRange.RegisterSpace      = 0;
            windRange.Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;

            // Acheron 12.0 — Virtual Texture atlas (t9) + feedback UAV (u0)
            D3D12_DESCRIPTOR_RANGE1 vtAtlasRange{};
            vtAtlasRange.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            vtAtlasRange.NumDescriptors     = 1;
            vtAtlasRange.BaseShaderRegister = 9; // gVtAtlas : register(t9, space0)
            vtAtlasRange.RegisterSpace      = 0;
            vtAtlasRange.Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;

            D3D12_DESCRIPTOR_RANGE1 vtFeedbackRange{};
            vtFeedbackRange.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
            vtFeedbackRange.NumDescriptors     = 1;
            vtFeedbackRange.BaseShaderRegister = 0; // gVtFeedback : register(u0, space0)
            vtFeedbackRange.RegisterSpace      = 0;
            vtFeedbackRange.Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;

            D3D12_ROOT_PARAMETER1 params[15]{};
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

            params[10].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[10].DescriptorTable.NumDescriptorRanges = 1;
            params[10].DescriptorTable.pDescriptorRanges   = &windRange;
            params[10].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_VERTEX;

            params[11].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_SRV;
            params[11].Descriptor.ShaderRegister = 8; // gVtPageTable : register(t8, space0)
            params[11].Descriptor.RegisterSpace  = 0;
            params[11].ShaderVisibility          = D3D12_SHADER_VISIBILITY_PIXEL;

            params[12].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[12].DescriptorTable.NumDescriptorRanges = 1;
            params[12].DescriptorTable.pDescriptorRanges   = &vtAtlasRange;
            params[12].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_PIXEL;

            params[13].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[13].DescriptorTable.NumDescriptorRanges = 1;
            params[13].DescriptorTable.pDescriptorRanges   = &vtFeedbackRange;
            params[13].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_PIXEL;

            params[14].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
            params[14].Descriptor.ShaderRegister = 3; // VtCB : register(b3)
            params[14].ShaderVisibility          = D3D12_SHADER_VISIBILITY_PIXEL;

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

        // 3. Sky Dome + Volumetric Cloud Composite + Physical Atmosphere LUTs Root Signature
        {
            D3D12_DESCRIPTOR_RANGE1 cloudR{}; cloudR.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; cloudR.NumDescriptors = 1; cloudR.BaseShaderRegister = 0; cloudR.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 skyLutR{}; skyLutR.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; skyLutR.NumDescriptors = 1; skyLutR.BaseShaderRegister = 1; skyLutR.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 transLutR{}; transLutR.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; transLutR.NumDescriptors = 1; transLutR.BaseShaderRegister = 2; transLutR.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;

            D3D12_ROOT_PARAMETER1 params[5]{};
            params[0].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
            params[0].Descriptor.ShaderRegister = 0;
            params[0].ShaderVisibility          = D3D12_SHADER_VISIBILITY_PIXEL;
            params[1].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[1].DescriptorTable           = { 1, &cloudR };
            params[1].ShaderVisibility          = D3D12_SHADER_VISIBILITY_PIXEL;
            params[2].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[2].DescriptorTable           = { 1, &skyLutR };
            params[2].ShaderVisibility          = D3D12_SHADER_VISIBILITY_PIXEL;
            params[3].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[3].DescriptorTable           = { 1, &transLutR };
            params[3].ShaderVisibility          = D3D12_SHADER_VISIBILITY_PIXEL;
            params[4].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
            params[4].Descriptor.ShaderRegister = 1;
            params[4].ShaderVisibility          = D3D12_SHADER_VISIBILITY_PIXEL;

            D3D12_STATIC_SAMPLER_DESC sampler = makeStaticSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_PIXEL);
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{};
            desc.Version                    = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1.NumParameters     = _countof(params);
            desc.Desc_1_1.pParameters       = params;
            desc.Desc_1_1.NumStaticSamplers = 1;
            desc.Desc_1_1.pStaticSamplers   = &sampler;
            m_skyRS = rhi::createRootSignature(m_device.device(), desc, L"RS_SkyAtmosphere");
        }

        // 4. Ember Particle VFX Root Signature (b0 CBV ALL + t0 Root SRV VS + t1 OpaqueSceneCopy PS + t2 FroxelFog PS + s0)
        {
            D3D12_DESCRIPTOR_RANGE1 psSrv0{}; psSrv0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; psSrv0.NumDescriptors = 1; psSrv0.BaseShaderRegister = 1; psSrv0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 psSrv1{}; psSrv1.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; psSrv1.NumDescriptors = 1; psSrv1.BaseShaderRegister = 2; psSrv1.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;

            D3D12_ROOT_PARAMETER1 params[4]{};
            params[0].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
            params[0].Descriptor.ShaderRegister = 0;
            params[0].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;

            params[1].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_SRV;
            params[1].Descriptor.ShaderRegister = 0;
            params[1].ShaderVisibility          = D3D12_SHADER_VISIBILITY_VERTEX;

            params[2].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[2].DescriptorTable.NumDescriptorRanges = 1;
            params[2].DescriptorTable.pDescriptorRanges   = &psSrv0;
            params[2].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_PIXEL;

            params[3].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[3].DescriptorTable.NumDescriptorRanges = 1;
            params[3].DescriptorTable.pDescriptorRanges   = &psSrv1;
            params[3].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_PIXEL;

            D3D12_STATIC_SAMPLER_DESC sampler = makeStaticSampler(
                0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_PIXEL);

            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{};
            desc.Version                    = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1.NumParameters     = _countof(params);
            desc.Desc_1_1.pParameters       = params;
            desc.Desc_1_1.NumStaticSamplers = 1;
            desc.Desc_1_1.pStaticSamplers   = &sampler;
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

        // 7. Hardware DXR 1.1 RTGI + Multi-Bounce Radiance + Reflections RS (b0 + t0..t5 + t6 gRtMaterials + t7 gSkyViewLut + u0..u2 + s0)
        {
            D3D12_DESCRIPTOR_RANGE1 srvRanges[7]{};
            for (u32 i = 0; i < 6; ++i)
            {
                srvRanges[i].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
                srvRanges[i].NumDescriptors     = 1;
                srvRanges[i].BaseShaderRegister = i;
                srvRanges[i].Flags              = (i == 0) ? D3D12_DESCRIPTOR_RANGE_FLAG_NONE : D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            }
            srvRanges[6].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            srvRanges[6].NumDescriptors     = 1;
            srvRanges[6].BaseShaderRegister = 7;
            srvRanges[6].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;

            D3D12_DESCRIPTOR_RANGE1 uavRanges[3]{};
            for (u32 i = 0; i < 3; ++i)
            {
                uavRanges[i].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
                uavRanges[i].NumDescriptors     = 1;
                uavRanges[i].BaseShaderRegister = i;
                uavRanges[i].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            }

            D3D12_ROOT_PARAMETER1 params[12]{};
            params[0].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
            params[0].Descriptor.ShaderRegister = 0;
            params[0].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;
            for (u32 i = 0; i < 6; ++i)
            {
                params[1 + i].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                params[1 + i].DescriptorTable.NumDescriptorRanges = 1;
                params[1 + i].DescriptorTable.pDescriptorRanges   = &srvRanges[i];
                params[1 + i].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;
            }
            for (u32 i = 0; i < 3; ++i)
            {
                params[7 + i].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                params[7 + i].DescriptorTable.NumDescriptorRanges = 1;
                params[7 + i].DescriptorTable.pDescriptorRanges   = &uavRanges[i];
                params[7 + i].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;
            }
            params[10].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_SRV;
            params[10].Descriptor.ShaderRegister = 6;
            params[10].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;
            params[11].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[11].DescriptorTable.NumDescriptorRanges = 1;
            params[11].DescriptorTable.pDescriptorRanges   = &srvRanges[6];
            params[11].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;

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

        // 7b. SVGF Temporal + Normal/Depth Bilateral A-Trous Spatial Denoiser Root Signature (b0 + t0..t4 + u0 + s0)
        {
            D3D12_DESCRIPTOR_RANGE1 srvRanges[5]{};
            for (u32 i = 0; i < 5; ++i)
            {
                srvRanges[i].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
                srvRanges[i].NumDescriptors     = 1;
                srvRanges[i].BaseShaderRegister = i;
                srvRanges[i].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            }
            D3D12_DESCRIPTOR_RANGE1 uav0{}; uav0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; uav0.NumDescriptors = 1; uav0.BaseShaderRegister = 0; uav0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_ROOT_PARAMETER1 params[7]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            for (u32 i = 0; i < 5; ++i)
            {
                params[1 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                params[1 + i].DescriptorTable = { 1, &srvRanges[i] };
                params[1 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            }
            params[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[6].DescriptorTable = { 1, &uav0 }; params[6].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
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

        // 7c2. Virtual Shadow Map request compute RS (b0 CBV + u0 pageOut + u1 counter)
        {
            D3D12_DESCRIPTOR_RANGE1 u0{}; u0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u0.NumDescriptors = 1; u0.BaseShaderRegister = 0; u0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_DESCRIPTOR_RANGE1 u1{}; u1.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u1.NumDescriptors = 1; u1.BaseShaderRegister = 1; u1.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_ROOT_PARAMETER1 params[3]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[1].DescriptorTable = { 1, &u0 }; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[2].DescriptorTable = { 1, &u1 }; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_vsmReqRS = rhi::createRootSignature(m_device.device(), desc, L"RS_VsmRequest");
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

        // 7d2. Deferred PBR Lighting RS (+ SkyViewLut t17 + Bounce t18 + Froxel/Cluster/DDGI t19..t23 + SSGI t24 + TerrainHeight t25 + AerialLut t26 + b4)
        {
            D3D12_DESCRIPTOR_RANGE1 srvR[25]{};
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
            srvR[12].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            srvR[12].NumDescriptors     = 1;
            srvR[12].BaseShaderRegister = 14; // gCloudShadowMap : t14
            srvR[12].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            srvR[13].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            srvR[13].NumDescriptors     = 1;
            srvR[13].BaseShaderRegister = 15; // gVsmAtlas : t15
            srvR[13].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            srvR[14].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            srvR[14].NumDescriptors     = 1;
            srvR[14].BaseShaderRegister = 17; // gSkyViewLut : t17
            srvR[14].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            srvR[15].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            srvR[15].NumDescriptors     = 1;
            srvR[15].BaseShaderRegister = 18; // gRtBounceTex : t18
            srvR[15].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            srvR[16].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            srvR[16].NumDescriptors     = 1;
            srvR[16].BaseShaderRegister = 19; // gFroxelFog : t19
            srvR[16].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            srvR[17].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            srvR[17].NumDescriptors     = 1;
            srvR[17].BaseShaderRegister = 22; // gDdgiIrradiance : t22
            srvR[17].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            srvR[18].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            srvR[18].NumDescriptors     = 1;
            srvR[18].BaseShaderRegister = 23; // gDdgiDepth : t23
            srvR[18].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            srvR[19].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            srvR[19].NumDescriptors     = 1;
            srvR[19].BaseShaderRegister = 24; // gSsgiTex : t24
            srvR[19].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            srvR[20].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            srvR[20].NumDescriptors     = 1;
            srvR[20].BaseShaderRegister = 25; // gTerrainHeightMap : t25
            srvR[20].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            srvR[21].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            srvR[21].NumDescriptors     = 1;
            srvR[21].BaseShaderRegister = 26; // gAerialPerspectiveLut : t26
            srvR[21].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            srvR[22].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            srvR[22].NumDescriptors     = 1;
            srvR[22].BaseShaderRegister = 28; // gDdgiFarIrradiance : t28
            srvR[22].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            srvR[23].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            srvR[23].NumDescriptors     = 1;
            srvR[23].BaseShaderRegister = 29; // gDdgiFarDepth : t29
            srvR[23].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            srvR[24].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            srvR[24].NumDescriptors     = 1;
            srvR[24].BaseShaderRegister = 31; // gLocalReflProbeAtlas : t31
            srvR[24].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;

            D3D12_ROOT_PARAMETER1 params[36]{};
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
            params[16].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[16].DescriptorTable = { 1, &srvR[12] }; params[16].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[17].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[17].DescriptorTable = { 1, &srvR[13] }; params[17].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[18].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[18].Descriptor.ShaderRegister = 16; params[18].Descriptor.RegisterSpace = 0; params[18].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[19].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[19].Descriptor.ShaderRegister = 3; params[19].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[20].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[20].DescriptorTable = { 1, &srvR[14] }; params[20].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[21].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[21].DescriptorTable = { 1, &srvR[15] }; params[21].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[22].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[22].DescriptorTable = { 1, &srvR[16] }; params[22].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[23].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[23].Descriptor.ShaderRegister = 20; params[23].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[24].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[24].Descriptor.ShaderRegister = 21; params[24].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[25].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[25].DescriptorTable = { 1, &srvR[17] }; params[25].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[26].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[26].DescriptorTable = { 1, &srvR[18] }; params[26].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[27].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[27].Descriptor.ShaderRegister = 4; params[27].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[28].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[28].DescriptorTable = { 1, &srvR[19] }; params[28].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[29].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[29].DescriptorTable = { 1, &srvR[20] }; params[29].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[30].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[30].DescriptorTable = { 1, &srvR[21] }; params[30].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[31].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[31].Descriptor.ShaderRegister = 27; params[31].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[32].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[32].DescriptorTable = { 1, &srvR[22] }; params[32].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[33].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[33].DescriptorTable = { 1, &srvR[23] }; params[33].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[34].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[34].Descriptor.ShaderRegister = 30; params[34].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[35].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[35].DescriptorTable = { 1, &srvR[24] }; params[35].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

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

        // 7e. GPU Instanced Interactive Grass RS (b0 + t0 blades root SRV + t1 shadowMap + t2 windField + t3 cloudShadow + t4 froxel + t5 visibleIdx root SRV + t6 lights root SRV + s0 + s1)
        {
            D3D12_DESCRIPTOR_RANGE1 shRange{};  shRange.RangeType  = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; shRange.NumDescriptors  = 1; shRange.BaseShaderRegister  = 1; shRange.Flags  = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 wndRange{}; wndRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; wndRange.NumDescriptors = 1; wndRange.BaseShaderRegister = 2; wndRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 cldRange{}; cldRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; cldRange.NumDescriptors = 1; cldRange.BaseShaderRegister = 3; cldRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 frxRange{}; frxRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; frxRange.NumDescriptors = 1; frxRange.BaseShaderRegister = 4; frxRange.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;

            D3D12_ROOT_PARAMETER1 params[8]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[1].Descriptor.ShaderRegister = 0; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[2].DescriptorTable = { 1, &shRange };  params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[3].DescriptorTable = { 1, &wndRange }; params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
            params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[4].DescriptorTable = { 1, &cldRange }; params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[5].DescriptorTable = { 1, &frxRange }; params[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[6].Descriptor.ShaderRegister = 5; params[6].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
            params[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[7].Descriptor.ShaderRegister = 6; params[7].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

            D3D12_STATIC_SAMPLER_DESC samplers[2] = {
                makeStaticSampler(0, D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_BORDER,
                                  D3D12_SHADER_VISIBILITY_PIXEL, 1, D3D12_COMPARISON_FUNC_LESS_EQUAL),
                makeStaticSampler(1, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL)
            };
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, _countof(samplers), samplers, D3D12_ROOT_SIGNATURE_FLAG_NONE };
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

        // 7g. TAA Resolve + Motion Blur RS (b0 + t0 cur + t1 hist + t2 depth + t3 velocity + u0 out + s0)
        {
            D3D12_DESCRIPTOR_RANGE1 s0{}; s0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; s0.NumDescriptors = 1; s0.BaseShaderRegister = 0; s0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 s1{}; s1.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; s1.NumDescriptors = 1; s1.BaseShaderRegister = 1; s1.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 s2{}; s2.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; s2.NumDescriptors = 1; s2.BaseShaderRegister = 2; s2.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 s3{}; s3.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; s3.NumDescriptors = 1; s3.BaseShaderRegister = 3; s3.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 u0{}; u0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u0.NumDescriptors = 1; u0.BaseShaderRegister = 0; u0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_ROOT_PARAMETER1 params[6]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[1].DescriptorTable = { 1, &s0 }; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[2].DescriptorTable = { 1, &s1 }; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[3].DescriptorTable = { 1, &s2 }; params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[4].DescriptorTable = { 1, &s3 }; params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[5].DescriptorTable = { 1, &u0 }; params[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_STATIC_SAMPLER_DESC sampler = makeStaticSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL);
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_taaRS = rhi::createRootSignature(m_device.device(), desc, L"RS_TAAResolve");
        }

        // 8. Compute GTAO + Coupled Multi-Bounce SSGI Root Signature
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

            D3D12_DESCRIPTOR_RANGE1 gbufNormRange{};
            gbufNormRange.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            gbufNormRange.NumDescriptors     = 1;
            gbufNormRange.BaseShaderRegister = 2;
            gbufNormRange.Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;

            D3D12_DESCRIPTOR_RANGE1 prevHdrRange{};
            prevHdrRange.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            prevHdrRange.NumDescriptors     = 1;
            prevHdrRange.BaseShaderRegister = 3;
            prevHdrRange.Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;

            D3D12_DESCRIPTOR_RANGE1 ssgiInRange{};
            ssgiInRange.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            ssgiInRange.NumDescriptors     = 1;
            ssgiInRange.BaseShaderRegister = 4;
            ssgiInRange.Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;

            D3D12_DESCRIPTOR_RANGE1 uavRange{};
            uavRange.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
            uavRange.NumDescriptors     = 1;
            uavRange.BaseShaderRegister = 0;
            uavRange.Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;

            D3D12_DESCRIPTOR_RANGE1 ssgiUavRange{};
            ssgiUavRange.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
            ssgiUavRange.NumDescriptors     = 1;
            ssgiUavRange.BaseShaderRegister = 1;
            ssgiUavRange.Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;

            D3D12_ROOT_PARAMETER1 params[8]{};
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

            params[4].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[4].DescriptorTable.NumDescriptorRanges = 1;
            params[4].DescriptorTable.pDescriptorRanges   = &gbufNormRange;
            params[4].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;

            params[5].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[5].DescriptorTable.NumDescriptorRanges = 1;
            params[5].DescriptorTable.pDescriptorRanges   = &prevHdrRange;
            params[5].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;

            params[6].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[6].DescriptorTable.NumDescriptorRanges = 1;
            params[6].DescriptorTable.pDescriptorRanges   = &ssgiInRange;
            params[6].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;

            params[7].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[7].DescriptorTable.NumDescriptorRanges = 1;
            params[7].DescriptorTable.pDescriptorRanges   = &ssgiUavRange;
            params[7].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;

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

        // 9. Compute Bloom Pyramid Root Signature (b0 constants + t0 gSrcTex + t1 gAddTex + u0 gDstTex + s0 LinearClamp)
        {
            D3D12_DESCRIPTOR_RANGE1 srv0Range{};
            srv0Range.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            srv0Range.NumDescriptors     = 1;
            srv0Range.BaseShaderRegister = 0;
            srv0Range.Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;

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
            params[0].ParameterType            = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
            params[0].Constants.ShaderRegister = 0;
            params[0].Constants.Num32BitValues = 8;
            params[0].ShaderVisibility         = D3D12_SHADER_VISIBILITY_ALL;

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
            m_bloomRS = rhi::createRootSignature(m_device.device(), desc, L"RS_ComputeBloom");
        }

        // 11. Screen-Space Reflections Root Signature (b0 CBV + t0..t6 SRV + s0..s1 samplers)
        {
            D3D12_DESCRIPTOR_RANGE1 srvRanges[7]{};
            for (u32 i = 0; i < 7; ++i)
            {
                srvRanges[i].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
                srvRanges[i].NumDescriptors     = 1;
                srvRanges[i].BaseShaderRegister = i;
                srvRanges[i].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            }

            D3D12_ROOT_PARAMETER1 params[8]{};
            params[0].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
            params[0].Descriptor.ShaderRegister = 0;
            params[0].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;

            for (u32 i = 0; i < 7; ++i)
            {
                params[i + 1].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                params[i + 1].DescriptorTable.NumDescriptorRanges = 1;
                params[i + 1].DescriptorTable.pDescriptorRanges   = &srvRanges[i];
                params[i + 1].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_ALL;
            }

            D3D12_STATIC_SAMPLER_DESC samplers[2]{};
            samplers[0] = makeStaticSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL);
            samplers[1] = makeStaticSampler(1, D3D12_FILTER_MIN_MAG_MIP_POINT,    D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL);

            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{};
            desc.Version                    = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1.NumParameters     = _countof(params);
            desc.Desc_1_1.pParameters       = params;
            desc.Desc_1_1.NumStaticSamplers = _countof(samplers);
            desc.Desc_1_1.pStaticSamplers   = samplers;
            m_ssrRS = rhi::createRootSignature(m_device.device(), desc, L"RS_ComputeSSR");
        }

        // 10. Post-Processing Root Signature (b0 CBV + t0..t7 SRV tables + t8 gAutoExposure root SRV + t9..t11 SRVs)
        {
            D3D12_DESCRIPTOR_RANGE1 ranges[11]{};
            for (u32 i = 0; i < 8; ++i)
            {
                ranges[i].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
                ranges[i].NumDescriptors     = 1;
                ranges[i].BaseShaderRegister = i;
                ranges[i].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            }
            ranges[8].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            ranges[8].NumDescriptors     = 1;
            ranges[8].BaseShaderRegister = 9; // t9 gColorLut3D
            ranges[8].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            ranges[9].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            ranges[9].NumDescriptors     = 1;
            ranges[9].BaseShaderRegister = 10; // t10 gCloudTex
            ranges[9].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            ranges[10].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            ranges[10].NumDescriptors     = 1;
            ranges[10].BaseShaderRegister = 11; // t11 gColorLut3DTarget
            ranges[10].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;

            D3D12_ROOT_PARAMETER1 params[13]{};
            params[0].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_CBV;
            params[0].Descriptor.ShaderRegister = 0;
            params[0].ShaderVisibility          = D3D12_SHADER_VISIBILITY_PIXEL;

            for (u32 i = 0; i < 8; ++i)
            {
                params[i + 1].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                params[i + 1].DescriptorTable.NumDescriptorRanges = 1;
                params[i + 1].DescriptorTable.pDescriptorRanges   = &ranges[i];
                params[i + 1].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_PIXEL;
            }
            params[9].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_SRV;
            params[9].Descriptor.ShaderRegister = 8; // gAutoExposure : t8
            params[9].ShaderVisibility          = D3D12_SHADER_VISIBILITY_PIXEL;
            params[10].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[10].DescriptorTable.NumDescriptorRanges = 1;
            params[10].DescriptorTable.pDescriptorRanges   = &ranges[8]; // t9 gColorLut3D
            params[10].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_PIXEL;
            params[11].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[11].DescriptorTable.NumDescriptorRanges = 1;
            params[11].DescriptorTable.pDescriptorRanges   = &ranges[9]; // t10 gCloudTex
            params[11].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_PIXEL;
            params[12].ParameterType                       = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
            params[12].DescriptorTable.NumDescriptorRanges = 1;
            params[12].DescriptorTable.pDescriptorRanges   = &ranges[10]; // t11 gColorLut3DTarget
            params[12].ShaderVisibility                    = D3D12_SHADER_VISIBILITY_PIXEL;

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

        // 12. GPU Strand Hair Simulation Compute RS (b0 CBV + u0 Root UAV + t0 gWindField table + s0 linearClamp)
        {
            D3D12_DESCRIPTOR_RANGE1 wR{}; wR.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; wR.NumDescriptors = 1; wR.BaseShaderRegister = 0; wR.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_ROOT_PARAMETER1 params[3]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[1].Descriptor.ShaderRegister = 0; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[2].DescriptorTable = { 1, &wR }; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_STATIC_SAMPLER_DESC sampler = makeStaticSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL);
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_hairSimRS = rhi::createRootSignature(m_device.device(), desc, L"RS_HairSim");
        }

        // 13. GPU Strand Hair Marschner Render RS (b0 FrameCB + b2 HairRenderCB + t0 Particles Root SRV + t1 Lights Root SRV + t2 CSM ShadowAtlas)
        {
            D3D12_DESCRIPTOR_RANGE1 shR{};
            shR.RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
            shR.NumDescriptors     = 1;
            shR.BaseShaderRegister = 2;
            shR.Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;

            D3D12_ROOT_PARAMETER1 params[5]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[1].Descriptor.ShaderRegister = 2; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[2].Descriptor.ShaderRegister = 0; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;
            params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[3].Descriptor.ShaderRegister = 1; params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[4].DescriptorTable = { 1, &shR }; params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

            D3D12_STATIC_SAMPLER_DESC samplers[2] = {
                makeStaticSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_PIXEL),
                makeStaticSampler(1, D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_BORDER,
                                  D3D12_SHADER_VISIBILITY_PIXEL, 1, D3D12_COMPARISON_FUNC_LESS_EQUAL)
            };
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, _countof(samplers), samplers, D3D12_ROOT_SIGNATURE_FLAG_NONE };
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

        // 18. Hi-Z Max-Depth Pyramid Compute RS (b0 4x32-bit uint dims + t0 srcDepth table + u0 dstMip table)
        {
            D3D12_DESCRIPTOR_RANGE1 r0{}; r0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r0.NumDescriptors = 1; r0.BaseShaderRegister = 0; r0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 u0{}; u0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u0.NumDescriptors = 1; u0.BaseShaderRegister = 0; u0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_ROOT_PARAMETER1 params[3]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; params[0].Constants = { 0, 0, 4 }; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[1].DescriptorTable = { 1, &r0 }; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[2].DescriptorTable = { 1, &u0 }; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_hizRS = rhi::createRootSignature(m_device.device(), desc, L"RS_HiZPyramid");
        }

        // 19. GPU-Driven Frustum + 2-Pass Hi-Z Culling & ExecuteIndirect Writer RS (b0 CBV + t0 gBatches Root SRV + t1..t5 HiZ + u0 gOutArgs + u1 gCullCounters + u2 gOccludedFlags)
        {
            D3D12_DESCRIPTOR_RANGE1 hizR[5]{};
            for (u32 i = 0; i < 5; ++i)
            {
                hizR[i].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
                hizR[i].NumDescriptors     = 1;
                hizR[i].BaseShaderRegister = 1 + i;
                hizR[i].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            }
            D3D12_ROOT_PARAMETER1 params[10]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[1].Descriptor.ShaderRegister = 0; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            for (u32 i = 0; i < 5; ++i)
            {
                params[2 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                params[2 + i].DescriptorTable = { 1, &hizR[i] };
                params[2 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            }
            params[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[7].Descriptor.ShaderRegister = 0; params[7].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[8].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[8].Descriptor.ShaderRegister = 1; params[8].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[9].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[9].Descriptor.ShaderRegister = 2; params[9].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_gpuCullRS = rhi::createRootSignature(m_device.device(), desc, L"RS_GpuCullIndirect");
        }

        // 20a. 3D Cloud Noise Volume Generator Compute RS (u0 RWTexture3D<float4>)
        {
            D3D12_DESCRIPTOR_RANGE1 u0{}; u0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u0.NumDescriptors = 1; u0.BaseShaderRegister = 0; u0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_ROOT_PARAMETER1 param{};
            param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; param.DescriptorTable = { 1, &u0 }; param.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { 1, &param, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_cloudNoiseRS = rhi::createRootSignature(m_device.device(), desc, L"RS_CloudNoiseGen");
        }

        // 20. Dimensional Volumetric Clouds + Live Cloud Shadow Map RS
        // (b0 CBV + t0..t5 SRVs incl. t5 gSceneDepth + u0 gOutClouds + u1 gOutShadow + s0/s1)
        {
            D3D12_DESCRIPTOR_RANGE1 r[6]{};
            for (u32 i = 0; i < 6; ++i)
            {
                r[i].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
                r[i].NumDescriptors     = 1;
                r[i].BaseShaderRegister = i;
                r[i].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            }
            D3D12_DESCRIPTOR_RANGE1 u0{}; u0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u0.NumDescriptors = 1; u0.BaseShaderRegister = 0; u0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_DESCRIPTOR_RANGE1 u1{}; u1.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u1.NumDescriptors = 1; u1.BaseShaderRegister = 1; u1.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_ROOT_PARAMETER1 params[9]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            for (u32 i = 0; i < 6; ++i)
            {
                params[1 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                params[1 + i].DescriptorTable = { 1, &r[i] };
                params[1 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            }
            params[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[7].DescriptorTable = { 1, &u0 }; params[7].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[8].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[8].DescriptorTable = { 1, &u1 }; params[8].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_STATIC_SAMPLER_DESC samplers[2] = {
                makeStaticSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL),
                makeStaticSampler(1, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_WRAP,  D3D12_SHADER_VISIBILITY_ALL)
            };
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, _countof(samplers), samplers, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_cloudRS = rhi::createRootSignature(m_device.device(), desc, L"RS_VolumetricClouds");
        }

        // 21. Coherent Advected Wind Field Compute RS (b0 CBV + u0 gWindOut table)
        {
            D3D12_DESCRIPTOR_RANGE1 u0{}; u0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u0.NumDescriptors = 1; u0.BaseShaderRegister = 0; u0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_ROOT_PARAMETER1 params[2]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[1].DescriptorTable = { 1, &u0 }; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_windFieldRS = rhi::createRootSignature(m_device.device(), desc, L"RS_WindField");
        }

        // 21b. GPU Spectral/FFT Ocean & 2D Water Ripple Simulation Compute RS (b0 + t0..t3 + u0..u4 + s0)
        {
            D3D12_DESCRIPTOR_RANGE1 r0{}; r0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r0.NumDescriptors = 1; r0.BaseShaderRegister = 0; r0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 r1{}; r1.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r1.NumDescriptors = 1; r1.BaseShaderRegister = 1; r1.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 r2{}; r2.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r2.NumDescriptors = 1; r2.BaseShaderRegister = 2; r2.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 r3{}; r3.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r3.NumDescriptors = 1; r3.BaseShaderRegister = 3; r3.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 u0{}; u0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u0.NumDescriptors = 1; u0.BaseShaderRegister = 0; u0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_DESCRIPTOR_RANGE1 u1{}; u1.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u1.NumDescriptors = 1; u1.BaseShaderRegister = 1; u1.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_DESCRIPTOR_RANGE1 u2{}; u2.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u2.NumDescriptors = 1; u2.BaseShaderRegister = 2; u2.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_DESCRIPTOR_RANGE1 u3{}; u3.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u3.NumDescriptors = 1; u3.BaseShaderRegister = 3; u3.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_DESCRIPTOR_RANGE1 u4{}; u4.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u4.NumDescriptors = 1; u4.BaseShaderRegister = 4; u4.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_ROOT_PARAMETER1 params[10]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[1].DescriptorTable = { 1, &r0 }; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[2].DescriptorTable = { 1, &u0 }; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[3].DescriptorTable = { 1, &u1 }; params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[4].DescriptorTable = { 1, &u2 }; params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[5].DescriptorTable = { 1, &r1 }; params[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[6].DescriptorTable = { 1, &r2 }; params[6].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[7].DescriptorTable = { 1, &r3 }; params[7].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[8].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[8].DescriptorTable = { 1, &u3 }; params[8].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[9].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[9].DescriptorTable = { 1, &u4 }; params[9].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_STATIC_SAMPLER_DESC sampler = makeStaticSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL);
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_oceanSimRS = rhi::createRootSignature(m_device.device(), desc, L"RS_OceanSim");
        }

        // 22. Spectral Ocean Water RS (b0..b2 + t0..t9 + s0 clamp + s1 wrap)
        {
            D3D12_DESCRIPTOR_RANGE1 r0{}; r0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r0.NumDescriptors = 1; r0.BaseShaderRegister = 0; r0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 r1{}; r1.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r1.NumDescriptors = 1; r1.BaseShaderRegister = 1; r1.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 r2{}; r2.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r2.NumDescriptors = 1; r2.BaseShaderRegister = 2; r2.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 r4{}; r4.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r4.NumDescriptors = 1; r4.BaseShaderRegister = 4; r4.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 r5{}; r5.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r5.NumDescriptors = 1; r5.BaseShaderRegister = 5; r5.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 r6{}; r6.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r6.NumDescriptors = 1; r6.BaseShaderRegister = 6; r6.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 r7{}; r7.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r7.NumDescriptors = 1; r7.BaseShaderRegister = 7; r7.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 r8{}; r8.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r8.NumDescriptors = 1; r8.BaseShaderRegister = 8; r8.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 r9{}; r9.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r9.NumDescriptors = 1; r9.BaseShaderRegister = 9; r9.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_ROOT_PARAMETER1 params[13]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[1].Descriptor.ShaderRegister = 1; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[2].Descriptor.ShaderRegister = 2; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[3].DescriptorTable = { 1, &r0 }; params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[4].DescriptorTable = { 1, &r1 }; params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[5].DescriptorTable = { 1, &r2 }; params[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[6].Descriptor.ShaderRegister = 3; params[6].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[7].DescriptorTable = { 1, &r4 }; params[7].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[8].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[8].DescriptorTable = { 1, &r5 }; params[8].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[9].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[9].DescriptorTable = { 1, &r6 }; params[9].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[10].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[10].DescriptorTable = { 1, &r7 }; params[10].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[11].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[11].DescriptorTable = { 1, &r8 }; params[11].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[12].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[12].DescriptorTable = { 1, &r9 }; params[12].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_STATIC_SAMPLER_DESC samplers[2] = {
                makeStaticSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL),
                makeStaticSampler(1, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_WRAP,  D3D12_SHADER_VISIBILITY_ALL)
            };
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, _countof(samplers), samplers, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT };
            m_oceanRS = rhi::createRootSignature(m_device.device(), desc, L"RS_OceanWater");
        }

        // 23. Hardware Mesh-Shader G-Buffer RS (b0..b2 + t0..t4 root SRVs + t5..t9 HiZ + t10 Snow + t11 Wind + bindless + u0 root UAV + s0..s1)
        {
            D3D12_DESCRIPTOR_RANGE1 hizR[5]{};
            for (u32 i = 0; i < 5; ++i)
            {
                hizR[i].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
                hizR[i].NumDescriptors     = 1;
                hizR[i].BaseShaderRegister = 5 + i;
                hizR[i].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            }
            D3D12_DESCRIPTOR_RANGE1 snowR{}; snowR.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; snowR.NumDescriptors = 1; snowR.BaseShaderRegister = 10; snowR.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 windR{}; windR.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; windR.NumDescriptors = 1; windR.BaseShaderRegister = 11; windR.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 bindR{}; bindR.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; bindR.NumDescriptors = rhi::D3D12Device::kBindlessTextureCapacity; bindR.BaseShaderRegister = 0; bindR.RegisterSpace = 1; bindR.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE;

            D3D12_ROOT_PARAMETER1 params[18]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[1].Descriptor.ShaderRegister = 1; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[2].Descriptor.ShaderRegister = 2; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            for (u32 i = 0; i < 5; ++i)
            {
                params[3 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
                params[3 + i].Descriptor.ShaderRegister = i; // t0..t4
                params[3 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            }
            for (u32 i = 0; i < 5; ++i)
            {
                params[8 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                params[8 + i].DescriptorTable = { 1, &hizR[i] };
                params[8 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_AMPLIFICATION;
            }
            params[13].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[13].DescriptorTable = { 1, &snowR }; params[13].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[14].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[14].DescriptorTable = { 1, &windR }; params[14].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[15].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[15].DescriptorTable = { 1, &bindR }; params[15].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[16].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[16].Descriptor.ShaderRegister = 0; params[16].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[17].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[17].Descriptor.ShaderRegister = 12; params[17].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

            D3D12_STATIC_SAMPLER_DESC samplers[2] = {
                makeStaticSampler(0, D3D12_FILTER_ANISOTROPIC, D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_SHADER_VISIBILITY_PIXEL, 16),
                makeStaticSampler(1, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL)
            };
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, _countof(samplers), samplers, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_meshletGBufRS = rhi::createRootSignature(m_device.device(), desc, L"RS_MeshletGBuffer");
        }

        // 24. Physical Sky Atmosphere LUT Compute RS (b0 + t0 + u0 + u1 AerialLut3D + s0)
        {
            D3D12_DESCRIPTOR_RANGE1 s0{}; s0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; s0.NumDescriptors = 1; s0.BaseShaderRegister = 0; s0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 u0{}; u0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u0.NumDescriptors = 1; u0.BaseShaderRegister = 0; u0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_DESCRIPTOR_RANGE1 u1{}; u1.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u1.NumDescriptors = 1; u1.BaseShaderRegister = 1; u1.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_ROOT_PARAMETER1 params[4]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[1].DescriptorTable = { 1, &s0 }; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[2].DescriptorTable = { 1, &u0 }; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[3].DescriptorTable = { 1, &u1 }; params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_STATIC_SAMPLER_DESC sampler = makeStaticSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL);
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_atmoLutRS = rhi::createRootSignature(m_device.device(), desc, L"RS_SkyAtmosphereLUT");
        }

        // 24b. Hardware VRS Tier 2 Rate Image Generator RS (b0 + t0..t2 + u0)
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
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_vrsGenRS = rhi::createRootSignature(m_device.device(), desc, L"RS_VrsGenerate");
        }

        // 25. Froxel 3D Volumetric Fog RS (b0 + t0 shadow + t1 cloud + t2 lights root SRV + t3..t4 froxels + t5 localShadowAtlas + t6 localShadowTiles root SRV + u0 out + s0 + s1)
        {
            D3D12_DESCRIPTOR_RANGE1 r0{}; r0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r0.NumDescriptors = 1; r0.BaseShaderRegister = 0; r0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 r1{}; r1.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r1.NumDescriptors = 1; r1.BaseShaderRegister = 1; r1.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 r3{}; r3.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r3.NumDescriptors = 1; r3.BaseShaderRegister = 3; r3.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 r4{}; r4.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r4.NumDescriptors = 1; r4.BaseShaderRegister = 4; r4.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 r5{}; r5.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r5.NumDescriptors = 1; r5.BaseShaderRegister = 5; r5.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 u0{}; u0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u0.NumDescriptors = 1; u0.BaseShaderRegister = 0; u0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_ROOT_PARAMETER1 params[9]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[1].DescriptorTable = { 1, &r0 }; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[2].DescriptorTable = { 1, &r1 }; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[3].Descriptor.ShaderRegister = 2; params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[4].DescriptorTable = { 1, &r3 }; params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[5].DescriptorTable = { 1, &r4 }; params[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[6].DescriptorTable = { 1, &u0 }; params[6].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[7].DescriptorTable = { 1, &r5 }; params[7].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[8].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[8].Descriptor.ShaderRegister = 6; params[8].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_STATIC_SAMPLER_DESC samplers[2] = {
                makeStaticSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL),
                makeStaticSampler(1, D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_BORDER,
                                  D3D12_SHADER_VISIBILITY_ALL, 1, D3D12_COMPARISON_FUNC_LESS_EQUAL)
            };
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, _countof(samplers), samplers, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_froxelRS = rhi::createRootSignature(m_device.device(), desc, L"RS_FroxelVolumetricFog");
        }

        // 27. Tile-Based Per-Object + Camera Motion Blur RS (b0 CBV + t0..t3 SRVs + u0..u1 UAVs + s0)
        {
            D3D12_DESCRIPTOR_RANGE1 r[4]{};
            for (u32 i = 0; i < 4; ++i)
            {
                r[i].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
                r[i].NumDescriptors     = 1;
                r[i].BaseShaderRegister = i;
                r[i].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            }
            D3D12_DESCRIPTOR_RANGE1 u0{}; u0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u0.NumDescriptors = 1; u0.BaseShaderRegister = 0; u0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_DESCRIPTOR_RANGE1 u1{}; u1.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u1.NumDescriptors = 1; u1.BaseShaderRegister = 1; u1.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_ROOT_PARAMETER1 params[7]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            for (u32 i = 0; i < 4; ++i)
            {
                params[1 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                params[1 + i].DescriptorTable = { 1, &r[i] };
                params[1 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            }
            params[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[5].DescriptorTable = { 1, &u0 }; params[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[6].DescriptorTable = { 1, &u1 }; params[6].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_STATIC_SAMPLER_DESC sampler = makeStaticSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL);
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_motionBlurRS = rhi::createRootSignature(m_device.device(), desc, L"RS_MotionBlur");
        }

        // 28. GPU Procedural World Scatter Compute RS (b0 CBV + t0 TerrainHeightMap table + u0 Instances root UAV + u1 Args root UAV + s0)
        {
            D3D12_DESCRIPTOR_RANGE1 r0{}; r0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r0.NumDescriptors = 1; r0.BaseShaderRegister = 0; r0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_ROOT_PARAMETER1 params[4]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[1].DescriptorTable = { 1, &r0 }; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[2].Descriptor.ShaderRegister = 0; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[3].Descriptor.ShaderRegister = 1; params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_STATIC_SAMPLER_DESC sampler = makeStaticSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL);
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_worldScatterRS = rhi::createRootSignature(m_device.device(), desc, L"RS_WorldScatter");
        }

        // 26. 3D Clustered Light Grid Culling RS (b0 + t0 root SRV + u0 root UAV + u1 root UAV)
        {
            D3D12_ROOT_PARAMETER1 params[4]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[1].Descriptor.ShaderRegister = 0; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[2].Descriptor.ShaderRegister = 0; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[3].Descriptor.ShaderRegister = 1; params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_clusterCullRS = rhi::createRootSignature(m_device.device(), desc, L"RS_ClusteredLightCull");
        }

        // 27. Hardware DXR 1.1 DDGI Probe Trace RS (b0 + t0 TLAS + t1 SkyView + t2 prevIrr + t3 prevDepth + u0 outRay + t5 gRtMaterials + t6 gLights + t7 gProbeOffsetsIn + s0)
        {
            D3D12_DESCRIPTOR_RANGE1 r0{}; r0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r0.NumDescriptors = 1; r0.BaseShaderRegister = 0; r0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 r1{}; r1.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r1.NumDescriptors = 1; r1.BaseShaderRegister = 1; r1.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 r2{}; r2.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r2.NumDescriptors = 1; r2.BaseShaderRegister = 2; r2.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 r3{}; r3.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r3.NumDescriptors = 1; r3.BaseShaderRegister = 3; r3.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 u0{}; u0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u0.NumDescriptors = 1; u0.BaseShaderRegister = 0; u0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_ROOT_PARAMETER1 params[9]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[1].DescriptorTable = { 1, &r0 }; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[2].DescriptorTable = { 1, &r1 }; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[3].DescriptorTable = { 1, &r2 }; params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[4].DescriptorTable = { 1, &r3 }; params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[5].DescriptorTable = { 1, &u0 }; params[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[6].Descriptor.ShaderRegister = 5; params[6].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[7].Descriptor.ShaderRegister = 6; params[7].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[8].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[8].Descriptor.ShaderRegister = 7; params[8].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_STATIC_SAMPLER_DESC sampler = makeStaticSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL);
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_ddgiTraceRS = rhi::createRootSignature(m_device.device(), desc, L"RS_DdgiTrace");
        }

        // 28. DDGI Probe Octahedral Atlas Integration & Relocation RS (b0 + t2 prevIrr + t3 prevDepth + t4 rayData + u1 outIrr + u2 outDepth + u3 probeOffsetsOut)
        {
            D3D12_DESCRIPTOR_RANGE1 r2{}; r2.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r2.NumDescriptors = 1; r2.BaseShaderRegister = 2; r2.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 r3{}; r3.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r3.NumDescriptors = 1; r3.BaseShaderRegister = 3; r3.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 r4{}; r4.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r4.NumDescriptors = 1; r4.BaseShaderRegister = 4; r4.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 u1{}; u1.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u1.NumDescriptors = 1; u1.BaseShaderRegister = 1; u1.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_DESCRIPTOR_RANGE1 u2{}; u2.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u2.NumDescriptors = 1; u2.BaseShaderRegister = 2; u2.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_ROOT_PARAMETER1 params[7]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[1].DescriptorTable = { 1, &r2 }; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[2].DescriptorTable = { 1, &r3 }; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[3].DescriptorTable = { 1, &r4 }; params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[4].DescriptorTable = { 1, &u1 }; params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[5].DescriptorTable = { 1, &u2 }; params[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[6].Descriptor.ShaderRegister = 3; params[6].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_ddgiUpdateRS = rhi::createRootSignature(m_device.device(), desc, L"RS_DdgiUpdate");
        }

        // 29. GPU-Driven Indirect Procedural Foliage Culling RS (b0 + t0 blades root SRV + t1..t5 HiZ tables + u0 visible root UAV + u1 args root UAV + s0)
        {
            D3D12_DESCRIPTOR_RANGE1 hizR[5]{};
            for (u32 i = 0; i < 5; ++i)
            {
                hizR[i].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
                hizR[i].NumDescriptors     = 1;
                hizR[i].BaseShaderRegister = 1 + i;
                hizR[i].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            }
            D3D12_ROOT_PARAMETER1 params[9]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[1].Descriptor.ShaderRegister = 0; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            for (u32 i = 0; i < 5; ++i)
            {
                params[2 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                params[2 + i].DescriptorTable = { 1, &hizR[i] };
                params[2 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            }
            params[7].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[7].Descriptor.ShaderRegister = 0; params[7].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[8].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[8].Descriptor.ShaderRegister = 1; params[8].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_STATIC_SAMPLER_DESC sampler = makeStaticSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL);
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_grassCullRS = rhi::createRootSignature(m_device.device(), desc, L"RS_GrassCullIndirect");
        }

        // 30. GPU Compute Particle Simulation RS (b0 + t0 depth + t1 windField + u0 particles + u1 instances + s0)
        {
            D3D12_DESCRIPTOR_RANGE1 r0{}; r0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r0.NumDescriptors = 1; r0.BaseShaderRegister = 0; r0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 r1{}; r1.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r1.NumDescriptors = 1; r1.BaseShaderRegister = 1; r1.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_ROOT_PARAMETER1 params[5]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[1].DescriptorTable = { 1, &r0 }; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[2].DescriptorTable = { 1, &r1 }; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[3].Descriptor.ShaderRegister = 0; params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[4].Descriptor.ShaderRegister = 1; params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_STATIC_SAMPLER_DESC sampler = makeStaticSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL);
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_particleSimRS = rhi::createRootSignature(m_device.device(), desc, L"RS_ParticleSim");
        }

        // 31. Weighted Blended OIT Composite RS (t0 accum + t1 reveal + s0)
        {
            D3D12_DESCRIPTOR_RANGE1 r0{}; r0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r0.NumDescriptors = 1; r0.BaseShaderRegister = 0; r0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 r1{}; r1.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; r1.NumDescriptors = 1; r1.BaseShaderRegister = 1; r1.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_ROOT_PARAMETER1 params[2]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[0].DescriptorTable = { 1, &r0 }; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[1].DescriptorTable = { 1, &r1 }; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            D3D12_STATIC_SAMPLER_DESC sampler = makeStaticSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_PIXEL);
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_oitCompositeRS = rhi::createRootSignature(m_device.device(), desc, L"RS_OitComposite");
        }

        // 32. GPU Compute Skinning for Dynamic DXR BLAS Refit RS (b0 + t0 srcVerts root SRV + t1 bones root SRV + u0 outPositions root UAV)
        {
            D3D12_ROOT_PARAMETER1 params[4]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[1].Descriptor.ShaderRegister = 0; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[2].Descriptor.ShaderRegister = 1; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[3].Descriptor.ShaderRegister = 0; params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_skinComputeRS = rhi::createRootSignature(m_device.device(), desc, L"RS_SkinCompute");
        }

        // 33. Parallax-Corrected Local Reflection Probe Baker RS (b0 + t0 TLAS + t1 SkyView + t2 RtMats root SRV + t3 Lights root SRV + u0 Atlas + s0)
        {
            D3D12_DESCRIPTOR_RANGE1 rTlas{}; rTlas.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; rTlas.NumDescriptors = 1; rTlas.BaseShaderRegister = 0; rTlas.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 rSky{};  rSky.RangeType  = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; rSky.NumDescriptors  = 1; rSky.BaseShaderRegister  = 1; rSky.Flags  = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 rUav{};  rUav.RangeType  = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; rUav.NumDescriptors  = 1; rUav.BaseShaderRegister  = 0; rUav.Flags  = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_ROOT_PARAMETER1 params[6]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[1].DescriptorTable = { 1, &rTlas }; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[2].DescriptorTable = { 1, &rSky };  params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[3].Descriptor.ShaderRegister = 2; params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[4].Descriptor.ShaderRegister = 3; params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[5].DescriptorTable = { 1, &rUav };  params[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_STATIC_SAMPLER_DESC sampler = makeStaticSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL);
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_reflProbeBakeRS = rhi::createRootSignature(m_device.device(), desc, L"RS_ReflProbeBake");
        }

        // 34. Large-World GPU CDLOD Quadtree Terrain Culler RS (b0 + t0 nodes + t1..t5 HiZ + u0 vis + u1 shadow + u2 args + u3 stats + s0)
        {
            D3D12_DESCRIPTOR_RANGE1 hizR[5]{};
            for (u32 i = 0; i < 5; ++i)
            {
                hizR[i].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
                hizR[i].NumDescriptors     = 1;
                hizR[i].BaseShaderRegister = 1 + i;
                hizR[i].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            }
            D3D12_ROOT_PARAMETER1 params[11]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[1].Descriptor.ShaderRegister = 0; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            for (u32 i = 0; i < 5; ++i)
            {
                params[2 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                params[2 + i].DescriptorTable = { 1, &hizR[i] };
                params[2 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            }
            params[7].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_UAV; params[7].Descriptor.ShaderRegister  = 0; params[7].ShaderVisibility  = D3D12_SHADER_VISIBILITY_ALL;
            params[8].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_UAV; params[8].Descriptor.ShaderRegister  = 1; params[8].ShaderVisibility  = D3D12_SHADER_VISIBILITY_ALL;
            params[9].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_UAV; params[9].Descriptor.ShaderRegister  = 2; params[9].ShaderVisibility  = D3D12_SHADER_VISIBILITY_ALL;
            params[10].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[10].Descriptor.ShaderRegister = 3; params[10].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_STATIC_SAMPLER_DESC sampler = makeStaticSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL);
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_terrainCdlodCullRS = rhi::createRootSignature(m_device.device(), desc, L"RS_TerrainCdlodCull");
        }

        // 35. GPU CDLOD Geomorphing Terrain Renderer RS (+ Acheron 26.0 Streaming VT t4/t5/u0/b4)
        {
            D3D12_DESCRIPTOR_RANGE1 rHm{};   rHm.RangeType   = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; rHm.NumDescriptors   = 1; rHm.BaseShaderRegister   = 1; rHm.Flags   = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 rSp{};   rSp.RangeType   = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; rSp.NumDescriptors   = 1; rSp.BaseShaderRegister   = 2; rSp.Flags   = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 rTr{};   rTr.RangeType   = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; rTr.NumDescriptors   = 1; rTr.BaseShaderRegister   = 3; rTr.Flags   = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 rBind{}; rBind.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; rBind.NumDescriptors = rhi::D3D12Device::kBindlessTextureCapacity; rBind.BaseShaderRegister = 0; rBind.RegisterSpace = 1; rBind.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 rVtAt{}; rVtAt.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; rVtAt.NumDescriptors = 1; rVtAt.BaseShaderRegister = 5; rVtAt.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 uVtFb{}; uVtFb.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; uVtFb.NumDescriptors = 1; uVtFb.BaseShaderRegister = 0; uVtFb.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;

            D3D12_ROOT_PARAMETER1 params[12]{};
            params[0].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_CBV;              params[0].Descriptor.ShaderRegister  = 0; params[0].ShaderVisibility  = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_CBV;              params[1].Descriptor.ShaderRegister  = 2; params[1].ShaderVisibility  = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_CBV;              params[2].Descriptor.ShaderRegister  = 3; params[2].ShaderVisibility  = D3D12_SHADER_VISIBILITY_VERTEX;
            params[3].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_SRV;              params[3].Descriptor.ShaderRegister  = 0; params[3].ShaderVisibility  = D3D12_SHADER_VISIBILITY_VERTEX;
            params[4].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[4].DescriptorTable  = { 1, &rHm };   params[4].ShaderVisibility  = D3D12_SHADER_VISIBILITY_ALL;
            params[5].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[5].DescriptorTable  = { 1, &rSp };   params[5].ShaderVisibility  = D3D12_SHADER_VISIBILITY_ALL;
            params[6].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[6].DescriptorTable  = { 1, &rTr };   params[6].ShaderVisibility  = D3D12_SHADER_VISIBILITY_ALL;
            params[7].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[7].DescriptorTable  = { 1, &rBind }; params[7].ShaderVisibility  = D3D12_SHADER_VISIBILITY_PIXEL;
            params[8].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_SRV;              params[8].Descriptor.ShaderRegister  = 4; params[8].ShaderVisibility  = D3D12_SHADER_VISIBILITY_PIXEL;
            params[9].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[9].DescriptorTable  = { 1, &rVtAt }; params[9].ShaderVisibility  = D3D12_SHADER_VISIBILITY_PIXEL;
            params[10].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[10].DescriptorTable = { 1, &uVtFb }; params[10].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[11].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;              params[11].Descriptor.ShaderRegister = 4; params[11].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

            D3D12_STATIC_SAMPLER_DESC samplers[2]{};
            samplers[0] = makeStaticSampler(0, D3D12_FILTER_ANISOTROPIC, D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_SHADER_VISIBILITY_PIXEL, 8);
            samplers[1] = makeStaticSampler(1, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL);
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, _countof(samplers), samplers, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_terrainCdlodRS = rhi::createRootSignature(m_device.device(), desc, L"RS_TerrainCdlod");
        }

        // 36. Acheron 26.0 Multi-Clipmap VSM Page-Mark Compute RS (b0 FrameCB + b2 VsmMarkCB + t0 Depth + u0 VsmMarkBuf)
        {
            D3D12_DESCRIPTOR_RANGE1 t0{}; t0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; t0.NumDescriptors = 1; t0.BaseShaderRegister = 0; t0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 u0{}; u0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u0.NumDescriptors = 1; u0.BaseShaderRegister = 0; u0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_ROOT_PARAMETER1 params[4]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[1].Descriptor.ShaderRegister = 2; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[2].DescriptorTable = { 1, &t0 }; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[3].DescriptorTable = { 1, &u0 }; params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_vsmPageMarkRS = rhi::createRootSignature(m_device.device(), desc, L"RS_VsmPageMark");
        }

        // 37. Acheron 26.0 Streaming VT GPU Tile Baker & Feedback Clear RS (b0 VtBakeCB + t0 BakeJobs SRV + t1 HM + t2 Splat + u0 VtAtlas + u1 VtFeedback + s0)
        {
            D3D12_DESCRIPTOR_RANGE1 t1{}; t1.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; t1.NumDescriptors = 1; t1.BaseShaderRegister = 1; t1.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 t2{}; t2.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; t2.NumDescriptors = 1; t2.BaseShaderRegister = 2; t2.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 u0{}; u0.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u0.NumDescriptors = 1; u0.BaseShaderRegister = 0; u0.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_DESCRIPTOR_RANGE1 u1{}; u1.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV; u1.NumDescriptors = 1; u1.BaseShaderRegister = 1; u1.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            D3D12_ROOT_PARAMETER1 params[6]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[1].Descriptor.ShaderRegister = 0; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[2].DescriptorTable = { 1, &t1 }; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[3].DescriptorTable = { 1, &t2 }; params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[4].DescriptorTable = { 1, &u0 }; params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[5].DescriptorTable = { 1, &u1 }; params[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_STATIC_SAMPLER_DESC sampler = makeStaticSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL);
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_vtTileBakeRS = rhi::createRootSignature(m_device.device(), desc, L"RS_VtTileBake");
        }

        // 38. Acheron 27.0 VisBuffer Clear & Cluster Cull RS (b0, b2, t1, t2, t5, t6, t7, t8..t12, u0..u5)
        {
            D3D12_DESCRIPTOR_RANGE1 hizR[5]{};
            for (u32 i = 0; i < 5u; ++i)
            {
                hizR[i].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
                hizR[i].NumDescriptors     = 1;
                hizR[i].BaseShaderRegister = 8u + i;
                hizR[i].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            }
            D3D12_ROOT_PARAMETER1 params[18]{};
            params[0].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister  = 0;  params[0].ShaderVisibility  = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_CBV; params[1].Descriptor.ShaderRegister  = 2;  params[1].ShaderVisibility  = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_SRV; params[2].Descriptor.ShaderRegister  = 1;  params[2].ShaderVisibility  = D3D12_SHADER_VISIBILITY_ALL;
            params[3].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_SRV; params[3].Descriptor.ShaderRegister  = 2;  params[3].ShaderVisibility  = D3D12_SHADER_VISIBILITY_ALL;
            params[4].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_SRV; params[4].Descriptor.ShaderRegister  = 5;  params[4].ShaderVisibility  = D3D12_SHADER_VISIBILITY_ALL;
            params[5].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_SRV; params[5].Descriptor.ShaderRegister  = 6;  params[5].ShaderVisibility  = D3D12_SHADER_VISIBILITY_ALL;
            params[6].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_SRV; params[6].Descriptor.ShaderRegister  = 7;  params[6].ShaderVisibility  = D3D12_SHADER_VISIBILITY_ALL;
            for (u32 i = 0; i < 5u; ++i)
            {
                params[7 + i].ParameterType   = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                params[7 + i].DescriptorTable = { 1, &hizR[i] };
                params[7 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            }
            params[12].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[12].Descriptor.ShaderRegister = 0; params[12].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[13].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[13].Descriptor.ShaderRegister = 1; params[13].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[14].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[14].Descriptor.ShaderRegister = 2; params[14].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[15].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[15].Descriptor.ShaderRegister = 3; params[15].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[16].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[16].Descriptor.ShaderRegister = 4; params[16].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[17].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[17].Descriptor.ShaderRegister = 5; params[17].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_visClearCullRS = rhi::createRootSignature(m_device.device(), desc, L"RS_VisClearCull");
        }

        // 39. Acheron 27.0 VisBuffer SW/HW Raster RS (b0, b2, t0,t1,t3,t4,t5,t7, t13 wind, t14..t16, u0, u5, s0)
        {
            D3D12_DESCRIPTOR_RANGE1 windR{}; windR.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; windR.NumDescriptors = 1; windR.BaseShaderRegister = 13; windR.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_ROOT_PARAMETER1 params[14]{};
            params[0].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister  = 0;  params[0].ShaderVisibility  = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_CBV; params[1].Descriptor.ShaderRegister  = 2;  params[1].ShaderVisibility  = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_SRV; params[2].Descriptor.ShaderRegister  = 0;  params[2].ShaderVisibility  = D3D12_SHADER_VISIBILITY_ALL;
            params[3].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_SRV; params[3].Descriptor.ShaderRegister  = 1;  params[3].ShaderVisibility  = D3D12_SHADER_VISIBILITY_ALL;
            params[4].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_SRV; params[4].Descriptor.ShaderRegister  = 3;  params[4].ShaderVisibility  = D3D12_SHADER_VISIBILITY_ALL;
            params[5].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_SRV; params[5].Descriptor.ShaderRegister  = 4;  params[5].ShaderVisibility  = D3D12_SHADER_VISIBILITY_ALL;
            params[6].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_SRV; params[6].Descriptor.ShaderRegister  = 5;  params[6].ShaderVisibility  = D3D12_SHADER_VISIBILITY_ALL;
            params[7].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_SRV; params[7].Descriptor.ShaderRegister  = 7;  params[7].ShaderVisibility  = D3D12_SHADER_VISIBILITY_ALL;
            params[8].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[8].DescriptorTable = { 1, &windR }; params[8].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[9].ParameterType  = D3D12_ROOT_PARAMETER_TYPE_SRV; params[9].Descriptor.ShaderRegister  = 14; params[9].ShaderVisibility  = D3D12_SHADER_VISIBILITY_ALL;
            params[10].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[10].Descriptor.ShaderRegister = 15; params[10].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[11].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[11].Descriptor.ShaderRegister = 16; params[11].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[12].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[12].Descriptor.ShaderRegister = 0;  params[12].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[13].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[13].Descriptor.ShaderRegister = 5;  params[13].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_STATIC_SAMPLER_DESC sampler = makeStaticSampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL);
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_visRasterRS = rhi::createRootSignature(m_device.device(), desc, L"RS_VisRaster");
        }

        // 40. Acheron 27.0 VisBuffer Tile Classify RS (b2, t0, u5, u6, u7)
        {
            D3D12_ROOT_PARAMETER1 params[5]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 2; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[1].Descriptor.ShaderRegister = 0; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[2].Descriptor.ShaderRegister = 5; params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[3].Descriptor.ShaderRegister = 6; params[3].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; params[4].Descriptor.ShaderRegister = 7; params[4].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_visTileClassifyRS = rhi::createRootSignature(m_device.device(), desc, L"RS_VisTileClassify");
        }

        // 41. Acheron 27.0 VisBuffer Tile Material Compute Shade RS (b0, b2, t0..t8, t9 wind, t0..255 space1, u0..u4 GBuffer UAVs, s0, s1)
        {
            D3D12_DESCRIPTOR_RANGE1 windR{}; windR.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; windR.NumDescriptors = 1; windR.BaseShaderRegister = 9; windR.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 bindR{}; bindR.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV; bindR.NumDescriptors = rhi::D3D12Device::kBindlessTextureCapacity; bindR.BaseShaderRegister = 0; bindR.RegisterSpace = 1; bindR.Flags = D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE | D3D12_DESCRIPTOR_RANGE_FLAG_DATA_STATIC_WHILE_SET_AT_EXECUTE;
            D3D12_DESCRIPTOR_RANGE1 uavR[5]{};
            for (u32 i = 0; i < 5u; ++i)
            {
                uavR[i].RangeType          = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
                uavR[i].NumDescriptors     = 1;
                uavR[i].BaseShaderRegister = i;
                uavR[i].Flags              = D3D12_DESCRIPTOR_RANGE_FLAG_DATA_VOLATILE;
            }
            D3D12_ROOT_PARAMETER1 params[18]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[1].Descriptor.ShaderRegister = 2; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            for (u32 i = 0; i < 9u; ++i)
            {
                params[2 + i].ParameterType             = D3D12_ROOT_PARAMETER_TYPE_SRV;
                params[2 + i].Descriptor.ShaderRegister = i;
                params[2 + i].ShaderVisibility          = D3D12_SHADER_VISIBILITY_ALL;
            }
            params[11].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[11].DescriptorTable = { 1, &windR }; params[11].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            params[12].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; params[12].DescriptorTable = { 1, &bindR }; params[12].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            for (u32 i = 0; i < 5u; ++i)
            {
                params[13 + i].ParameterType   = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                params[13 + i].DescriptorTable = { 1, &uavR[i] };
                params[13 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
            }
            D3D12_STATIC_SAMPLER_DESC samplers[2]{
                makeStaticSampler(0, D3D12_FILTER_ANISOTROPIC, D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_SHADER_VISIBILITY_ALL, 16),
                makeStaticSampler(1, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_SHADER_VISIBILITY_ALL)
            };
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, _countof(samplers), samplers, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_visTileShadeRS = rhi::createRootSignature(m_device.device(), desc, L"RS_VisTileShade");
        }

        // 42. Acheron 27.0 VisBuffer Depth Blit RS (b0, t0)
        {
            D3D12_ROOT_PARAMETER1 params[2]{};
            params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV; params[0].Descriptor.ShaderRegister = 0; params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; params[1].Descriptor.ShaderRegister = 0; params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
            D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{}; desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
            desc.Desc_1_1 = { _countof(params), params, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
            m_visDepthWriteRS = rhi::createRootSignature(m_device.device(), desc, L"RS_VisDepthWrite");
        }
    }

    bool SceneRenderer::compilePipelines()
    {
        // Acheron 12.0: validate GPU VT / VSM shader passes at load
        if (!m_vtPass.compile(m_shaderCompiler)) return false;
        if (!m_vsmPass.compile(m_shaderCompiler)) return false;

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
        auto ptOitPS  = m_shaderCompiler.compileFromFile(L"Particles.hlsl",            L"PSMain_Oit",       L"ps_6_0");
        auto ptSimCS  = m_shaderCompiler.compileFromFile(L"ParticleSim.hlsl",          L"CSParticleSim",    L"cs_6_0");
        auto oitVS    = m_shaderCompiler.compileFromFile(L"OitComposite.hlsl",         L"VSMain",           L"vs_6_0");
        auto oitPS    = m_shaderCompiler.compileFromFile(L"OitComposite.hlsl",         L"PSMain",           L"ps_6_0");
        auto dbgVS    = m_shaderCompiler.compileFromFile(L"DebugLines.hlsl",           L"VSMain",           L"vs_6_0");
        auto dbgPS    = m_shaderCompiler.compileFromFile(L"DebugLines.hlsl",           L"PSMain",           L"ps_6_0");
        auto iblLutCS = m_shaderCompiler.compileFromFile(L"IBLPrefilter.hlsl",         L"CSBrdfLut",        L"cs_6_0");
        auto iblEnvCS = m_shaderCompiler.compileFromFile(L"IBLPrefilter.hlsl",         L"CSEnvMap",         L"cs_6_0");
        auto rtTmpCS  = m_shaderCompiler.compileFromFile(L"RaytracedGIDenoise.hlsl",   L"CSTemporalAccum",  L"cs_6_0");
        auto rtDnCS   = m_shaderCompiler.compileFromFile(L"RaytracedGIDenoise.hlsl",   L"CSDenoise",        L"cs_6_0");
        auto ssaoCS   = m_shaderCompiler.compileFromFile(L"SSAO.hlsl",                 L"CSMain",           L"cs_6_0");
        auto ssaoBlCS = m_shaderCompiler.compileFromFile(L"SSAO.hlsl",                 L"CSBlur",            L"cs_6_0");
        auto ssrCS    = m_shaderCompiler.compileFromFile(L"Ssr.hlsl",                  L"PSMain",           L"ps_6_0");
        auto blDownCS = m_shaderCompiler.compileFromFile(L"BloomPyramid.hlsl",         L"CSDownsampleKaris", L"cs_6_0");
        auto blUpCS   = m_shaderCompiler.compileFromFile(L"BloomPyramid.hlsl",         L"CSUpsampleTent",    L"cs_6_0");
        auto snTrCS   = m_shaderCompiler.compileFromFile(L"SnowTrail.hlsl",            L"CSMain",            L"cs_6_0");
        auto decVS    = m_shaderCompiler.compileFromFile(L"DecalPass.hlsl",            L"VSMain",           L"vs_6_0");
        auto decPS    = m_shaderCompiler.compileFromFile(L"DecalPass.hlsl",            L"PSMain",           L"ps_6_0");
        auto grsVS    = m_shaderCompiler.compileFromFile(L"GrassInstanced.hlsl",       L"VSMain",           L"vs_6_0");
        auto grsPS    = m_shaderCompiler.compileFromFile(L"GrassInstanced.hlsl",       L"PSMain",           L"ps_6_0");
        auto volGenCS = m_shaderCompiler.compileFromFile(L"VolumetricFog.hlsl",        L"CSMain",           L"cs_6_0");
        auto volBlrCS = m_shaderCompiler.compileFromFile(L"VolumetricFog.hlsl",        L"CSVolumetricBlur", L"cs_6_0");
        auto taaCS    = m_shaderCompiler.compileFromFile(L"TaaResolve.hlsl",           L"CSMain",           L"cs_6_0");
        auto ppVS     = m_shaderCompiler.compileFromFile(L"PostProcess.hlsl",          L"VSMain",           L"vs_6_0");
        auto ppPS     = m_shaderCompiler.compileFromFile(L"PostProcess.hlsl",          L"PSMain",           L"ps_6_0");
        auto hizM0CS  = m_shaderCompiler.compileFromFile(L"HiZPyramid.hlsl",           L"CSBuildMip0",      L"cs_6_0");
        auto hizDnCS  = m_shaderCompiler.compileFromFile(L"HiZPyramid.hlsl",           L"CSDownsample",     L"cs_6_0");
        auto gCullCS  = m_shaderCompiler.compileFromFile(L"GpuCullIndirect.hlsl",      L"CSMain",           L"cs_6_0");
        auto gCull2CS = m_shaderCompiler.compileFromFile(L"GpuCullIndirect.hlsl",      L"CSPass2",          L"cs_6_0");
        auto cldRndCS = m_shaderCompiler.compileFromFile(L"VolumetricClouds.hlsl",     L"CSRenderClouds",   L"cs_6_0");
        auto cldShCS  = m_shaderCompiler.compileFromFile(L"VolumetricClouds.hlsl",     L"CSCloudShadows",   L"cs_6_0");
        auto cldNShCS = m_shaderCompiler.compileFromFile(L"CloudNoiseGen.hlsl",        L"CSGenShape3D",     L"cs_6_0");
        auto cldNDtCS = m_shaderCompiler.compileFromFile(L"CloudNoiseGen.hlsl",        L"CSGenDetail3D",    L"cs_6_0");
        auto wndFldCS = m_shaderCompiler.compileFromFile(L"WindField.hlsl",            L"CSMain",           L"cs_6_0");
        auto ocnVS    = m_shaderCompiler.compileFromFile(L"OceanWater.hlsl",           L"VSMain",           L"vs_6_0");
        auto ocnPS    = m_shaderCompiler.compileFromFile(L"OceanWater.hlsl",           L"PSMain",           L"ps_6_0");
        auto ocnSpCS  = m_shaderCompiler.compileFromFile(L"OceanSim.hlsl",             L"CSOceanSpectrum",  L"cs_6_0");
        auto ocnRpCS  = m_shaderCompiler.compileFromFile(L"OceanSim.hlsl",             L"CSWaterRippleSim", L"cs_6_0");
        auto ocnFftHCS= m_shaderCompiler.compileFromFile(L"OceanSim.hlsl",             L"CSOceanFftH",      L"cs_6_0");
        auto ocnFftVCS= m_shaderCompiler.compileFromFile(L"OceanSim.hlsl",             L"CSOceanFftV",      L"cs_6_0");
        auto ocnFftNCS= m_shaderCompiler.compileFromFile(L"OceanSim.hlsl",             L"CSOceanFftNormal", L"cs_6_0");
        auto vrsCS    = m_shaderCompiler.compileFromFile(L"VrsGenerate.hlsl",          L"CSVrsGenerate",    L"cs_6_0");
        auto frxInjCS = m_shaderCompiler.compileFromFile(L"FroxelVolumetricFog.hlsl",  L"CSFroxelInject",   L"cs_6_0");
        auto frxAccCS = m_shaderCompiler.compileFromFile(L"FroxelVolumetricFog.hlsl",  L"CSFroxelAccumulate", L"cs_6_0");
        auto clstCS   = m_shaderCompiler.compileFromFile(L"ClusteredLightCull.hlsl",   L"CSClusterCull",    L"cs_6_0");
        auto ddgiIrrCS= m_shaderCompiler.compileFromFile(L"DdgiProbes.hlsl",           L"CSDdgiUpdateIrradiance", L"cs_6_0");
        auto ddgiDepCS= m_shaderCompiler.compileFromFile(L"DdgiProbes.hlsl",           L"CSDdgiUpdateDepth", L"cs_6_0");
        auto ddgiRelCS= m_shaderCompiler.compileFromFile(L"DdgiProbes.hlsl",           L"CSDdgiRelocate", L"cs_6_0");
        auto grsCulCS = m_shaderCompiler.compileFromFile(L"GrassCullIndirect.hlsl",    L"CSGrassCull",      L"cs_6_0");
        auto mbTileCS = m_shaderCompiler.compileFromFile(L"MotionBlur.hlsl",           L"CSMotionTileMax",  L"cs_6_0");
        auto mbNeigCS = m_shaderCompiler.compileFromFile(L"MotionBlur.hlsl",           L"CSMotionNeighborMax", L"cs_6_0");
        auto mbGathCS = m_shaderCompiler.compileFromFile(L"MotionBlur.hlsl",           L"CSMotionBlurGather", L"cs_6_0");
        auto wsGenCS  = m_shaderCompiler.compileFromFile(L"WorldScatterCull.hlsl",     L"CSWorldScatterGen", L"cs_6_0");
        auto skinCS   = m_shaderCompiler.compileFromFile(L"SkinningCompute.hlsl",      L"CSSkinMesh",        L"cs_6_0");
        auto cdRstCS  = m_shaderCompiler.compileFromFile(L"TerrainCdlodCull.hlsl",     L"CSTerrainCdlodReset", L"cs_6_0");
        auto cdCulCS  = m_shaderCompiler.compileFromFile(L"TerrainCdlodCull.hlsl",     L"CSTerrainCdlodCull",  L"cs_6_0");
        auto cdVS     = m_shaderCompiler.compileFromFile(L"TerrainCdlod.hlsl",         L"VSMain",            L"vs_6_0");
        auto cdShVS   = m_shaderCompiler.compileFromFile(L"TerrainCdlod.hlsl",         L"VSMain_Shadow",     L"vs_6_0");
        auto cdPS     = m_shaderCompiler.compileFromFile(L"TerrainCdlod.hlsl",         L"PSMain_GBuffer",    L"ps_6_0");
        auto vsmClrCS = m_shaderCompiler.compileFromFile(L"VsmPageMark.hlsl",          L"CSVsmMarkClear",    L"cs_6_0");
        auto vsmMrkCS = m_shaderCompiler.compileFromFile(L"VsmPageMark.hlsl",          L"CSVsmPageMark",     L"cs_6_0");
        auto vtClrCS  = m_shaderCompiler.compileFromFile(L"VtTileBake.hlsl",           L"CSVtFeedbackClear", L"cs_6_0");
        auto vtBakeCS = m_shaderCompiler.compileFromFile(L"VtTileBake.hlsl",           L"CSVtTileBake",      L"cs_6_0");

        if (!shVS || !shAtPS || !pbrVS || !pbrPS || !gbufVS || !gbufPS || !defVS || !defPS || !strmVS || !strmPS ||
            !sssHCS || !sssVCS || !hairSimCS || !hairVS || !hairPS || !aeHistCS || !aeAdptCS || !dofCS || !refrVS || !refrPS || !outVS || !outPS ||
            !skyVS || !skyPS || !ptVS || !ptPS || !ptOitPS || !ptSimCS || !oitVS || !oitPS || !dbgVS || !dbgPS ||
            !iblLutCS || !iblEnvCS || !rtTmpCS || !rtDnCS || !ssaoCS || !ssaoBlCS || !ssrCS || !blDownCS || !blUpCS ||
            !snTrCS || !decVS || !decPS || !grsVS || !grsPS || !volGenCS || !volBlrCS || !taaCS || !ppVS || !ppPS ||
            !hizM0CS || !hizDnCS || !gCullCS || !gCull2CS || !cldRndCS || !cldShCS || !cldNShCS || !cldNDtCS || !wndFldCS || !ocnVS || !ocnPS || !ocnSpCS || !ocnRpCS ||
            !ocnFftHCS || !ocnFftVCS || !ocnFftNCS || !vrsCS ||
            !frxInjCS || !frxAccCS || !clstCS || !ddgiIrrCS || !ddgiDepCS || !ddgiRelCS || !grsCulCS ||
            !mbTileCS || !mbNeigCS || !mbGathCS || !wsGenCS || !skinCS ||
            !cdRstCS || !cdCulCS || !cdVS || !cdShVS || !cdPS ||
            !vsmClrCS || !vsmMrkCS || !vtClrCS || !vtBakeCS)
        {
            ACH_LOG_ERROR("Renderer", "Shader compilation failed; retaining previous PSOs.");
            return false;
        }

        // Optional Hardware DXR 1.1 Inline RayQuery Compute Shaders (Shader Model 6.5)
        rhi::ComPtr<ID3D12PipelineState> newRtGiPso;
        rhi::ComPtr<ID3D12PipelineState> newDdgiTracePso;
        rhi::ComPtr<ID3D12PipelineState> newReflProbeBakePso;
        if (m_rtScene.isSupported())
        {
            auto ddgiTrCS = m_shaderCompiler.compileFromFile(L"DdgiProbes.hlsl", L"CSDdgiTrace", L"cs_6_5");
            if (ddgiTrCS)
            {
                newDdgiTracePso = rhi::createComputePso(m_device.device(), m_ddgiTraceRS.Get(), *ddgiTrCS, L"PSO_DdgiTrace");
            }
            auto reflPrCS = m_shaderCompiler.compileFromFile(L"ReflectionProbeBake.hlsl", L"CSBakeReflectionProbe", L"cs_6_5");
            if (reflPrCS)
            {
                newReflProbeBakePso = rhi::createComputePso(m_device.device(), m_reflProbeBakeRS.Get(), *reflPrCS, L"PSO_ReflProbeBake");
            }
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

        // Deferred PBR G-Buffer 5-MRT PSOs (Solid & Double-Sided, including R16G16F Motion Vectors)
        {
            rhi::GraphicsPsoDesc d{};
            d.rootSignature    = m_pbrRS.Get();
            d.vs               = *gbufVS;
            d.ps               = *gbufPS;
            d.inputLayout      = kMeshInputLayout;
            d.fillMode         = D3D12_FILL_MODE_SOLID;
            d.cullMode         = D3D12_CULL_MODE_BACK;
            d.numRenderTargets = 5;
            d.rtvFormats[0]    = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.rtvFormats[1]    = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.rtvFormats[2]    = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.rtvFormats[3]    = DXGI_FORMAT_R8G8B8A8_UNORM;
            d.rtvFormats[4]    = DXGI_FORMAT_R16G16_FLOAT;
            d.dsvFormat        = DXGI_FORMAT_D32_FLOAT;
            d.debugName        = L"PSO_GBufferSolid";
            m_gbufSolidPso     = rhi::createGraphicsPso(m_device.device(), d);

            d.cullMode           = D3D12_CULL_MODE_NONE;
            d.debugName          = L"PSO_GBufferDoubleSided";
            m_gbufDoubleSidedPso = rhi::createGraphicsPso(m_device.device(), d);
        }

        // Acheron 25.0 — Large-World GPU CDLOD Quadtree Terrain Compute + Render PSOs
        m_terrainCdlodResetPso = rhi::createComputePso(m_device.device(), m_terrainCdlodCullRS.Get(), *cdRstCS, L"PSO_TerrainCdlodReset");
        m_terrainCdlodCullPso  = rhi::createComputePso(m_device.device(), m_terrainCdlodCullRS.Get(), *cdCulCS, L"PSO_TerrainCdlodCull");
        {
            rhi::GraphicsPsoDesc d{};
            d.rootSignature    = m_terrainCdlodRS.Get();
            d.vs               = *cdVS;
            d.ps               = *cdPS;
            d.inputLayout      = {};
            d.fillMode         = D3D12_FILL_MODE_SOLID;
            d.cullMode         = D3D12_CULL_MODE_BACK;
            d.numRenderTargets = 5;
            d.rtvFormats[0]    = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.rtvFormats[1]    = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.rtvFormats[2]    = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.rtvFormats[3]    = DXGI_FORMAT_R8G8B8A8_UNORM;
            d.rtvFormats[4]    = DXGI_FORMAT_R16G16_FLOAT;
            d.dsvFormat        = DXGI_FORMAT_D32_FLOAT;
            d.debugName        = L"PSO_TerrainCdlodGBuffer";
            m_terrainCdlodGbufPso = rhi::createGraphicsPso(m_device.device(), d);

            rhi::GraphicsPsoDesc sd{};
            sd.rootSignature        = m_terrainCdlodRS.Get();
            sd.vs                   = *cdShVS;
            sd.inputLayout          = {};
            sd.cullMode             = D3D12_CULL_MODE_NONE;
            sd.depthBias            = 48;
            sd.slopeScaledDepthBias = 1.8f;
            sd.numRenderTargets     = 0;
            sd.dsvFormat            = DXGI_FORMAT_D32_FLOAT;
            sd.debugName            = L"PSO_TerrainCdlodShadow";
            m_terrainCdlodShadowPso = rhi::createGraphicsPso(m_device.device(), sd);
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

            d.alphaBlend      = false;
            d.oitDualBlend    = true;
            d.numRenderTargets = 2;
            d.rtvFormats[0]   = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.rtvFormats[1]   = DXGI_FORMAT_R16_FLOAT;
            d.debugName       = L"PSO_ParticleOit";
            m_particleOitPso  = rhi::createGraphicsPso(m_device.device(), d);
        }

        // GPU Compute Particle Sim + WBOIT Composite PSOs
        m_particleSimPso   = rhi::createComputePso(m_device.device(), m_particleSimRS.Get(), *ptSimCS, L"PSO_ParticleSimCS");
        m_skinComputePso   = rhi::createComputePso(m_device.device(), m_skinComputeRS.Get(), *skinCS,  L"PSO_SkinCompute");
        m_reflProbeBakePso = newReflProbeBakePso;
        {
            rhi::GraphicsPsoDesc d{};
            d.rootSignature   = m_oitCompositeRS.Get();
            d.vs              = *oitVS;
            d.ps              = *oitPS;
            d.cullMode        = D3D12_CULL_MODE_NONE;
            d.depthEnable     = false;
            d.depthWrite      = false;
            d.alphaBlend      = true;
            d.rtvFormats[0]   = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.dsvFormat       = DXGI_FORMAT_UNKNOWN;
            d.debugName       = L"PSO_OitComposite";
            m_oitCompositePso = rhi::createGraphicsPso(m_device.device(), d);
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
        m_rtTemporalPso     = rhi::createComputePso(m_device.device(), m_rtDenoiseRS.Get(), *rtTmpCS,  L"PSO_DXR_TemporalAccum");
        m_rtDenoisePso      = rhi::createComputePso(m_device.device(), m_rtDenoiseRS.Get(), *rtDnCS,   L"PSO_DXR_Denoise");
        m_snowTrailPso      = rhi::createComputePso(m_device.device(), m_snowTrailRS.Get(), *snTrCS,   L"PSO_SnowTrailCS");
        m_volFogGenPso      = rhi::createComputePso(m_device.device(), m_volFogRS.Get(),    *volGenCS, L"PSO_VolumetricFogGen");
        m_volFogBlurPso     = rhi::createComputePso(m_device.device(), m_volFogRS.Get(),    *volBlrCS, L"PSO_VolumetricFogBlur");
        m_taaPso            = rhi::createComputePso(m_device.device(), m_taaRS.Get(),       *taaCS,    L"PSO_TAAResolve");
        m_ssaoGenPso        = rhi::createComputePso(m_device.device(), m_ssaoRS.Get(),      *ssaoCS,   L"PSO_GTAO_Gen");
        m_ssaoBlurPso       = rhi::createComputePso(m_device.device(), m_ssaoRS.Get(),      *ssaoBlCS, L"PSO_GTAO_Blur");

        // SSR fullscreen pixel shader (graphics PSO, fullscreen triangle)
        {
            auto ssrVS = m_shaderCompiler.compileFromFile(L"Ssr.hlsl", L"VSMain", L"vs_6_0");
            if (ssrVS && ssrCS)
            {
                rhi::GraphicsPsoDesc d{};
                d.rootSignature       = m_ssrRS.Get();
                d.vs                  = *ssrVS;
                d.ps                  = *ssrCS;
                d.cullMode            = D3D12_CULL_MODE_NONE;
                d.depthEnable         = false;
                d.depthWrite          = false;
                d.rtvFormats[0]       = DXGI_FORMAT_R16G16B16A16_FLOAT;
                d.dsvFormat           = DXGI_FORMAT_UNKNOWN;
                d.debugName           = L"PSO_SSR";
                m_ssrPso = rhi::createGraphicsPso(m_device.device(), d);
            }
        }
        m_bloomDownPso      = rhi::createComputePso(m_device.device(), m_bloomRS.Get(),     *blDownCS, L"PSO_BloomDownKarisCS");
        m_bloomUpPso        = rhi::createComputePso(m_device.device(), m_bloomRS.Get(),     *blUpCS,   L"PSO_BloomUpTentCS");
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

        // Deferred PBR Decal PSO (3 MRTs: Albedo + Normal/Rough + Emissive, preserveAlphaWrite preserves Roughness & Metallic/AO)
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
            d.numRenderTargets   = 3;
            d.rtvFormats[0]      = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.rtvFormats[1]      = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.rtvFormats[2]      = DXGI_FORMAT_R16G16B16A16_FLOAT;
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
            d.rtvFormats[0]  = m_swapChain.format();
            d.dsvFormat      = DXGI_FORMAT_UNKNOWN;
            d.debugName      = L"PSO_PostProcess";
            m_postProcessPso = rhi::createGraphicsPso(m_device.device(), d);
        }

        // Acheron 11.0 Compute & Graphics PSOs (Hi-Z Pyramid, GPU Indirect Cull, Volumetric Clouds, Wind Field, Spectral Ocean)
        m_hizMip0Pso       = rhi::createComputePso(m_device.device(), m_hizRS.Get(),       *hizM0CS,  L"PSO_HiZ_Mip0");
        m_hizDownsamplePso = rhi::createComputePso(m_device.device(), m_hizRS.Get(),       *hizDnCS,  L"PSO_HiZ_Downsample");
        m_gpuCullPso        = rhi::createComputePso(m_device.device(), m_gpuCullRS.Get(),    *gCullCS,  L"PSO_GpuCullIndirect");
        m_gpuCullPass2Pso   = rhi::createComputePso(m_device.device(), m_gpuCullRS.Get(),    *gCull2CS, L"PSO_GpuCullPass2");
        m_motionTileMaxPso     = rhi::createComputePso(m_device.device(), m_motionBlurRS.Get(),  *mbTileCS, L"PSO_MotionTileMax");
        m_motionNeighborMaxPso = rhi::createComputePso(m_device.device(), m_motionBlurRS.Get(),  *mbNeigCS, L"PSO_MotionNeighborMax");
        m_motionBlurGatherPso  = rhi::createComputePso(m_device.device(), m_motionBlurRS.Get(),  *mbGathCS, L"PSO_MotionBlurGather");
        m_worldScatterPso      = rhi::createComputePso(m_device.device(), m_worldScatterRS.Get(),*wsGenCS,  L"PSO_WorldScatterGen");
        m_cloudNoiseShapePso = rhi::createComputePso(m_device.device(), m_cloudNoiseRS.Get(), *cldNShCS, L"PSO_CloudNoiseShape3D");
        m_cloudNoiseDetailPso= rhi::createComputePso(m_device.device(), m_cloudNoiseRS.Get(), *cldNDtCS, L"PSO_CloudNoiseDetail3D");
        m_cloudRenderPso    = rhi::createComputePso(m_device.device(), m_cloudRS.Get(),      *cldRndCS, L"PSO_VolumetricClouds");
        m_cloudShadowPso   = rhi::createComputePso(m_device.device(), m_cloudRS.Get(),     *cldShCS,  L"PSO_CloudShadows");
        m_windFieldPso     = rhi::createComputePso(m_device.device(), m_windFieldRS.Get(), *wndFldCS, L"PSO_WindField");
        m_oceanSpectrumPso = rhi::createComputePso(m_device.device(), m_oceanSimRS.Get(),  *ocnSpCS,   L"PSO_OceanSpectrumCS");
        m_oceanRipplePso   = rhi::createComputePso(m_device.device(), m_oceanSimRS.Get(),  *ocnRpCS,   L"PSO_WaterRippleSimCS");
        m_oceanFftHPso     = rhi::createComputePso(m_device.device(), m_oceanSimRS.Get(),  *ocnFftHCS, L"PSO_OceanFftH");
        m_oceanFftVPso     = rhi::createComputePso(m_device.device(), m_oceanSimRS.Get(),  *ocnFftVCS, L"PSO_OceanFftV");
        m_oceanFftNormalPso= rhi::createComputePso(m_device.device(), m_oceanSimRS.Get(),  *ocnFftNCS, L"PSO_OceanFftNormal");
        m_vrsGenPso        = rhi::createComputePso(m_device.device(), m_vrsGenRS.Get(),    *vrsCS,     L"PSO_VrsGenerate");
        {
            rhi::GraphicsPsoDesc d{};
            d.rootSignature = m_oceanRS.Get();
            d.vs            = *ocnVS;
            d.ps            = *ocnPS;
            d.inputLayout   = kMeshInputLayout;
            d.cullMode      = D3D12_CULL_MODE_NONE;
            d.alphaBlend    = false;
            d.depthEnable   = true;
            d.depthWrite    = true;
            d.depthFunc     = D3D12_COMPARISON_FUNC_LESS_EQUAL;
            d.rtvFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.dsvFormat     = DXGI_FORMAT_D32_FLOAT;
            d.debugName     = L"PSO_OceanWater";
            m_oceanPso      = rhi::createGraphicsPso(m_device.device(), d);
        }

        // Acheron 12.0 / 26.0 — Virtual Shadow Map & Streaming VT Compute PSOs
        if (!m_vsmPass.createPSOs(m_device, m_vsmReqRS.Get(), m_shadowRS.Get())) return false;
        m_vsmMarkClearPso    = rhi::createComputePso(m_device.device(), m_vsmPageMarkRS.Get(), *vsmClrCS, L"PSO_VsmMarkClear");
        m_vsmPageMarkPso     = rhi::createComputePso(m_device.device(), m_vsmPageMarkRS.Get(), *vsmMrkCS, L"PSO_VsmPageMark");
        m_vtFeedbackClearPso = rhi::createComputePso(m_device.device(), m_vtTileBakeRS.Get(),  *vtClrCS,  L"PSO_VtFeedbackClear");
        m_vtTileBakePso      = rhi::createComputePso(m_device.device(), m_vtTileBakeRS.Get(),  *vtBakeCS, L"PSO_VtTileBake");

        // Acheron 12.5 — Physical Multi-Scattering Sky Atmosphere LUT PSOs
        {
            auto atmoTrCS  = m_shaderCompiler.compileFromFile(L"SkyAtmosphereLUT.hlsl", L"CSTransmittance",       L"cs_6_0");
            auto atmoSvCS  = m_shaderCompiler.compileFromFile(L"SkyAtmosphereLUT.hlsl", L"CSSkyView",             L"cs_6_0");
            auto atmoAerCS = m_shaderCompiler.compileFromFile(L"SkyAtmosphereLUT.hlsl", L"CSAerialPerspectiveLut",L"cs_6_0");
            if (!atmoTrCS || !atmoSvCS || !atmoAerCS)
            {
                ACH_LOG_ERROR("Renderer", "SkyAtmosphereLUT.hlsl compilation failed.");
                return false;
            }
            m_atmoTransmittancePso = rhi::createComputePso(m_device.device(), m_atmoLutRS.Get(), *atmoTrCS,  L"PSO_AtmoTransmittanceLUT");
            m_atmoSkyViewPso       = rhi::createComputePso(m_device.device(), m_atmoLutRS.Get(), *atmoSvCS,  L"PSO_AtmoSkyViewLUT");
            m_atmoAerialPso        = rhi::createComputePso(m_device.device(), m_atmoLutRS.Get(), *atmoAerCS, L"PSO_AtmoAerialLUT");
            m_atmoTransmittanceDirty = true;
        }

        // Acheron 14.0 Compute PSOs (Froxel Volumetrics, Clustered Lights, DDGI Probes, Indirect Grass Culling)
        m_froxelInjectPso   = rhi::createComputePso(m_device.device(), m_froxelRS.Get(),      *frxInjCS,  L"PSO_FroxelInject");
        m_froxelAccumPso    = rhi::createComputePso(m_device.device(), m_froxelRS.Get(),      *frxAccCS,  L"PSO_FroxelAccumulate");
        m_clusterCullPso    = rhi::createComputePso(m_device.device(), m_clusterCullRS.Get(), *clstCS,    L"PSO_ClusterLightCull");
        m_ddgiTracePso      = newDdgiTracePso;
        m_ddgiIrradiancePso = rhi::createComputePso(m_device.device(), m_ddgiUpdateRS.Get(),  *ddgiIrrCS, L"PSO_DdgiIrradiance");
        m_ddgiDepthPso      = rhi::createComputePso(m_device.device(), m_ddgiUpdateRS.Get(),  *ddgiDepCS, L"PSO_DdgiDepth");
        m_ddgiRelocatePso   = rhi::createComputePso(m_device.device(), m_ddgiUpdateRS.Get(),  *ddgiRelCS, L"PSO_DdgiRelocate");
        m_grassCullPso      = rhi::createComputePso(m_device.device(), m_grassCullRS.Get(),   *grsCulCS,  L"PSO_GrassCullIndirect");

        // Acheron 12.5 — Hardware Mesh-Shader G-Buffer PSOs (as_6_5 + ms_6_5 + ps_6_5, 5 MRTs w/ Velocity)
        if (m_device.adapterInfo().supportsMeshShaders && m_device.device5())
        {
            auto meshAS = m_shaderCompiler.compileFromFile(L"MeshletGBuffer.hlsl", L"ASMain", L"as_6_5");
            auto meshMS = m_shaderCompiler.compileFromFile(L"MeshletGBuffer.hlsl", L"MSMain", L"ms_6_5");
            auto meshPS = m_shaderCompiler.compileFromFile(L"MeshletGBuffer.hlsl", L"PSMain", L"ps_6_5");
            if (meshAS && meshMS && meshPS)
            {
                rhi::MeshPsoDesc md{};
                md.rootSignature    = m_meshletGBufRS.Get();
                md.as               = *meshAS;
                md.ms               = *meshMS;
                md.ps               = *meshPS;
                md.fillMode         = D3D12_FILL_MODE_SOLID;
                md.cullMode         = D3D12_CULL_MODE_BACK;
                md.depthEnable      = true;
                md.depthWrite       = true;
                md.depthFunc        = D3D12_COMPARISON_FUNC_LESS;
                md.numRenderTargets = 5;
                md.rtvFormats[0]    = DXGI_FORMAT_R16G16B16A16_FLOAT;
                md.rtvFormats[1]    = DXGI_FORMAT_R16G16B16A16_FLOAT;
                md.rtvFormats[2]    = DXGI_FORMAT_R16G16B16A16_FLOAT;
                md.rtvFormats[3]    = DXGI_FORMAT_R8G8B8A8_UNORM;
                md.rtvFormats[4]    = DXGI_FORMAT_R16G16_FLOAT;
                md.dsvFormat        = DXGI_FORMAT_D32_FLOAT;
                md.debugName        = L"PSO_MeshletGBufSolid";
                m_meshletGBufSolidPso = rhi::createMeshPso(m_device.device5(), md);

                md.cullMode               = D3D12_CULL_MODE_NONE;
                md.debugName              = L"PSO_MeshletGBufDoubleSided";
                m_meshletGBufDoubleSidedPso = rhi::createMeshPso(m_device.device5(), md);
                ACH_LOG_INFO("Renderer", "Compiled Hardware Mesh Shader G-Buffer PSOs (as_6_5/ms_6_5/ps_6_5).");
            }
            else
            {
                ACH_LOG_WARN("Renderer", "MeshletGBuffer SM 6.5 compile warning; falling back to VS/PS G-Buffer.");
            }
        }

        // Acheron 27.0 — Visibility Buffer, Tile Compute Shading & SW Micro-Triangle Rasterizer PSOs (SM 6.6 Atomic64)
        if (m_device.adapterInfo().supportsAtomic64)
        {
            auto visClrCS  = m_shaderCompiler.compileFromFile(L"VisBufferCullRaster.hlsl", L"CSVisClear",        L"cs_6_6");
            auto visCulCS  = m_shaderCompiler.compileFromFile(L"VisBufferCullRaster.hlsl", L"CSVisClusterCull",  L"cs_6_6");
            auto visSwCS   = m_shaderCompiler.compileFromFile(L"VisBufferCullRaster.hlsl", L"CSVisSwRaster",     L"cs_6_6");
            auto visHwVS   = m_shaderCompiler.compileFromFile(L"VisBufferCullRaster.hlsl", L"VSMain_VisHw",      L"vs_6_6");
            auto visHwPS   = m_shaderCompiler.compileFromFile(L"VisBufferCullRaster.hlsl", L"PSMain_VisHw",      L"ps_6_6");
            auto visClsCS  = m_shaderCompiler.compileFromFile(L"VisTileShade.hlsl",        L"CSVisTileClassify", L"cs_6_6");
            auto visShdCS  = m_shaderCompiler.compileFromFile(L"VisTileShade.hlsl",        L"CSVisTileShade",    L"cs_6_6");
            auto visDepVS  = m_shaderCompiler.compileFromFile(L"VisDepthWrite.hlsl",       L"VSMain",            L"vs_6_0");
            auto visDepPS  = m_shaderCompiler.compileFromFile(L"VisDepthWrite.hlsl",       L"PSMain_VisDepth",   L"ps_6_6");
            if (visClrCS && visCulCS && visSwCS && visHwVS && visHwPS && visClsCS && visShdCS && visDepVS && visDepPS)
            {
                m_visClearPso        = rhi::createComputePso(m_device.device(), m_visClearCullRS.Get(),    *visClrCS, L"PSO_VisClear");
                m_visClusterCullPso  = rhi::createComputePso(m_device.device(), m_visClearCullRS.Get(),    *visCulCS, L"PSO_VisClusterCull");
                m_visSwRasterPso     = rhi::createComputePso(m_device.device(), m_visRasterRS.Get(),       *visSwCS,  L"PSO_VisSwRaster");
                m_visTileClassifyPso = rhi::createComputePso(m_device.device(), m_visTileClassifyRS.Get(), *visClsCS, L"PSO_VisTileClassify");
                m_visTileShadePso    = rhi::createComputePso(m_device.device(), m_visTileShadeRS.Get(),    *visShdCS, L"PSO_VisTileShade");

                rhi::GraphicsPsoDesc hwDesc{};
                hwDesc.rootSignature    = m_visRasterRS.Get();
                hwDesc.vs               = *visHwVS;
                hwDesc.ps               = *visHwPS;
                hwDesc.inputLayout      = {};
                hwDesc.cullMode         = D3D12_CULL_MODE_NONE;
                hwDesc.depthEnable      = false;
                hwDesc.depthWrite       = false;
                hwDesc.numRenderTargets = 0;
                hwDesc.dsvFormat        = DXGI_FORMAT_D32_FLOAT;
                hwDesc.debugName        = L"PSO_VisHwRaster";
                m_visHwRasterPso = rhi::createGraphicsPso(m_device.device(), hwDesc);

                rhi::GraphicsPsoDesc depDesc{};
                depDesc.rootSignature    = m_visDepthWriteRS.Get();
                depDesc.vs               = *visDepVS;
                depDesc.ps               = *visDepPS;
                depDesc.inputLayout      = {};
                depDesc.cullMode         = D3D12_CULL_MODE_NONE;
                depDesc.depthEnable      = true;
                depDesc.depthWrite       = true;
                depDesc.depthFunc        = D3D12_COMPARISON_FUNC_LESS_EQUAL;
                depDesc.numRenderTargets = 0;
                depDesc.dsvFormat        = DXGI_FORMAT_D32_FLOAT;
                depDesc.debugName        = L"PSO_VisDepthWrite";
                m_visDepthWritePso = rhi::createGraphicsPso(m_device.device(), depDesc);

                ACH_LOG_INFO("Renderer", "Compiled SM 6.6 Visibility Buffer, Tile Compute Shading & SW Micro-Triangle Rasterizer PSOs.");
            }
            else
            {
                ACH_LOG_WARN("Renderer", "Visibility Buffer SM 6.6 shader compile warning; falling back to Meshlet/VS G-Buffer.");
            }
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

    bool SceneRenderer::parseCubeLutFile(const std::string& cubeFilePath, std::vector<u8>& outRgba32Cube)
    {
        std::ifstream ifs(cubeFilePath);
        if (!ifs.is_open()) return false;

        u32 lutSize = 0u;
        Vec3 domMin{ 0.0f, 0.0f, 0.0f };
        Vec3 domMax{ 1.0f, 1.0f, 1.0f };
        std::vector<Vec3> rawEntries;
        std::string line;

        while (std::getline(ifs, line))
        {
            if (line.empty()) continue;
            const auto firstChar = line.find_first_not_of(" \t\r\n");
            if (firstChar == std::string::npos || line[firstChar] == '#') continue;

            std::istringstream iss(line.substr(firstChar));
            std::string tok;
            iss >> tok;
            if (tok == "TITLE") continue;
            if (tok == "LUT_3D_SIZE")
            {
                iss >> lutSize;
                if (lutSize < 2u || lutSize > 65u) return false;
                rawEntries.reserve(static_cast<usize>(lutSize) * lutSize * lutSize);
                continue;
            }
            if (tok == "DOMAIN_MIN")
            {
                iss >> domMin.x >> domMin.y >> domMin.z;
                continue;
            }
            if (tok == "DOMAIN_MAX")
            {
                iss >> domMax.x >> domMax.y >> domMax.z;
                continue;
            }

            try
            {
                const f32 r = std::stof(tok);
                f32 g = 0.0f, b = 0.0f;
                if (!(iss >> g >> b)) continue;
                rawEntries.push_back(Vec3(
                    std::clamp((r - domMin.x) / (std::max)(domMax.x - domMin.x, 1e-4f), 0.0f, 1.0f),
                    std::clamp((g - domMin.y) / (std::max)(domMax.y - domMin.y, 1e-4f), 0.0f, 1.0f),
                    std::clamp((b - domMin.z) / (std::max)(domMax.z - domMin.z, 1e-4f), 0.0f, 1.0f)));
            }
            catch (...)
            {
                continue;
            }
        }

        if (lutSize < 2u || rawEntries.size() != static_cast<usize>(lutSize) * lutSize * lutSize)
            return false;

        constexpr u32 kOutN = 32u;
        outRgba32Cube.resize(static_cast<usize>(kOutN) * kOutN * kOutN * 4u);

        auto sampleSrc = [&](u32 ix, u32 iy, u32 iz) -> const Vec3& {
            return rawEntries[(static_cast<usize>(iz) * lutSize + iy) * lutSize + ix];
        };

        for (u32 z = 0; z < kOutN; ++z)
        {
            const f32 fz = (static_cast<f32>(z) / 31.0f) * static_cast<f32>(lutSize - 1u);
            const u32 z0 = static_cast<u32>(fz);
            const u32 z1 = (std::min)(z0 + 1u, lutSize - 1u);
            const f32 tz = fz - static_cast<f32>(z0);

            for (u32 y = 0; y < kOutN; ++y)
            {
                const f32 fy = (static_cast<f32>(y) / 31.0f) * static_cast<f32>(lutSize - 1u);
                const u32 y0 = static_cast<u32>(fy);
                const u32 y1 = (std::min)(y0 + 1u, lutSize - 1u);
                const f32 ty = fy - static_cast<f32>(y0);

                for (u32 x = 0; x < kOutN; ++x)
                {
                    const f32 fx = (static_cast<f32>(x) / 31.0f) * static_cast<f32>(lutSize - 1u);
                    const u32 x0 = static_cast<u32>(fx);
                    const u32 x1 = (std::min)(x0 + 1u, lutSize - 1u);
                    const f32 tx = fx - static_cast<f32>(x0);

                    const Vec3 c000 = sampleSrc(x0, y0, z0), c100 = sampleSrc(x1, y0, z0);
                    const Vec3 c010 = sampleSrc(x0, y1, z0), c110 = sampleSrc(x1, y1, z0);
                    const Vec3 c001 = sampleSrc(x0, y0, z1), c101 = sampleSrc(x1, y0, z1);
                    const Vec3 c011 = sampleSrc(x0, y1, z1), c111 = sampleSrc(x1, y1, z1);

                    const Vec3 c00 = c000 * (1.0f - tx) + c100 * tx;
                    const Vec3 c10 = c010 * (1.0f - tx) + c110 * tx;
                    const Vec3 c01 = c001 * (1.0f - tx) + c101 * tx;
                    const Vec3 c11 = c011 * (1.0f - tx) + c111 * tx;
                    const Vec3 c0  = c00 * (1.0f - ty) + c10 * ty;
                    const Vec3 c1  = c01 * (1.0f - ty) + c11 * ty;
                    const Vec3 col = c0 * (1.0f - tz) + c1 * tz;

                    const usize dstIdx = ((static_cast<usize>(z) * kOutN + y) * kOutN + x) * 4u;
                    outRgba32Cube[dstIdx + 0u] = static_cast<u8>(std::clamp(col.x * 255.0f + 0.5f, 0.0f, 255.0f));
                    outRgba32Cube[dstIdx + 1u] = static_cast<u8>(std::clamp(col.y * 255.0f + 0.5f, 0.0f, 255.0f));
                    outRgba32Cube[dstIdx + 2u] = static_cast<u8>(std::clamp(col.z * 255.0f + 0.5f, 0.0f, 255.0f));
                    outRgba32Cube[dstIdx + 3u] = 255u;
                }
            }
        }
        return true;
    }

    void SceneRenderer::uploadColorGradingLut3D(const std::vector<u8>& rgba32Cube, rhi::GpuTexture& dstTex)
    {
        if (!dstTex.isValid() || rgba32Cube.size() != 32u * 32u * 32u * 4u) return;

        if (m_frameIndex > 0u)
        {
            m_cmdCtx.waitForAllFrames();
            m_device.waitForGpuIdle();
        }

        const D3D12_RESOURCE_DESC desc = dstTex.native()->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
        UINT numRows = 0;
        UINT64 rowSize = 0;
        UINT64 totalBytes = 0;
        m_device.device()->GetCopyableFootprints(&desc, 0, 1, 0, &fp, &numRows, &rowSize, &totalBytes);

        D3D12_HEAP_PROPERTIES upHeap{ D3D12_HEAP_TYPE_UPLOAD };
        D3D12_RESOURCE_DESC upDesc{};
        upDesc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
        upDesc.Width            = totalBytes;
        upDesc.Height           = 1;
        upDesc.DepthOrArraySize = 1;
        upDesc.MipLevels        = 1;
        upDesc.SampleDesc.Count = 1;
        upDesc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

        rhi::ComPtr<ID3D12Resource> staging;
        rhi::checkHr(m_device.device()->CreateCommittedResource(
            &upHeap, D3D12_HEAP_FLAG_NONE, &upDesc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&staging)),
            "CreateLutStaging");

        u8* mapped = nullptr;
        D3D12_RANGE emptyRange{ 0, 0 };
        rhi::checkHr(staging->Map(0, &emptyRange, reinterpret_cast<void**>(&mapped)), "MapLutStaging");
        for (u32 z = 0; z < 32u; ++z)
        {
            for (u32 y = 0; y < 32u; ++y)
            {
                const u8* src = rgba32Cube.data() + ((static_cast<usize>(z) * 32u + y) * 32u) * 4u;
                u8* dst = mapped + fp.Offset + (static_cast<usize>(z) * numRows + y) * fp.Footprint.RowPitch;
                std::memcpy(dst, src, 32u * 4u);
            }
        }
        staging->Unmap(0, nullptr);

        const D3D12_RESOURCE_STATES prevState = dstTex.state();
        m_device.executeImmediate([&](ID3D12GraphicsCommandList* immCmd) {
            if (prevState != D3D12_RESOURCE_STATE_COPY_DEST)
            {
                D3D12_RESOURCE_BARRIER b{};
                b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                b.Transition.pResource   = dstTex.native();
                b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                b.Transition.StateBefore = prevState;
                b.Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_DEST;
                immCmd->ResourceBarrier(1, &b);
            }

            D3D12_TEXTURE_COPY_LOCATION dstLoc{};
            dstLoc.pResource        = dstTex.native();
            dstLoc.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            dstLoc.SubresourceIndex = 0;

            D3D12_TEXTURE_COPY_LOCATION srcLoc{};
            srcLoc.pResource       = staging.Get();
            srcLoc.Type            = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            srcLoc.PlacedFootprint = fp;
            immCmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);

            D3D12_RESOURCE_BARRIER b{};
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition.pResource   = dstTex.native();
            b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
            b.Transition.StateAfter  = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            immCmd->ResourceBarrier(1, &b);
        });
        dstTex.state() = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    }

    void SceneRenderer::bakeColorGradingPreset(ColorGradingPreset preset, bool isTargetLut)
    {
        std::vector<u8> cube(32u * 32u * 32u * 4u);
        for (u32 z = 0; z < 32u; ++z)
        {
            const f32 bIn = static_cast<f32>(z) / 31.0f;
            for (u32 y = 0; y < 32u; ++y)
            {
                const f32 gIn = static_cast<f32>(y) / 31.0f;
                for (u32 x = 0; x < 32u; ++x)
                {
                    const f32 rIn = static_cast<f32>(x) / 31.0f;
                    f32 r = rIn, g = gIn, b = bIn;
                    const f32 lum = rIn * 0.2126f + gIn * 0.7152f + bIn * 0.0722f;

                    switch (preset)
                    {
                    case ColorGradingPreset::FilmicWarm:
                        r = std::clamp(rIn * 1.06f + 0.015f * (1.0f - lum), 0.0f, 1.0f);
                        g = std::clamp(gIn * 1.01f, 0.0f, 1.0f);
                        b = std::clamp(bIn * 0.92f + 0.028f * (1.0f - lum), 0.0f, 1.0f);
                        break;
                    case ColorGradingPreset::AlpineCrisp:
                        r = std::clamp(rIn * 0.96f, 0.0f, 1.0f);
                        g = std::clamp(gIn * 1.01f, 0.0f, 1.0f);
                        b = std::clamp(bIn * 1.08f + 0.015f * lum, 0.0f, 1.0f);
                        break;
                    case ColorGradingPreset::CavernMoody:
                        r = std::clamp(rIn * 0.92f + 0.022f * lum, 0.0f, 1.0f);
                        g = std::clamp(gIn * 1.03f, 0.0f, 1.0f);
                        b = std::clamp(bIn * 1.06f, 0.0f, 1.0f);
                        break;
                    case ColorGradingPreset::NoirContrast:
                    {
                        const f32 sat = lum + (rIn - lum) * 0.35f;
                        const f32 gSat = lum + (gIn - lum) * 0.35f;
                        const f32 bSat = lum + (bIn - lum) * 0.35f;
                        r = std::clamp((sat  - 0.5f) * 1.24f + 0.5f, 0.0f, 1.0f);
                        g = std::clamp((gSat - 0.5f) * 1.24f + 0.5f, 0.0f, 1.0f);
                        b = std::clamp((bSat - 0.5f) * 1.24f + 0.5f, 0.0f, 1.0f);
                        break;
                    }
                    default:
                        break;
                    }

                    const usize idx = ((static_cast<usize>(z) * 32u + y) * 32u + x) * 4u;
                    cube[idx + 0u] = static_cast<u8>(std::clamp(r * 255.0f + 0.5f, 0.0f, 255.0f));
                    cube[idx + 1u] = static_cast<u8>(std::clamp(g * 255.0f + 0.5f, 0.0f, 255.0f));
                    cube[idx + 2u] = static_cast<u8>(std::clamp(b * 255.0f + 0.5f, 0.0f, 255.0f));
                    cube[idx + 3u] = 255u;
                }
            }
        }
        if (isTargetLut)
        {
            uploadColorGradingLut3D(cube, m_colorLut3DTarget);
            m_appliedTargetLutPreset = preset;
        }
        else
        {
            uploadColorGradingLut3D(cube, m_colorLut3D);
            m_appliedLutPreset = preset;
        }
    }

    bool SceneRenderer::loadColorGradingLut(const std::string& cubeFilePath)
    {
        std::vector<u8> cube;
        if (!parseCubeLutFile(cubeFilePath, cube))
        {
            ACH_LOG_WARN("Renderer", "Failed to parse 3D .cube LUT file '{}'.", cubeFilePath);
            return false;
        }
        uploadColorGradingLut3D(cube, m_colorLut3D);
        m_settings.colorGradingPreset = ColorGradingPreset::CustomCube;
        m_appliedLutPreset            = ColorGradingPreset::CustomCube;
        ACH_LOG_INFO("Renderer", "Loaded custom 3D .cube LUT '{}'.", cubeFilePath);
        return true;
    }

    void SceneRenderer::syncTerrainHeightfield(const Scene& scene)
    {
        const auto& lnd = scene.landscape();
        if (!lnd.active || lnd.heights.empty() || lnd.worldWidth <= 1.0f || lnd.worldDepth <= 1.0f || !m_terrainHeightMap.isValid())
        {
            m_terrainHeightBounds = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
            m_terrainNodeCount    = 0;
            m_terrainWorldWidth   = 0.0f;
            m_terrainWorldDepth   = 0.0f;
            return;
        }

        u64 h = 14695981039346656037ull;
        auto mixU64 = [&](u64 v) { h ^= v; h *= 1099511628211ull; };
        mixU64(static_cast<u64>(lnd.gridSize));
        mixU64(static_cast<u64>(lnd.heights.size()));
        mixU64(static_cast<u64>(lnd.splats.size()));
        mixU64(static_cast<u64>(std::round(lnd.worldWidth * 100.0f)));
        mixU64(static_cast<u64>(std::round(lnd.worldDepth * 100.0f)));
        const usize stride = (std::max<usize>)(1u, lnd.heights.size() / 64u);
        for (usize i = 0; i < lnd.heights.size(); i += stride)
        {
            u32 bits = 0;
            std::memcpy(&bits, &lnd.heights[i], sizeof(u32));
            mixU64(bits);
            if (i < lnd.splats.size())
            {
                u32 sb[4]{};
                std::memcpy(sb, &lnd.splats[i], sizeof(sb));
                mixU64(sb[0]); mixU64(sb[1]); mixU64(sb[2]); mixU64(sb[3]);
            }
        }
        h |= 1ull;

        m_terrainHeightBounds = Vec4(
            -lnd.worldWidth * 0.5f,
            -lnd.worldDepth * 0.5f,
            1.0f / lnd.worldWidth,
            1.0f / lnd.worldDepth);
        m_terrainWorldWidth = lnd.worldWidth;
        m_terrainWorldDepth = lnd.worldDepth;

        if (h == m_terrainHeightHash) return;

        if (m_frameIndex > 0u)
        {
            m_cmdCtx.waitForAllFrames();
            m_device.waitForGpuIdle();
        }

        constexpr u32 kHmRes = 512u;
        std::vector<f32> samples(static_cast<usize>(kHmRes) * kHmRes);
        std::vector<u8>  splatRgba(static_cast<usize>(kHmRes) * kHmRes * 4u);
        const bool hasSplats = (lnd.splats.size() >= static_cast<usize>(lnd.gridSize) * lnd.gridSize && lnd.gridSize >= 2u);

        for (u32 y = 0; y < kHmRes; ++y)
        {
            const f32 v  = (static_cast<f32>(y) + 0.5f) / static_cast<f32>(kHmRes);
            const f32 wz = -lnd.worldDepth * 0.5f + v * lnd.worldDepth;
            const f32 fz = hasSplats ? std::clamp(v, 0.0f, 1.0f) * static_cast<f32>(lnd.gridSize - 1u) : 0.0f;
            const u32 z0 = hasSplats ? (std::min)(static_cast<u32>(fz), lnd.gridSize - 2u) : 0u;
            const f32 tz = fz - static_cast<f32>(z0);

            for (u32 x = 0; x < kHmRes; ++x)
            {
                const f32 u  = (static_cast<f32>(x) + 0.5f) / static_cast<f32>(kHmRes);
                const f32 wx = -lnd.worldWidth * 0.5f + u * lnd.worldWidth;
                samples[static_cast<usize>(y) * kHmRes + x] = lnd.sampleHeight(wx, wz);

                Vec4 sp{ 1.0f, 0.0f, 0.0f, 0.0f };
                if (hasSplats)
                {
                    const f32 fx = std::clamp(u, 0.0f, 1.0f) * static_cast<f32>(lnd.gridSize - 1u);
                    const u32 x0 = (std::min)(static_cast<u32>(fx), lnd.gridSize - 2u);
                    const f32 tx = fx - static_cast<f32>(x0);
                    const Vec4 s00 = lnd.splats[static_cast<usize>(z0) * lnd.gridSize + x0];
                    const Vec4 s10 = lnd.splats[static_cast<usize>(z0) * lnd.gridSize + x0 + 1u];
                    const Vec4 s01 = lnd.splats[static_cast<usize>(z0 + 1u) * lnd.gridSize + x0];
                    const Vec4 s11 = lnd.splats[static_cast<usize>(z0 + 1u) * lnd.gridSize + x0 + 1u];
                    auto lerp4 = [](const Vec4& a, const Vec4& b, f32 t) -> Vec4 {
                        return Vec4{ a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t };
                    };
                    const Vec4 sx0 = lerp4(s00, s10, tx);
                    const Vec4 sx1 = lerp4(s01, s11, tx);
                    sp = lerp4(sx0, sx1, tz);
                }
                const usize pIdx = (static_cast<usize>(y) * kHmRes + x) * 4u;
                splatRgba[pIdx + 0] = static_cast<u8>(std::clamp(sp.x, 0.0f, 1.0f) * 255.0f + 0.5f);
                splatRgba[pIdx + 1] = static_cast<u8>(std::clamp(sp.y, 0.0f, 1.0f) * 255.0f + 0.5f);
                splatRgba[pIdx + 2] = static_cast<u8>(std::clamp(sp.z, 0.0f, 1.0f) * 255.0f + 0.5f);
                splatRgba[pIdx + 3] = static_cast<u8>(std::clamp(sp.w, 0.0f, 1.0f) * 255.0f + 0.5f);
            }
        }

        // Build 6-level CDLOD quadtree (levels 0..5 = 1 + 4 + 16 + 64 + 256 + 1024 = 1,365 nodes) bottom-up
        constexpr u32 kTotalNodes = 1365u;
        std::vector<TerrainQuadNodeData> quadNodes(kTotalNodes);
        {
            constexpr u32 kLeafDim = 32u;
            constexpr u32 kLeafOff = 341u; // (32*32 - 1) / 3
            constexpr u32 kParentOff = 85u;
            const f32 leafW = lnd.worldWidth / static_cast<f32>(kLeafDim);
            const f32 leafD = lnd.worldDepth / static_cast<f32>(kLeafDim);
            for (u32 gz = 0; gz < kLeafDim; ++gz)
            {
                const u32 tz0 = gz * 16u;
                const u32 tz1 = (std::min)(tz0 + 16u, kHmRes - 1u);
                for (u32 gx = 0; gx < kLeafDim; ++gx)
                {
                    const u32 tx0 = gx * 16u;
                    const u32 tx1 = (std::min)(tx0 + 16u, kHmRes - 1u);
                    f32 minH = samples[static_cast<usize>(tz0) * kHmRes + tx0];
                    f32 maxH = minH;
                    for (u32 sz = tz0; sz <= tz1; ++sz)
                    {
                        for (u32 sx = tx0; sx <= tx1; ++sx)
                        {
                            const f32 hh = samples[static_cast<usize>(sz) * kHmRes + sx];
                            minH = (std::min)(minH, hh);
                            maxH = (std::max)(maxH, hh);
                        }
                    }
                    const u32 nodeIdx = kLeafOff + gz * kLeafDim + gx;
                    quadNodes[nodeIdx] = TerrainQuadNodeData{
                        -lnd.worldWidth * 0.5f + static_cast<f32>(gx) * leafW,
                        -lnd.worldDepth * 0.5f + static_cast<f32>(gz) * leafD,
                        leafW,
                        leafD,
                        minH,
                        maxH,
                        5u,
                        kParentOff + (gz / 2u) * 16u + (gx / 2u)
                    };
                }
            }
            for (i32 level = 4; level >= 0; --level)
            {
                const u32 dim = 1u << static_cast<u32>(level);
                const u32 lvlOff = (dim * dim - 1u) / 3u;
                const u32 childOff = ((dim * 2u) * (dim * 2u) - 1u) / 3u;
                const u32 parOff = (level > 0) ? (((dim / 2u) * (dim / 2u) - 1u) / 3u) : 0u;
                const f32 nodeW = lnd.worldWidth / static_cast<f32>(dim);
                const f32 nodeD = lnd.worldDepth / static_cast<f32>(dim);
                for (u32 gz = 0; gz < dim; ++gz)
                {
                    for (u32 gx = 0; gx < dim; ++gx)
                    {
                        const auto& c00 = quadNodes[childOff + (gz * 2u) * (dim * 2u) + (gx * 2u)];
                        const auto& c10 = quadNodes[childOff + (gz * 2u) * (dim * 2u) + (gx * 2u + 1u)];
                        const auto& c01 = quadNodes[childOff + (gz * 2u + 1u) * (dim * 2u) + (gx * 2u)];
                        const auto& c11 = quadNodes[childOff + (gz * 2u + 1u) * (dim * 2u) + (gx * 2u + 1u)];
                        const f32 minH = (std::min)({ c00.minY, c10.minY, c01.minY, c11.minY });
                        const f32 maxH = (std::max)({ c00.maxY, c10.maxY, c01.maxY, c11.maxY });
                        const u32 nodeIdx = lvlOff + gz * dim + gx;
                        quadNodes[nodeIdx] = TerrainQuadNodeData{
                            -lnd.worldWidth * 0.5f + static_cast<f32>(gx) * nodeW,
                            -lnd.worldDepth * 0.5f + static_cast<f32>(gz) * nodeD,
                            nodeW,
                            nodeD,
                            minH,
                            maxH,
                            static_cast<u32>(level),
                            (level > 0) ? (parOff + (gz / 2u) * (dim / 2u) + (gx / 2u)) : 0xFFFFFFFFu
                        };
                    }
                }
            }
        }

        const D3D12_RESOURCE_DESC desc = m_terrainHeightMap.native()->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
        UINT numRows = 0;
        UINT64 rowSize = 0;
        UINT64 totalBytes = 0;
        m_device.device()->GetCopyableFootprints(&desc, 0, 1, 0, &fp, &numRows, &rowSize, &totalBytes);

        D3D12_HEAP_PROPERTIES upHeap{ D3D12_HEAP_TYPE_UPLOAD };
        D3D12_RESOURCE_DESC upDesc{};
        upDesc.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
        upDesc.Width            = totalBytes;
        upDesc.Height           = 1;
        upDesc.DepthOrArraySize = 1;
        upDesc.MipLevels        = 1;
        upDesc.SampleDesc.Count = 1;
        upDesc.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

        rhi::ComPtr<ID3D12Resource> staging;
        rhi::checkHr(m_device.device()->CreateCommittedResource(
            &upHeap, D3D12_HEAP_FLAG_NONE, &upDesc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&staging)),
            "CreateTerrainHeightStaging");

        u8* mapped = nullptr;
        D3D12_RANGE emptyRange{ 0, 0 };
        rhi::checkHr(staging->Map(0, &emptyRange, reinterpret_cast<void**>(&mapped)), "MapTerrainHeightStaging");
        for (u32 y = 0; y < kHmRes; ++y)
        {
            const f32* src = samples.data() + static_cast<usize>(y) * kHmRes;
            u8* dst = mapped + fp.Offset + static_cast<usize>(y) * fp.Footprint.RowPitch;
            std::memcpy(dst, src, kHmRes * sizeof(f32));
        }
        staging->Unmap(0, nullptr);

        // Splat map staging
        rhi::ComPtr<ID3D12Resource> splatStaging;
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT spFp{};
        const bool uploadSplat = m_terrainSplatMap.isValid();
        if (uploadSplat)
        {
            const D3D12_RESOURCE_DESC spDesc = m_terrainSplatMap.native()->GetDesc();
            UINT spRows = 0; UINT64 spRowSz = 0; UINT64 spBytes = 0;
            m_device.device()->GetCopyableFootprints(&spDesc, 0, 1, 0, &spFp, &spRows, &spRowSz, &spBytes);
            upDesc.Width = spBytes;
            rhi::checkHr(m_device.device()->CreateCommittedResource(
                &upHeap, D3D12_HEAP_FLAG_NONE, &upDesc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&splatStaging)),
                "CreateTerrainSplatStaging");
            u8* spMapped = nullptr;
            rhi::checkHr(splatStaging->Map(0, &emptyRange, reinterpret_cast<void**>(&spMapped)), "MapTerrainSplatStaging");
            for (u32 y = 0; y < kHmRes; ++y)
            {
                const u8* src = splatRgba.data() + static_cast<usize>(y) * kHmRes * 4u;
                u8* dst = spMapped + spFp.Offset + static_cast<usize>(y) * spFp.Footprint.RowPitch;
                std::memcpy(dst, src, kHmRes * 4u);
            }
            splatStaging->Unmap(0, nullptr);
        }

        // Quadtree nodes staging
        rhi::ComPtr<ID3D12Resource> nodesStaging;
        const u64 nodesBytes = quadNodes.size() * sizeof(TerrainQuadNodeData);
        if (m_terrainNodesBuf)
        {
            upDesc.Width = nodesBytes;
            rhi::checkHr(m_device.device()->CreateCommittedResource(
                &upHeap, D3D12_HEAP_FLAG_NONE, &upDesc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&nodesStaging)),
                "CreateTerrainNodesStaging");
            void* nMapped = nullptr;
            rhi::checkHr(nodesStaging->Map(0, &emptyRange, &nMapped), "MapTerrainNodesStaging");
            std::memcpy(nMapped, quadNodes.data(), nodesBytes);
            nodesStaging->Unmap(0, nullptr);
        }

        const D3D12_RESOURCE_STATES prevState   = m_terrainHeightMap.state();
        const D3D12_RESOURCE_STATES prevSpState = m_terrainSplatMap.state();
        const D3D12_RESOURCE_STATES prevNState  = m_terrainNodesState;
        m_device.executeImmediate([&](ID3D12GraphicsCommandList* immCmd) {
            std::vector<D3D12_RESOURCE_BARRIER> preB;
            auto pushB = [&](ID3D12Resource* r, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
                if (before == after) return;
                D3D12_RESOURCE_BARRIER b{};
                b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                b.Transition.pResource   = r;
                b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                b.Transition.StateBefore = before;
                b.Transition.StateAfter  = after;
                preB.push_back(b);
            };
            pushB(m_terrainHeightMap.native(), prevState, D3D12_RESOURCE_STATE_COPY_DEST);
            if (uploadSplat) pushB(m_terrainSplatMap.native(), prevSpState, D3D12_RESOURCE_STATE_COPY_DEST);
            if (nodesStaging) pushB(m_terrainNodesBuf.Get(), prevNState, D3D12_RESOURCE_STATE_COPY_DEST);
            if (!preB.empty()) immCmd->ResourceBarrier(static_cast<UINT>(preB.size()), preB.data());

            D3D12_TEXTURE_COPY_LOCATION dstLoc{};
            dstLoc.pResource        = m_terrainHeightMap.native();
            dstLoc.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            dstLoc.SubresourceIndex = 0;
            D3D12_TEXTURE_COPY_LOCATION srcLoc{};
            srcLoc.pResource       = staging.Get();
            srcLoc.Type            = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            srcLoc.PlacedFootprint = fp;
            immCmd->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);

            if (uploadSplat)
            {
                D3D12_TEXTURE_COPY_LOCATION sd{}; sd.pResource = m_terrainSplatMap.native(); sd.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                D3D12_TEXTURE_COPY_LOCATION ss{}; ss.pResource = splatStaging.Get(); ss.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; ss.PlacedFootprint = spFp;
                immCmd->CopyTextureRegion(&sd, 0, 0, 0, &ss, nullptr);
            }
            if (nodesStaging)
            {
                immCmd->CopyBufferRegion(m_terrainNodesBuf.Get(), 0, nodesStaging.Get(), 0, nodesBytes);
            }

            std::vector<D3D12_RESOURCE_BARRIER> postB;
            auto pushPost = [&](ID3D12Resource* r, D3D12_RESOURCE_STATES after) {
                D3D12_RESOURCE_BARRIER b{};
                b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                b.Transition.pResource   = r;
                b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
                b.Transition.StateAfter  = after;
                postB.push_back(b);
            };
            pushPost(m_terrainHeightMap.native(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            if (uploadSplat) pushPost(m_terrainSplatMap.native(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            if (nodesStaging) pushPost(m_terrainNodesBuf.Get(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            immCmd->ResourceBarrier(static_cast<UINT>(postB.size()), postB.data());
        });
        m_terrainHeightMap.state() = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        if (uploadSplat) m_terrainSplatMap.state() = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        if (nodesStaging) m_terrainNodesState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        m_terrainNodeCount  = kTotalNodes;
        m_terrainHeightHash = h;
        m_vtCacheValid      = false;
        m_vsmCacheValid     = false;
    }

    void SceneRenderer::createRenderTargets(u32 width, u32 height)
    {
        width  = (std::max)(width, 1u);
        height = (std::max)(height, 1u);

        m_hdrColor = rhi::GpuTexture::createRenderTarget(
            m_device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.05f, 0.06f, 0.08f, 500.0f }, false, L"Acheron_HdrColor");
        m_opaqueSceneCopy = rhi::GpuTexture::createRenderTarget(
            m_device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.05f, 0.06f, 0.08f, 500.0f }, true, L"Acheron_OpaqueSceneCopy");
        m_sssScratch = rhi::GpuTexture::createRenderTarget(
            m_device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.05f, 0.06f, 0.08f, 1.0f }, true, L"Acheron_SssBokehScratch");

        m_gbufAlbedoMetal = rhi::GpuTexture::createRenderTarget(
            m_device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 0.0f }, true, L"Acheron_GBufAlbedoMetal");
        m_gbufNormalRough = rhi::GpuTexture::createRenderTarget(
            m_device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 1.0f, 0.0f, 1.0f }, true, L"Acheron_GBufNormalRough");
        m_gbufEmissiveAo = rhi::GpuTexture::createRenderTarget(
            m_device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 1.0f }, true, L"Acheron_GBufEmissiveAo");
        m_gbufSurfaceMeta = rhi::GpuTexture::createRenderTarget(
            m_device, width, height, DXGI_FORMAT_R8G8B8A8_UNORM,
            { 0.0f, 0.0f, 0.0f, 0.0f }, true, L"Acheron_GBufSurfaceMeta");
        m_gbufVelocity = rhi::GpuTexture::createRenderTarget(
            m_device, width, height, DXGI_FORMAT_R16G16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 0.0f }, true, L"Acheron_GBufVelocity");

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
        m_rtGiHistory = rhi::GpuTexture::createRenderTarget(
            m_device, halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 1.0f, 1.0f, 1.0f, 0.0f }, true, L"Acheron_RtGiHistory");

        m_rtReflA = rhi::GpuTexture::createRenderTarget(
            m_device, halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 0.0f }, true, L"Acheron_RtReflA");
        m_rtReflB = rhi::GpuTexture::createRenderTarget(
            m_device, halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 0.0f }, true, L"Acheron_RtReflB");
        m_rtReflHistory = rhi::GpuTexture::createRenderTarget(
            m_device, halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 0.0f }, true, L"Acheron_RtReflHistory");
        m_rtBounceA = rhi::GpuTexture::createRenderTarget(
            m_device, halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 0.0f }, true, L"Acheron_RtBounceA");
        m_rtBounceB = rhi::GpuTexture::createRenderTarget(
            m_device, halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 0.0f }, true, L"Acheron_RtBounceB");
        m_rtBounceHistory = rhi::GpuTexture::createRenderTarget(
            m_device, halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 0.0f }, true, L"Acheron_RtBounceHistory");
        m_rtHistoryValid = false;

        m_volFogA = rhi::GpuTexture::createRenderTarget(
            m_device, halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 1.0f }, true, L"Acheron_VolFogA");
        m_volFogB = rhi::GpuTexture::createRenderTarget(
            m_device, halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 1.0f }, true, L"Acheron_VolFogB");

        const auto dispExt = m_swapChain.extent();
        const u32 dispW = (std::max)(dispExt.width, width);
        const u32 dispH = (std::max)(dispExt.height, height);

        m_taaHistoryA = rhi::GpuTexture::createRenderTarget(
            m_device, dispW, dispH, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.05f, 0.06f, 0.08f, 1.0f }, true, L"Acheron_TaaHistA");
        m_taaHistoryB = rhi::GpuTexture::createRenderTarget(
            m_device, dispW, dispH, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.05f, 0.06f, 0.08f, 1.0f }, true, L"Acheron_TaaHistB");
        m_taaHistoryValid = false;

        m_ssaoRaw = rhi::GpuTexture::createRenderTarget(
            m_device, halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 1.0f, 0.0f, 1.0f }, true, L"Acheron_SsaoRaw");
        m_ssaoBlur = rhi::GpuTexture::createRenderTarget(
            m_device, halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 1.0f, 0.0f, 1.0f }, true, L"Acheron_SsaoBlur");
        if (m_device.adapterInfo().supportsVrsTier2)
        {
            const u32 tileSz = (std::max)(m_device.adapterInfo().vrsTileSize, 4u);
            const u32 vrsW   = (width  + tileSz - 1u) / tileSz;
            const u32 vrsH   = (height + tileSz - 1u) / tileSz;
            m_vrsImage = rhi::GpuTexture::createStorage2D(
                m_device, vrsW, vrsH, DXGI_FORMAT_R8_UINT, L"Acheron_VrsImage");
        }
        m_ssgiRaw = rhi::GpuTexture::createRenderTarget(
            m_device, halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 1.0f }, true, L"Acheron_SsgiRaw");
        m_ssgiBlur = rhi::GpuTexture::createRenderTarget(
            m_device, halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 1.0f }, true, L"Acheron_SsgiBlur");

        m_bloomA = rhi::GpuTexture::createRenderTarget(
            m_device, (std::max)(dispW / 2u, 1u), (std::max)(dispH / 2u, 1u), DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0, 0, 0, 1 }, true, L"Acheron_BloomA");
        m_bloomB = rhi::GpuTexture::createRenderTarget(
            m_device, (std::max)(dispW / 2u, 1u), (std::max)(dispH / 2u, 1u), DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0, 0, 0, 1 }, true, L"Acheron_BloomB");

        m_ssrTex = rhi::GpuTexture::createRenderTarget(
            m_device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0, 0, 0, 0 }, true, L"Acheron_SsrReflections");
        m_oitAccum = rhi::GpuTexture::createRenderTarget(
            m_device, width, height, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 0.0f }, false, L"Acheron_OitAccum");
        m_oitReveal = rhi::GpuTexture::createRenderTarget(
            m_device, width, height, DXGI_FORMAT_R16_FLOAT,
            { 1.0f, 1.0f, 1.0f, 1.0f }, false, L"Acheron_OitReveal");

        for (u32 mip = 0; mip < 5; ++mip)
        {
            const u32 bw = (std::max)(2u, dispW >> (mip + 1u));
            const u32 bh = (std::max)(2u, dispH >> (mip + 1u));
            m_bloomDown[mip] = rhi::GpuTexture::createRenderTarget(
                m_device, bw, bh, DXGI_FORMAT_R16G16B16A16_FLOAT,
                { 0.0f, 0.0f, 0.0f, 1.0f }, true, L"Acheron_BloomDown");
            if (mip < 4u)
            {
                m_bloomUp[mip] = rhi::GpuTexture::createRenderTarget(
                    m_device, bw, bh, DXGI_FORMAT_R16G16B16A16_FLOAT,
                    { 0.0f, 0.0f, 0.0f, 1.0f }, true, L"Acheron_BloomUp");
            }
        }

        const u32 mip0W = (std::max)(1u, width / 2u);
        const u32 mip0H = (std::max)(1u, height / 2u);
        for (u32 mip = 0; mip < 5; ++mip)
        {
            const u32 mw = (std::max)(1u, mip0W >> mip);
            const u32 mh = (std::max)(1u, mip0H >> mip);
            m_hizMips[mip] = rhi::GpuTexture::createRenderTarget(
                m_device, mw, mh, DXGI_FORMAT_R32_FLOAT,
                { 1.0f, 1.0f, 1.0f, 1.0f }, true, L"Acheron_HiZMip");
        }
        m_cloudA = rhi::GpuTexture::createRenderTarget(
            m_device, halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 1.0f }, true, L"Acheron_CloudsA");
        m_cloudB = rhi::GpuTexture::createRenderTarget(
            m_device, halfW, halfH, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 1.0f }, true, L"Acheron_CloudsB");
        const u32 mbTileW = (std::max)(1u, (dispW + 15u) / 16u);
        const u32 mbTileH = (std::max)(1u, (dispH + 15u) / 16u);
        m_motionTileMax = rhi::GpuTexture::createRenderTarget(
            m_device, mbTileW, mbTileH, DXGI_FORMAT_R16G16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 0.0f }, true, L"Acheron_MotionTileMax");
        m_motionNeighborMax = rhi::GpuTexture::createRenderTarget(
            m_device, mbTileW, mbTileH, DXGI_FORMAT_R16G16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 0.0f }, true, L"Acheron_MotionNeighborMax");
        m_motionBlurOut = rhi::GpuTexture::createRenderTarget(
            m_device, dispW, dispH, DXGI_FORMAT_R16G16B16A16_FLOAT,
            { 0.0f, 0.0f, 0.0f, 1.0f }, true, L"Acheron_MotionBlurOut");
        m_hizHistoryValid   = false;
        m_cloudHistoryValid = false;
        m_froxelHistoryValid = false;

        // Acheron 27.0 — Screen-sized 64-bit Visibility Buffer & 8x8 Active Tile List
        auto makeScreenUavBuf = [&](u64 byteSize, std::wstring_view dbgName) {
            D3D12_HEAP_PROPERTIES hp{ D3D12_HEAP_TYPE_DEFAULT };
            D3D12_RESOURCE_DESC rd{};
            rd.Dimension        = D3D12_RESOURCE_DIMENSION_BUFFER;
            rd.Width            = (std::max)(byteSize, 256ull);
            rd.Height           = 1;
            rd.DepthOrArraySize = 1;
            rd.MipLevels        = 1;
            rd.SampleDesc.Count = 1;
            rd.Layout           = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            rd.Flags            = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            rhi::ComPtr<ID3D12Resource> res;
            rhi::checkHr(m_device.device()->CreateCommittedResource(
                &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&res)),
                "CreateCommittedResource VisScreenBuf");
            res->SetName(std::wstring(dbgName).c_str());
            return res;
        };
        const u64 visBufBytes = static_cast<u64>(width) * static_cast<u64>(height) * sizeof(u64);
        const u32 tilesX = (width  + 7u) / 8u;
        const u32 tilesY = (height + 7u) / 8u;
        const u64 visTilesBytes = static_cast<u64>(tilesX) * static_cast<u64>(tilesY) * sizeof(u32);
        m_visBuffer         = makeScreenUavBuf(visBufBytes, L"Acheron_VisBuffer64");
        m_visActiveTilesBuf = makeScreenUavBuf(visTilesBytes, L"Acheron_VisActiveTiles");
        m_visBufferState      = D3D12_RESOURCE_STATE_COMMON;
        m_visActiveTilesState = D3D12_RESOURCE_STATE_COMMON;
    }

    void SceneRenderer::syncVisGeometryPool(const std::vector<const Mesh*>& meshesNeeded)
    {
        bool dirty = false;
        for (const Mesh* m : meshesNeeded)
        {
            if (m && m->hasMeshlets() && m_visMeshMap.find(m) == m_visMeshMap.end())
            {
                m_visMeshOrder.push_back(m);
                m_visMeshMap.emplace(m, VisMeshSlice{});
                dirty = true;
            }
        }
        if (!dirty || m_visMeshOrder.empty()) return;

        if (m_frameIndex > 0u && m_visVertexPool.isValid())
        {
            m_cmdCtx.waitForAllFrames();
            m_device.waitForGpuIdle();
        }

        std::vector<Vertex>             allVerts;
        std::vector<GpuMeshlet>         allMeshlets;
        std::vector<GpuMeshletCullData> allCull;
        std::vector<u32>                allVertIndices;
        std::vector<u32>                allTriPacked;

        for (const Mesh* m : m_visMeshOrder)
        {
            const u32 vertexBase   = static_cast<u32>(allVerts.size());
            const u32 vertIdxBase  = static_cast<u32>(allVertIndices.size());
            const u32 triBase      = static_cast<u32>(allTriPacked.size());
            const u32 firstMeshlet = static_cast<u32>(allMeshlets.size());

            allVerts.insert(allVerts.end(), m->vertices().begin(), m->vertices().end());
            allVerts.insert(allVerts.end(), m->extraLodVertices().begin(), m->extraLodVertices().end());

            for (const u32 vi : m->meshletVertices())
                allVertIndices.push_back(vi + vertexBase);
            allTriPacked.insert(allTriPacked.end(), m->meshletTriangles().begin(), m->meshletTriangles().end());

            for (GpuMeshlet gm : m->meshlets())
            {
                gm.vertexOffset   += vertIdxBase;
                gm.triangleOffset += triBase;
                allMeshlets.push_back(gm);
            }
            allCull.insert(allCull.end(), m->meshletCullData().begin(), m->meshletCullData().end());

            m_visMeshMap[m] = VisMeshSlice{
                .firstMeshlet = firstMeshlet,
                .meshletCount = m->meshletCount(),
                .vertexBase   = vertexBase
            };
        }

        if (allVerts.empty() || allMeshlets.empty() || allVertIndices.empty() || allTriPacked.empty())
            return;

        constexpr D3D12_RESOURCE_STATES kPoolState =
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        m_visVertexPool.createStatic(m_device, allVerts.data(), allVerts.size() * sizeof(Vertex), kPoolState, L"Vis_VertexPool");
        m_visMeshletPool.createStatic(m_device, allMeshlets.data(), allMeshlets.size() * sizeof(GpuMeshlet), kPoolState, L"Vis_MeshletPool");
        m_visMeshletCullPool.createStatic(m_device, allCull.data(), allCull.size() * sizeof(GpuMeshletCullData), kPoolState, L"Vis_MeshletCullPool");
        m_visMeshletVertPool.createStatic(m_device, allVertIndices.data(), allVertIndices.size() * sizeof(u32), kPoolState, L"Vis_MeshletVertPool");
        m_visMeshletTriPool.createStatic(m_device, allTriPacked.data(), allTriPacked.size() * sizeof(u32), kPoolState, L"Vis_MeshletTriPool");
    }

    void SceneRenderer::rebuildGrassBladeBuffer(const Scene& scene)
    {
        m_grassBufferDirty = false;
        m_grassBladeCount  = 0;
        const auto& lnd = scene.landscape();
        if (!lnd.active || lnd.heights.empty()) return;

        std::vector<GpuGrassBlade> blades;
        blades.reserve(128500);
        const f32 waterY = scene.environment().waterLevel;
        u32 seed = 0xA7C3E91Du;
        auto nextRand = [&]() -> f32 {
            seed = seed * 1664525u + 1013904223u;
            return static_cast<f32>(seed & 0xFFFFu) / 65535.0f;
        };

        // Scatter up to 128,000 dense organic clumped meadow tufts culled GPU-indirect in CSGrassCull
        const f32 halfW = lnd.worldWidth * 0.45f;
        const f32 halfD = lnd.worldDepth * 0.45f;
        for (u32 attempt = 0; attempt < 92000 && blades.size() < 128000; ++attempt)
        {
            const f32 cx = (nextRand() * 2.0f - 1.0f) * halfW;
            const f32 cz = (nextRand() * 2.0f - 1.0f) * halfD;
            const f32 cy = lnd.sampleHeight(cx, cz);
            if (cy < waterY + 0.35f || cy > 9.5f) continue;

            const Vec3 cn = lnd.sampleNormal(cx, cz);
            if (cn.y < 0.78f) continue;

            // Sample splat weights from grid cell to grow grass ONLY on meadow splat (not courtyard cobble!)
            const f32 u = (cx / lnd.worldWidth + 0.5f) * static_cast<f32>(lnd.gridSize - 1);
            const f32 v = (cz / lnd.worldDepth + 0.5f) * static_cast<f32>(lnd.gridSize - 1);
            const u32 gx = static_cast<u32>(std::clamp(u, 0.0f, static_cast<f32>(lnd.gridSize - 1)));
            const u32 gz = static_cast<u32>(std::clamp(v, 0.0f, static_cast<f32>(lnd.gridSize - 1)));
            const Vec4 splat = lnd.splats[gz * lnd.gridSize + gx];
            if (splat.x < 0.50f || splat.y > 0.28f) continue;

            const f32 tuftTint = nextRand();
            const f32 tuftHeightBias = 0.75f + nextRand() * 0.55f;
            const f32 patchWave = 0.5f + 0.5f * std::sin(cx * 0.19f + cz * 0.13f) * std::cos(cx * 0.11f - cz * 0.21f);
            u32 species = 0u;
            const f32 spRoll = nextRand();
            if (cy < waterY + 1.35f)
                species = (spRoll < 0.42f) ? 3u : ((spRoll < 0.65f) ? 2u : 0u);
            else if (cn.y < 0.90f)
                species = (spRoll < 0.24f) ? 2u : 0u;
            else if (patchWave > 0.68f && spRoll < 0.36f)
                species = 1u;
            else if (spRoll < 0.07f)
                species = 2u;

            const u32 bladesInTuft = (species == 2u) ? (3u + (seed % 2u)) : (4u + (seed % 3u));
            for (u32 ti = 0; ti < bladesInTuft && blades.size() < 128000; ++ti)
            {
                const f32 ang = nextRand() * kTwoPi;
                const f32 rad = 0.08f + nextRand() * 0.36f;
                const f32 wx  = cx + std::cos(ang) * rad;
                const f32 wz  = cz + std::sin(ang) * rad;
                const f32 wy  = lnd.sampleHeight(wx, wz);
                if (wy < waterY + 0.30f) continue;

                const f32 heightMult = (species == 3u) ? 1.48f : ((species == 2u) ? 1.15f : 1.0f);
                const f32 localVar   = std::clamp(tuftTint * 0.70f + nextRand() * 0.28f, 0.0f, 0.98f);
                GpuGrassBlade b{};
                b.posAndHeight = { wx, wy - 0.025f, wz, (0.34f + nextRand() * 0.48f) * tuftHeightBias * heightMult };
                b.dirAndTint   = {
                    ang + (nextRand() - 0.5f) * 0.7f,
                    0.060f + nextRand() * 0.045f,
                    (species == 2u) ? (0.48f + nextRand() * 0.24f) : (0.18f + nextRand() * 0.30f),
                    (static_cast<f32>(species) + localVar) * 0.25f
                };
                blades.push_back(b);
            }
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

        // Dynamic-resolution / frame-pacing governor
        if (elapsedTime > 0.0f) m_governor.update(elapsedTime * 1000.0f);

        // Acheron 12.0: frame-graph ordered GPU timestamp slots
        for (const u32 passIdx : m_passOrder)
            m_gpuTimestamps.beginPass(m_frameGraph.passes()[passIdx].name);

        // Acheron 12.0: virtual-texture feedback keeps frame-graph resource pages resident
        std::vector<TexturePageCoord> vtFeedback;
        for (u32 ri = 0; ri < static_cast<u32>(m_frameGraph.resources().size()); ++ri)
            vtFeedback.push_back(TexturePageCoord{ ri, 0u, 0, 0 });
        m_vtFeedback.process(vtFeedback, 4096u);

        // Acheron 12.0: virtual shadow map requests the full light-space atlas
        m_vsm.requestRect(0.0f, 0.0f, 1.0f, 1.0f);

        // Dynamic RenderScale Upscaling (rebuild internal 3D targets before opening frame command list)
        const Extent2u swapExt = m_swapChain.extent();
        const f32 desiredScale = m_settings.dynamicResolution
            ? std::clamp(m_governor.resolutionScale(), 0.50f, 1.0f)
            : std::clamp(m_settings.renderScale, 0.50f, 1.0f);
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

        if (m_settings.colorGradingPreset != m_appliedLutPreset &&
            m_settings.colorGradingPreset != ColorGradingPreset::CustomCube)
        {
            bakeColorGradingPreset(m_settings.colorGradingPreset, false);
        }
        if (m_settings.colorGradingTargetPreset != m_appliedTargetLutPreset &&
            m_settings.colorGradingTargetPreset != ColorGradingPreset::CustomCube)
        {
            bakeColorGradingPreset(m_settings.colorGradingTargetPreset, true);
        }
        syncTerrainHeightfield(scene);

        const u32 frameSlot = m_frameIndex % kFramesInFlight;
        ++m_frameIndex;

        m_cmdCtx.beginFrame(frameSlot);
        m_uploadRing.resetFrame(frameSlot);

        u32 readbackGpuVisible = 0, readbackGpuFrustumCulled = 0, readbackGpuHiZOccluded = 0;
        if (m_hasCullReadback[frameSlot] && m_cullCountersReadback[frameSlot])
        {
            const D3D12_RANGE readRange{ 0, 16 };
            const u32* ptr = nullptr;
            if (SUCCEEDED(m_cullCountersReadback[frameSlot]->Map(0, &readRange, reinterpret_cast<void**>(const_cast<u32**>(&ptr)))) && ptr)
            {
                readbackGpuVisible       = ptr[0];
                readbackGpuFrustumCulled = ptr[1];
                readbackGpuHiZOccluded   = ptr[2];
                const D3D12_RANGE writeEmpty{ 0, 0 };
                m_cullCountersReadback[frameSlot]->Unmap(0, &writeEmpty);
            }
        }

        u32 rbMeshletsTotal = 0, rbMeshletsVisible = 0, rbMeshletsLodCull = 0;
        u32 rbMeshletsFrustCull = 0, rbMeshletsConeCull = 0, rbMeshletsHiZCull = 0, rbMeshletTris = 0;
        if (m_hasMeshletStatsReadback[frameSlot] && m_meshletStatsReadback[frameSlot])
        {
            const D3D12_RANGE readRange{ 0, 32 };
            const u32* mptr = nullptr;
            if (SUCCEEDED(m_meshletStatsReadback[frameSlot]->Map(0, &readRange, reinterpret_cast<void**>(const_cast<u32**>(&mptr)))) && mptr)
            {
                rbMeshletsTotal     = mptr[0];
                rbMeshletsVisible   = mptr[1];
                rbMeshletsLodCull   = mptr[2];
                rbMeshletsFrustCull = mptr[3];
                rbMeshletsConeCull  = mptr[4];
                rbMeshletsHiZCull   = mptr[5];
                rbMeshletTris       = mptr[6];
                const D3D12_RANGE writeEmpty{ 0, 0 };
                m_meshletStatsReadback[frameSlot]->Unmap(0, &writeEmpty);
            }
        }

        u32 rbTerrainVisible = 0, rbTerrainShadow = 0, rbTerrainFrustCull = 0, rbTerrainHizCull = 0;
        if (m_hasTerrainStatsReadback[frameSlot] && m_terrainStatsReadback[frameSlot])
        {
            const D3D12_RANGE readRange{ 0, 16 };
            const u32* tptr = nullptr;
            if (SUCCEEDED(m_terrainStatsReadback[frameSlot]->Map(0, &readRange, reinterpret_cast<void**>(const_cast<u32**>(&tptr)))) && tptr)
            {
                rbTerrainVisible   = tptr[0];
                rbTerrainShadow    = tptr[1];
                rbTerrainFrustCull = tptr[2];
                rbTerrainHizCull   = tptr[3];
                const D3D12_RANGE writeEmpty{ 0, 0 };
                m_terrainStatsReadback[frameSlot]->Unmap(0, &writeEmpty);
            }
        }

        // Acheron 27.0 — Visibility Buffer GPU Telemetry Readback (frame N - kFramesInFlight)
        u32 rbVisTotalClusters = 0, rbVisSwClusters = 0, rbVisHwClusters = 0;
        u32 rbVisSwTris = 0, rbVisHwTris = 0, rbVisShadedTiles = 0, rbVisSwPx = 0;
        if (m_hasVisStatsReadback[frameSlot] && m_visStatsReadback[frameSlot])
        {
            const D3D12_RANGE readRange{ 0, 32 };
            const u32* vptr = nullptr;
            if (SUCCEEDED(m_visStatsReadback[frameSlot]->Map(0, &readRange, reinterpret_cast<void**>(const_cast<u32**>(&vptr)))) && vptr)
            {
                rbVisTotalClusters = vptr[0];
                rbVisSwClusters    = vptr[1];
                rbVisHwClusters    = vptr[2];
                rbVisSwTris        = vptr[3];
                rbVisHwTris        = vptr[4];
                rbVisShadedTiles   = vptr[5];
                rbVisSwPx          = vptr[6];
                const D3D12_RANGE writeEmpty{ 0, 0 };
                m_visStatsReadback[frameSlot]->Unmap(0, &writeEmpty);
            }
        }

        ID3D12GraphicsCommandList* cmd = m_cmdCtx.cmdList();
        const Extent2u vpExt = m_hdrColor.extent(); // Internal 3D resolution (scaled by RenderScale)
        const auto& env = scene.environment();
        const auto& reg = scene.registry();
        const Vec3 sunDir = env.sunDirection();
        const f32  nightWeight = std::clamp((0.08f - sunDir.y) / 0.22f, 0.0f, 1.0f);
        const Vec3 moonDir     = Vec3{ -sunDir.x, -sunDir.y, (std::max)(sunDir.z, 0.35f) }.normalized();
        const bool useMoonLight = (sunDir.y < 0.0f) && (moonDir.y > 0.02f);
        const Vec3 activeLightDir = useMoonLight ? moonDir : sunDir;
        const f32  twilightSunFade  = std::clamp(sunDir.y * 8.0f, 0.0f, 1.0f);
        const f32  twilightMoonFade = std::clamp(moonDir.y * 5.0f, 0.0f, 1.0f);
        const Vec3 activeLightColor = useMoonLight ? Vec3{ 0.54f, 0.70f, 1.00f } : env.sunColor;
        const f32  activeLightInt   = useMoonLight ? (0.90f * twilightMoonFade) : (env.sunIntensity * twilightSunFade);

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

        const bool useAsyncCompute = m_settings.asyncComputeEnabled && m_cmdCtx.hasAsyncCompute();

        // =====================================================================
        // PASS 0.1: Physical Multi-Scattering Sky Atmosphere LUTs (Transmittance + Sky-View)
        // =====================================================================
        if (m_settings.physicalAtmosphereEnabled && m_atmoTransmittancePso && m_atmoSkyViewPso)
        {
            const bool scaleChanged = std::abs(m_settings.atmosphereRayleighScale - m_lastRayleighScale) > 1e-3f ||
                                      std::abs(m_settings.atmosphereMieScale - m_lastMieScale) > 1e-3f;
            if (scaleChanged)
            {
                m_atmoTransmittanceDirty = true;
                m_lastRayleighScale = m_settings.atmosphereRayleighScale;
                m_lastMieScale      = m_settings.atmosphereMieScale;
            }
        }

        if (!useAsyncCompute && m_settings.physicalAtmosphereEnabled && m_atmoTransmittancePso && m_atmoSkyViewPso)
        {
            m_cmdCtx.beginGpuPass("AtmosphereLUTs");
            cmd->SetComputeRootSignature(m_atmoLutRS.Get());

            const bool lowLightOrStylized = (sunDir.y < 0.08f) || (env.sunIntensity < 1.2f);
            const f32 artisticBlend = lowLightOrStylized ? 0.45f : 0.14f;

            AtmoCBData acb{};
            acb.sunDirAndInt      = Vec4(sunDir, env.sunIntensity);
            acb.sunColorAndTime   = Vec4(env.sunColor, elapsedTime);
            acb.zenithAndRayleigh = Vec4(env.skyZenith, m_settings.atmosphereRayleighScale);
            acb.horizonAndMie     = Vec4(env.skyHorizon, m_settings.atmosphereMieScale);
            acb.groundAndCamY     = Vec4(env.groundBounce, (std::max)(0.05f, camera.position.y * 0.001f + 0.08f));
            acb.invViewProj       = (camera.view * camera.proj).inverse();
            acb.camPosAndMaxDist  = Vec4(camera.position, 400.0f);

            if (m_atmoAerialLut.isValid())
                m_cmdCtx.transition(m_atmoAerialLut.native(), m_atmoAerialLut.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

            if (m_atmoTransmittanceDirty)
            {
                acb.dims = Vec4(256.0f, 64.0f, artisticBlend, 0.0f);
                const auto trCb = m_uploadRing.allocateConstant(frameSlot, acb);
                m_cmdCtx.transition(m_atmoSkyViewLut.native(), m_atmoSkyViewLut.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.transition(m_atmoTransmittanceLut.native(), m_atmoTransmittanceLut.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                m_cmdCtx.flushBarriers();

                cmd->SetPipelineState(m_atmoTransmittancePso.Get());
                cmd->SetComputeRootConstantBufferView(0, trCb.gpuAddress);
                cmd->SetComputeRootDescriptorTable(1, m_atmoSkyViewLut.srv().gpu); // keep t0 bound cleanly for GBV
                cmd->SetComputeRootDescriptorTable(2, m_atmoTransmittanceLut.uav().gpu);
                if (m_atmoAerialLut.isValid())
                    cmd->SetComputeRootDescriptorTable(3, m_atmoAerialLut.uav().gpu);
                cmd->Dispatch(256 / 8, 64 / 8, 1);

                m_atmoTransmittanceDirty = false;
            }

            m_cmdCtx.transition(m_atmoTransmittanceLut.native(), m_atmoTransmittanceLut.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_atmoSkyViewLut.native(), m_atmoSkyViewLut.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            acb.dims = Vec4(192.0f, 108.0f, artisticBlend, 0.0f);
            const auto svCb = m_uploadRing.allocateConstant(frameSlot, acb);
            cmd->SetPipelineState(m_atmoSkyViewPso.Get());
            cmd->SetComputeRootConstantBufferView(0, svCb.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, m_atmoTransmittanceLut.srv().gpu);
            cmd->SetComputeRootDescriptorTable(2, m_atmoSkyViewLut.uav().gpu);
            if (m_atmoAerialLut.isValid())
                cmd->SetComputeRootDescriptorTable(3, m_atmoAerialLut.uav().gpu);
            cmd->Dispatch(192 / 8, (108 + 7) / 8, 1);

            // Acheron 20.0 — 3D Frustum Aerial Perspective Volume LUT (32x32x32)
            if (m_settings.aerialPerspectiveLutEnabled && m_atmoAerialPso && m_atmoAerialLut.isValid())
            {
                acb.dims = Vec4(32.0f, 32.0f, 32.0f, artisticBlend);
                const auto aeCb = m_uploadRing.allocateConstant(frameSlot, acb);
                cmd->SetPipelineState(m_atmoAerialPso.Get());
                cmd->SetComputeRootConstantBufferView(0, aeCb.gpuAddress);
                cmd->SetComputeRootDescriptorTable(1, m_atmoTransmittanceLut.srv().gpu);
                cmd->SetComputeRootDescriptorTable(2, m_atmoSkyViewLut.uav().gpu);
                cmd->SetComputeRootDescriptorTable(3, m_atmoAerialLut.uav().gpu);
                cmd->Dispatch(32 / 8, 32 / 8, 32 / 4);
            }

            m_cmdCtx.transition(m_atmoSkyViewLut.native(), m_atmoSkyViewLut.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            if (m_atmoAerialLut.isValid())
                m_cmdCtx.transition(m_atmoAerialLut.native(), m_atmoAerialLut.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();
        }
        else if (!useAsyncCompute)
        {
            m_cmdCtx.transition(m_atmoTransmittanceLut.native(), m_atmoTransmittanceLut.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_atmoSkyViewLut.native(), m_atmoSkyViewLut.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            if (m_atmoAerialLut.isValid())
                m_cmdCtx.transition(m_atmoAerialLut.native(), m_atmoAerialLut.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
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

        // Halton(2,3) 16-phase sub-pixel projection jitter for Temporal Anti-Aliasing & TSR Upscaling
        const Mat4 unjitteredViewProj = camera.view * camera.proj;
        Mat4 activeProj = camera.proj;
        f32 jitterPxX = 0.0f;
        f32 jitterPxY = 0.0f;
        if (m_settings.taaEnabled && vpExt.width > 0 && vpExt.height > 0)
        {
            const u32 jIdx = m_frameIndex & 15u;
            jitterPxX = kHalton2[jIdx] - 0.5f;
            jitterPxY = kHalton3[jIdx] - 0.5f;
            activeProj.m._31 += jitterPxX * 2.0f / static_cast<f32>(vpExt.width);
            activeProj.m._32 += jitterPxY * -2.0f / static_cast<f32>(vpExt.height);
        }
        const Mat4 viewProj = camera.view * activeProj;
        const Frustum frustum = Frustum::fromViewProj(unjitteredViewProj);

        // =====================================================================
        // PASS 0.3: Coherent 2D Advected World Wind Field (Grass, Foliage, Hair)
        // =====================================================================
        {
            WindFieldCBData wcb{};
            wcb.centerAndExtent = Vec4(m_snowTrailCenterXZ.x, m_snowTrailCenterXZ.y, 80.0f, elapsedTime);
            const f32 wLen = std::sqrt(env.windDirectionXZ.x * env.windDirectionXZ.x + env.windDirectionXZ.y * env.windDirectionXZ.y);
            const f32 wx = (wLen > 1e-4f) ? (env.windDirectionXZ.x / wLen) : 0.86f;
            const f32 wz = (wLen > 1e-4f) ? (env.windDirectionXZ.y / wLen) : 0.51f;

            u32 impCount = 0;
            for (const auto& imp : scene.windImpulses())
            {
                if (impCount >= 8u) break;
                wcb.impulses[impCount++] = Vec4(imp.position.x, imp.position.z, imp.radius, imp.strength * std::clamp(imp.ttl * 2.2f, 0.0f, 1.0f));
            }
            reg.each<ecs::TransformComponent, ecs::WindZoneComponent>(
                [&](ecs::EntityId e, const auto& tr, const auto& wzComp) {
                    if (impCount >= 8u || !wzComp.enabled) return;
                    const auto* tag = reg.tryGet<ecs::TagComponent>(e);
                    if (tag && !tag->active) return;
                    const f32 pulse = (wzComp.turbulence > 0.01f)
                        ? (1.0f + std::sin(elapsedTime * wzComp.turbulence * 2.5f + tr.worldPosition.x * 0.3f) * 0.35f)
                        : 1.0f;
                    wcb.impulses[impCount++] = Vec4(tr.worldPosition.x, tr.worldPosition.z, wzComp.radius, wzComp.strength * pulse);
                });
            wcb.baseWind = Vec4(wx, wz, env.windStrength, static_cast<f32>(impCount));

            m_cmdCtx.beginGpuPass("WindField");
            m_cmdCtx.transition(m_windFieldMap.native(), m_windFieldMap.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            const auto wAlloc = m_uploadRing.allocateConstant(frameSlot, wcb);
            cmd->SetComputeRootSignature(m_windFieldRS.Get());
            cmd->SetPipelineState(m_windFieldPso.Get());
            cmd->SetComputeRootConstantBufferView(0, wAlloc.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, m_windFieldMap.uav().gpu);
            cmd->Dispatch(128u / 8u, 128u / 8u, 1);

            m_cmdCtx.transition(m_windFieldMap.native(), m_windFieldMap.state(),
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();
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
        m_rtMaterials.clear();

        struct InstCandidate
        {
            ID3D12PipelineState* pso{ nullptr };
            const Mesh* mesh{ nullptr };
            const Material* material{ nullptr };
            u32 indexStart{ 0 };
            u32 indexCount{ 0 };
            Mat4 world{ Mat4::identity() };
            Mat4 normalMat{ Mat4::identity() };
            Mat4 prevWorld{ Mat4::identity() };
            Vec4 colorTint{ 1.0f, 1.0f, 1.0f, 1.0f };
            AABB worldAabb{};
            bool castShadows{ true };
            bool doubleSided{ false };
            bool alphaTestShadow{ false };
            bool hasOutline{ false };
            f32  camDistSq{ 0.0f };
            u32  submeshIndex{ 0 };
            f32  maxWorldScale{ 1.0f };
        };
        std::vector<InstCandidate> instCandidates;
        instCandidates.reserve(256);

        u32 culledCount = 0;

        const u32 fallbackWhiteIdx  = assets.bindlessIndexOf(assets.whiteTexture(), 0);
        const u32 fallbackNormalIdx = assets.bindlessIndexOf(assets.flatNormalTexture(), 1);
        const bool wantDxr = m_rtScene.isSupported() && m_rtGiPso && m_settings.raytracingEnabled &&
                             (m_settings.rtSoftShadows || m_settings.rtAmbientOcclusion || m_settings.rtReflectionsEnabled);
        const bool meshletPipelineActive = m_device.adapterInfo().supportsMeshShaders && (m_cmdCtx.cmdList6() != nullptr) &&
                                           m_settings.meshletPipelineEnabled && (m_meshletGBufSolidPso != nullptr);
        m_curEntityWorlds.clear();

        struct DxrSkinnedEntry
        {
            u64 entityKey{ 0 };
            const Mesh* mesh{ nullptr };
            D3D12_GPU_VIRTUAL_ADDRESS boneAddr{ 0 };
            u32 boneCount{ 0 };
            u32 rtInstanceIndex{ 0 };
        };
        std::vector<DxrSkinnedEntry> dxrSkinnedQueue;

        bool            terrainCdlodActive      = false;
        const Material* terrainCdlodMat         = nullptr;
        bool            terrainCdlodCastShadows = true;
        bool            terrainCdlodSelected    = false;

        reg.each<ecs::TransformComponent, ecs::MeshRendererComponent>(
            [&](ecs::EntityId e, const auto& tr, const auto& mr) {
                const auto* tag = reg.tryGet<ecs::TagComponent>(e);
                if ((tag && !tag->active) || !mr.visible) return;
                if (const auto* wsc = reg.tryGet<ecs::WorldStreamCellComponent>(e); wsc && !wsc->streamedIn) return;
                const Mesh* mesh = assets.getMesh(mr.mesh);
                if (!mesh || !mesh->isUploaded()) return;

                const u64 entityKey = (static_cast<u64>(e.generation) << 32) | static_cast<u64>(e.index);
                Mat4 prevWorld = tr.worldMatrix;
                if (auto itPrev = m_prevEntityWorlds.find(entityKey); itPrev != m_prevEntityWorlds.end())
                {
                    prevWorld = itPrev->second;
                }
                m_curEntityWorlds[entityKey] = tr.worldMatrix;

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

                // Register static & dynamic skinned meshes (architecture, landscape, trees, rocks, props, characters) in Hardware DXR 1.1 TLAS + Material Table!
                const bool isTerrain = (fallbackMat && fallbackMat->isTerrainSplat);
                const bool canRefitSkinnedDxr = wantDxr && isSkinned && m_settings.dxrSkinnedBlasRefitEnabled &&
                                                m_skinComputePso && m_skinComputeRS && !primaryIsWater && mr.castShadows;
                if (wantDxr && (!isSkinned || canRefitSkinnedDxr) && !primaryIsWater && (mr.castShadows || isTerrain))
                {
                    const u32 rtMatId = static_cast<u32>(m_rtMaterials.size());
                    Vec3 matAlb = fallbackMat
                        ? Vec3(fallbackMat->baseColor.x * mr.colorTint.x,
                               fallbackMat->baseColor.y * mr.colorTint.y,
                               fallbackMat->baseColor.z * mr.colorTint.z)
                        : Vec3(mr.colorTint.x * 0.45f, mr.colorTint.y * 0.45f, mr.colorTint.z * 0.45f);
                    if (isTerrain) matAlb = Vec3(0.24f, 0.32f, 0.16f);
                    const Vec3 matEm = fallbackMat ? (fallbackMat->emissiveColor * fallbackMat->emissiveStrength) : Vec3(0.0f);
                    m_rtMaterials.push_back(GpuRtMaterialData{
                        .albedoAndRough   = Vec4(matAlb, fallbackMat ? fallbackMat->roughness : 0.65f),
                        .emissiveAndMetal = Vec4(matEm, fallbackMat ? fallbackMat->metallic : 0.0f)
                    });
                    const u32 rtInstIdx = static_cast<u32>(m_rtInstances.size());
                    m_rtInstances.push_back(rhi::RtInstanceInput{
                        .mesh              = mesh,
                        .worldMatrix       = tr.worldMatrix,
                        .instanceId        = rtMatId,
                        .instanceMask      = 0xFF,
                        .isOpaque          = true,
                        .customBlasAddress = 0
                    });
                    if (canRefitSkinnedDxr)
                    {
                        dxrSkinnedQueue.push_back(DxrSkinnedEntry{
                            .entityKey       = entityKey,
                            .mesh            = mesh,
                            .boneAddr        = boneAddr,
                            .boneCount       = kMaxBones,
                            .rtInstanceIndex = rtInstIdx
                        });
                    }
                }

                // Acheron 25.0 — Route canonical Landscape entities through GPU CDLOD Quadtree Terrain
                const bool isCdlodLandscape = m_settings.gpuTerrainCdlodEnabled &&
                                              scene.landscape().active &&
                                              (m_terrainNodeCount > 0u) &&
                                              m_terrainCdlodResetPso && m_terrainCdlodCullPso && m_terrainCdlodGbufPso &&
                                              !m_settings.wireframeMode && !mr.wireframe &&
                                              isTerrain &&
                                              (tag && tag->tag == "Landscape") &&
                                              (tr.worldPosition.lengthSq() < 1e-4f) &&
                                              ((tr.worldScale - Vec3(1.0f, 1.0f, 1.0f)).lengthSq() < 1e-4f);
                if (isCdlodLandscape)
                {
                    terrainCdlodActive      = true;
                    terrainCdlodMat         = fallbackMat;
                    terrainCdlodCastShadows = mr.castShadows;
                    terrainCdlodSelected    = (e == selectedEntity);
                    return;
                }

                AABB worldBox = mesh->bounds().transformed(tr.worldMatrix);
                if (isSkinned && worldBox.isValid())
                {
                    worldBox.min -= Vec3(0.8f);
                    worldBox.max += Vec3(0.8f);
                }

                const Mat4 normalMat = tr.worldMatrix.inverse().transposed();
                const f32 maxScale = (std::max)({ std::abs(tr.worldScale.x), std::abs(tr.worldScale.y), std::abs(tr.worldScale.z), 0.001f });
                const auto& subMeshes = mesh->subMeshes();

                auto pushSubmesh = [&](u32 idxStart, u32 idxCount, u32 matSlot, u32 submeshIdx, const std::string& defMatName) {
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
                        case ShadingModel::Eye:          flags |= kMatFlagShadingEye; break;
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
                            .prevWorld       = prevWorld,
                            .colorTint       = mr.colorTint,
                            .worldAabb       = worldBox,
                            .castShadows     = mr.castShadows && !isWater && !isRefractive,
                            .doubleSided     = dblSided,
                            .alphaTestShadow = alphaTestShadow,
                            .hasOutline      = hasOutline,
                            .camDistSq       = camDistSq,
                            .submeshIndex    = submeshIdx,
                            .maxWorldScale   = maxScale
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
                    obj.prevWorld            = prevWorld;
                    obj.heroBrdfParams       = m ? Vec4(m->sheenStrength, m->anisotropy, m->iridescence, m->heightScale) : Vec4(0.0f);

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
                        .isTerrainSplat  = ((obj.textureIndices[3] & kMatFlagTerrainSplat) != 0u),
                        .cameraDistSq    = camDistSq,
                        .submeshIndex    = submeshIdx,
                        .maxWorldScale   = maxScale,
                        .objData         = obj
                    };
                    if (isWater)           m_waterItems.push_back(di);
                    else if (isRefractive) m_refractiveItems.push_back(di);
                    else                   m_opaqueItems.push_back(di);
                };

                if (subMeshes.empty())
                {
                    pushSubmesh(0, mesh->indexCount(), 0, 0, "");
                }
                else
                {
                    for (u32 si = 0; si < static_cast<u32>(subMeshes.size()); ++si)
                    {
                        const auto& sm = subMeshes[si];
                        if (sm.indexCount == 0) continue;
                        pushSubmesh(sm.indexStart, sm.indexCount, sm.materialSlot, si, sm.defaultMaterialName);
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
                    case ShadingModel::Eye:          flags |= kMatFlagShadingEye; break;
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
                        m_gpuInstances.push_back(GpuInstanceData{ c.world, c.normalMat, c.prevWorld, c.colorTint });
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
                    obj.prevWorld            = Mat4::identity();
                    obj.heroBrdfParams       = m ? Vec4(m->sheenStrength, m->anisotropy, m->iridescence, m->heightScale) : Vec4(0.0f);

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
                        .isTerrainSplat  = ((obj.textureIndices[3] & kMatFlagTerrainSplat) != 0u),
                        .minCamDistSq    = minDistSq,
                        .submeshIndex    = head.submeshIndex,
                        .objData         = obj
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
                    obj.prevWorld            = head.prevWorld;
                    obj.heroBrdfParams       = m ? Vec4(m->sheenStrength, m->anisotropy, m->iridescence, m->heightScale) : Vec4(0.0f);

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
                        .isTerrainSplat  = ((obj.textureIndices[3] & kMatFlagTerrainSplat) != 0u),
                        .cameraDistSq    = head.camDistSq,
                        .submeshIndex    = head.submeshIndex,
                        .maxWorldScale   = head.maxWorldScale,
                        .objData         = obj
                    });
                }
                i = j;
            }
        }
        m_prevEntityWorlds.swap(m_curEntityWorlds);

        // Upload contiguous GPU instance buffer (always allocate at least 1 dummy entry for strict D3D12 GBV safety)
        if (m_gpuInstances.empty())
        {
            m_gpuInstances.push_back(GpuInstanceData{ Mat4::identity(), Mat4::identity(), Mat4::identity(), { 1.0f, 1.0f, 1.0f, 1.0f } });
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
        // Acheron 27.0 — Visibility Buffer Global Pool Sync & Cluster Job Build
        // =====================================================================
        const bool visBufferPipelineActive =
            m_settings.visibilityBufferEnabled &&
            m_device.adapterInfo().supportsAtomic64 &&
            m_visClearPso && m_visClusterCullPso && m_visSwRasterPso && m_visHwRasterPso &&
            m_visTileClassifyPso && m_visTileShadePso && m_visDepthWritePso &&
            m_visBuffer && m_visActiveTilesBuf && m_visVisibleClustersBuf &&
            m_visSwClusterListBuf && m_visHwClusterListBuf &&
            m_visIndirectArgsBuf && m_visStatsBuf && m_dispatchSig &&
            !m_settings.wireframeMode;

        std::vector<VisDrawDesc>   visDraws;
        std::vector<VisClusterJob> visJobs;
        D3D12_GPU_VIRTUAL_ADDRESS visDrawsGpuAddr = 0;
        D3D12_GPU_VIRTUAL_ADDRESS visJobsGpuAddr  = 0;

        if (visBufferPipelineActive)
        {
            std::vector<const Mesh*> visMeshesNeeded;
            visMeshesNeeded.reserve(32);
            for (const auto& item : m_opaqueItems)
            {
                if (!item.isForwardOnly && !item.isSkinned && !item.isTerrainSplat && item.mesh && item.mesh->hasMeshlets())
                    visMeshesNeeded.push_back(item.mesh);
            }
            for (const auto& batch : m_instancedBatches)
            {
                if (!batch.isTerrainSplat && batch.mesh && batch.mesh->hasMeshlets() && batch.instanceCount > 0u)
                    visMeshesNeeded.push_back(batch.mesh);
            }
            syncVisGeometryPool(visMeshesNeeded);

            auto makeVisDrawDesc = [](const ObjectCBData& o, bool instanced, u32 instBase, bool dblSided, f32 maxScale) -> VisDrawDesc
            {
                VisDrawDesc d{};
                d.world                = o.world;
                d.normalMatrix         = o.normalMatrix;
                d.baseColor            = o.baseColor;
                d.pbrParams            = o.pbrParams;
                d.emissiveAndStrength  = o.emissiveAndStrength;
                d.uvAndSelection       = o.uvAndSelection;
                d.clearcoatAndUvOffset = o.clearcoatAndUvOffset;
                d.specialParams        = o.specialParams;
                for (u32 k = 0; k < 4u; ++k) d.textureIndices[k] = o.textureIndices[k];
                d.styleParams0         = o.styleParams0;
                d.styleParams1         = o.styleParams1;
                d.prevWorld            = o.prevWorld;
                d.heroBrdfParams       = o.heroBrdfParams;
                d.visMeta[0]           = instanced ? 1u : 0u;
                d.visMeta[1]           = instBase;
                d.visMeta[2]           = dblSided ? 1u : 0u;
                d.visMeta[3]           = 0u;
                d.visExtra             = Vec4(maxScale, 0.0f, 0.0f, 0.0f);
                return d;
            };

            visDraws.reserve(128);
            visJobs.reserve(4096);

            for (auto& item : m_opaqueItems)
            {
                if (item.isForwardOnly || item.isSkinned || item.isTerrainSplat || !item.mesh || !item.mesh->hasMeshlets())
                    continue;
                const auto it = m_visMeshMap.find(item.mesh);
                if (it == m_visMeshMap.end()) continue;
                const SubMeshMeshletRange range = item.mesh->subMeshMeshletRange(item.submeshIndex);
                if (range.meshletCount == 0u) continue;
                if (visJobs.size() + range.meshletCount > kMaxVisVisibleClusters) continue;

                const u32 drawIdx = static_cast<u32>(visDraws.size());
                visDraws.push_back(makeVisDrawDesc(item.objData, false, 0u, item.doubleSided, item.maxWorldScale));
                for (u32 mIdx = 0; mIdx < range.meshletCount; ++mIdx)
                {
                    visJobs.push_back(VisClusterJob{
                        drawIdx,
                        it->second.firstMeshlet + range.firstMeshlet + mIdx,
                        0u,
                        0u
                    });
                }
                item.handledByVisBuffer = true;
            }

            for (auto& batch : m_instancedBatches)
            {
                if (batch.isTerrainSplat || !batch.mesh || !batch.mesh->hasMeshlets() || batch.instanceCount == 0u)
                    continue;
                const auto it = m_visMeshMap.find(batch.mesh);
                if (it == m_visMeshMap.end()) continue;
                const SubMeshMeshletRange range = batch.mesh->subMeshMeshletRange(batch.submeshIndex);
                if (range.meshletCount == 0u) continue;
                const u64 jobCount = static_cast<u64>(range.meshletCount) * static_cast<u64>(batch.instanceCount);
                if (visJobs.size() + jobCount > kMaxVisVisibleClusters) continue;

                const u32 drawIdx = static_cast<u32>(visDraws.size());
                visDraws.push_back(makeVisDrawDesc(batch.objData, true, batch.instanceBase, batch.doubleSided, 1.0f));
                for (u32 inst = 0; inst < batch.instanceCount; ++inst)
                {
                    for (u32 mIdx = 0; mIdx < range.meshletCount; ++mIdx)
                    {
                        visJobs.push_back(VisClusterJob{
                            drawIdx,
                            it->second.firstMeshlet + range.firstMeshlet + mIdx,
                            batch.instanceBase + inst,
                            0u
                        });
                    }
                }
                batch.handledByVisBuffer = true;
            }

            if (!visDraws.empty() && !visJobs.empty())
            {
                const auto drawsAlloc = m_uploadRing.allocate(frameSlot, visDraws.size() * sizeof(VisDrawDesc), 16);
                std::memcpy(drawsAlloc.cpuPtr, visDraws.data(), visDraws.size() * sizeof(VisDrawDesc));
                visDrawsGpuAddr = drawsAlloc.gpuAddress;

                const auto jobsAlloc = m_uploadRing.allocate(frameSlot, visJobs.size() * sizeof(VisClusterJob), 16);
                std::memcpy(jobsAlloc.cpuPtr, visJobs.data(), visJobs.size() * sizeof(VisClusterJob));
                visJobsGpuAddr = jobsAlloc.gpuAddress;
            }
        }

        // =====================================================================
        // PASS 0.45: GPU Compute Skinning + Hardware DXR 1.1 Dynamic BLAS Refit
        // =====================================================================
        if (wantDxr && !dxrSkinnedQueue.empty())
        {
            m_cmdCtx.beginGpuPass("DXR_SkinnedBLASRefit");
            for (const auto& sk : dxrSkinnedQueue)
            {
                const u32 vCount = sk.mesh->vertexCount();
                if (vCount == 0) continue;

                auto& posSlot = m_skinnedPosCache[sk.entityKey][frameSlot % kFramesInFlight];
                if (!posSlot.buffer || posSlot.vertexCapacity < vCount)
                {
                    const u64 byteSize = alignUp(static_cast<u64>(vCount) * 12ull, 256ull);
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
                        "CreateSkinnedPosBuffer");
                    res->SetName(L"Acheron_SkinnedPos");
                    posSlot.buffer         = std::move(res);
                    posSlot.vertexCapacity = vCount;
                    posSlot.state          = D3D12_RESOURCE_STATE_COMMON;
                }

                m_cmdCtx.transition(posSlot.buffer.Get(), posSlot.state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                m_cmdCtx.flushBarriers();

                SkinComputeCBData scb{ vCount, sk.boneCount, 1u, 0u };
                const auto scbAlloc = m_uploadRing.allocateConstant(frameSlot, scb);
                cmd->SetComputeRootSignature(m_skinComputeRS.Get());
                cmd->SetPipelineState(m_skinComputePso.Get());
                cmd->SetComputeRootConstantBufferView(0, scbAlloc.gpuAddress);
                cmd->SetComputeRootShaderResourceView(1, sk.mesh->vertexBufferView().BufferLocation);
                cmd->SetComputeRootShaderResourceView(2, sk.boneAddr);
                cmd->SetComputeRootUnorderedAccessView(3, posSlot.buffer->GetGPUVirtualAddress());
                cmd->Dispatch((vCount + 63u) / 64u, 1u, 1u);

                m_cmdCtx.transition(posSlot.buffer.Get(), posSlot.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.flushBarriers();

                const D3D12_GPU_VIRTUAL_ADDRESS dynBlasVa = m_rtScene.refitDynamicBlas(
                    m_cmdCtx, sk.entityKey, frameSlot, *sk.mesh, posSlot.buffer->GetGPUVirtualAddress());
                if (dynBlasVa != 0)
                {
                    m_rtInstances[sk.rtInstanceIndex].customBlasAddress = dynBlasVa;
                }
            }
            m_cmdCtx.endGpuPass();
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
                if (m_gpuLights.size() >= 1024) return;

                const usize idx = m_gpuLights.size();
                GpuLightData gl{};
                gl.positionAndType   = Vec4(tr.worldPosition, static_cast<f32>(static_cast<u32>(lc.type)));
                gl.directionAndRange = Vec4(tr.forward(), lc.range);
                gl.colorAndIntensity = Vec4(lc.color, lc.intensity);
                if (lc.type == ecs::LightType::AreaRect || lc.type == ecs::LightType::AreaDisk)
                {
                    gl.spotParams = Vec4(lc.areaWidth, lc.areaHeight, -1.0f, lc.areaTwoSided ? 1.0f : 0.0f);
                }
                else
                {
                    gl.spotParams = Vec4(std::cos(lc.innerConeDeg * kDegToRad),
                                         std::cos(lc.outerConeDeg * kDegToRad),
                                         -1.0f, // Shadow tile base index (-1 = unshadowed)
                                         lc.castShadows ? 1.0f : 0.0f);
                }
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
            cascadeVPs[c] = computeCascadeLightViewProj(activeLightDir, focus, cascadeRadii[c], tileRes);
        }

        FrameCBData frameCB{};
        frameCB.view                  = camera.view;
        frameCB.proj                  = activeProj;
        frameCB.viewProj              = viewProj;
        frameCB.invViewProj           = viewProj.inverse();
        for (u32 c = 0; c < 4; ++c) frameCB.cascadeViewProj[c] = cascadeVPs[c];
        frameCB.cascadeSplits         = { cascadeSplits[0], cascadeSplits[1], cascadeSplits[2], cascadeSplits[3] };
        frameCB.cameraPosAndTime      = Vec4(camera.position, elapsedTime);
        frameCB.sunDirAndIntensity    = Vec4(activeLightDir, activeLightInt);
        frameCB.sunColorAndShadowBias = Vec4(activeLightColor, env.shadowBias);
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
        frameCB.snowTrailBounds       = Vec4(m_snowTrailCenterXZ.x, m_snowTrailCenterXZ.y, 44.0f,
                                             std::clamp(m_settings.specularAaStrength, 0.0f, 1.0f));
        frameCB.playerPosAndRadius    = Vec4(playerWorldPos, 1.35f);
        frameCB.unjitteredViewProj    = unjitteredViewProj;
        frameCB.prevViewProj          = m_taaHistoryValid ? m_prevUnjitteredViewProj : unjitteredViewProj;
        const auto frameCbAlloc = m_uploadRing.allocateConstant(frameSlot, frameCB);

        static_assert(sizeof(GpuInstanceData) == 208, "GpuInstanceData size mismatch");
        static_assert(offsetof(GpuInstanceData, world) == 0, "GpuInstanceData::world offset mismatch");
        static_assert(offsetof(GpuInstanceData, normalMatrix) == 64, "GpuInstanceData::normalMatrix offset mismatch");
        static_assert(offsetof(GpuInstanceData, prevWorld) == 128, "GpuInstanceData::prevWorld offset mismatch");
        static_assert(offsetof(GpuInstanceData, colorTint) == 192, "GpuInstanceData::colorTint offset mismatch");

        const bool cameraMovedThisFrame = !m_hasPrevCamera ||
            (camera.position - m_prevCameraPos).lengthSq() > 1e-4f ||
            Vec3::dot(camera.forward, m_prevCameraForward) < 0.99985f;
        const bool hiZActiveThisFrame = m_settings.hizOcclusionEnabled && m_hizHistoryValid &&
                                        (m_settings.twoPassHiZEnabled || !cameraMovedThisFrame);

        u32 shadowDraws = 0, mainDraws = 0, totalTris = 0;

        // =====================================================================
        // ACHERON 24.0 ASYNC COMPUTE DISPATCH (Overlapped w/ CSM, Local Shadows, GBuffer & Hi-Z!)
        // Runs Atmosphere LUTs, 3D Cloud Noise, Clustered Light Culling & 2D FFT Ocean Sim in parallel.
        // =====================================================================
        u64  asyncFenceVal      = 0;
        u32  asyncPasses        = 0;
        bool clusteredRanAsync  = false;
        bool oceanSimRanAsync   = false;
        rhi::GpuTexture* oceanCurRippleAsync = nullptr;

        if (useAsyncCompute)
        {
            const bool wantAsyncAtmo  = m_settings.physicalAtmosphereEnabled && m_atmoTransmittancePso && m_atmoSkyViewPso;
            const bool wantAsyncCloud = !m_cloudNoiseBaked && m_cloudNoiseShapePso && m_cloudNoiseDetailPso;
            const bool wantAsyncClust = m_settings.clusteredLightingEnabled && m_clusterCullPso;
            const bool wantAsyncOcean = !m_waterItems.empty() && m_settings.oceanShaderEnabled &&
                                        m_oceanPso && m_oceanSimRS && m_oceanSpectrumPso && m_oceanRipplePso;

            // Ensure every shared resource enters Async Compute in D3D12_RESOURCE_STATE_COMMON (handles live toggles cleanly)
            bool needMidFlush = false;
            auto prepCommonTex = [&](rhi::GpuTexture& tex) {
                if (tex.isValid() && tex.state() != D3D12_RESOURCE_STATE_COMMON)
                {
                    m_cmdCtx.transition(tex.native(), tex.state(), D3D12_RESOURCE_STATE_COMMON);
                    needMidFlush = true;
                }
            };
            auto prepCommonBuf = [&](ID3D12Resource* res, D3D12_RESOURCE_STATES& st) {
                if (res && st != D3D12_RESOURCE_STATE_COMMON)
                {
                    m_cmdCtx.transition(res, st, D3D12_RESOURCE_STATE_COMMON);
                    needMidFlush = true;
                }
            };
            if (wantAsyncAtmo)
            {
                prepCommonTex(m_atmoTransmittanceLut);
                prepCommonTex(m_atmoSkyViewLut);
                prepCommonTex(m_atmoAerialLut);
            }
            if (wantAsyncCloud)
            {
                prepCommonTex(m_cloudShape3D);
                prepCommonTex(m_cloudDetail3D);
            }
            if (wantAsyncClust)
            {
                prepCommonBuf(m_clusterGridBuf.Get(), m_clusterGridState);
                prepCommonBuf(m_clusterIndicesBuf.Get(), m_clusterIndicesState);
            }
            if (wantAsyncOcean)
            {
                prepCommonTex(m_oceanDispMap);
                prepCommonTex(m_oceanNormalMap);
                prepCommonTex(m_oceanFftTemp0);
                prepCommonTex(m_oceanFftTemp1);
                prepCommonTex(m_oceanDispScratch);
                prepCommonTex(m_waterRippleA);
                prepCommonTex(m_waterRippleB);
            }
            if (needMidFlush)
            {
                m_cmdCtx.flushGraphicsMidFrameAndSignal(frameSlot);
            }

            if (ID3D12GraphicsCommandList* acmd = m_cmdCtx.beginAsyncCompute(frameSlot))
            {
                // 1. Async_AtmosphereLUTs
                if (wantAsyncAtmo)
                {
                    m_cmdCtx.beginAsyncGpuPass("Async_AtmosphereLUTs");
                    acmd->SetComputeRootSignature(m_atmoLutRS.Get());

                    const bool lowLightOrStylized = (sunDir.y < 0.08f) || (env.sunIntensity < 1.2f);
                    const f32 artisticBlend = lowLightOrStylized ? 0.45f : 0.14f;

                    AtmoCBData acb{};
                    acb.sunDirAndInt      = Vec4(sunDir, env.sunIntensity);
                    acb.sunColorAndTime   = Vec4(env.sunColor, elapsedTime);
                    acb.zenithAndRayleigh = Vec4(env.skyZenith, m_settings.atmosphereRayleighScale);
                    acb.horizonAndMie     = Vec4(env.skyHorizon, m_settings.atmosphereMieScale);
                    acb.groundAndCamY     = Vec4(env.groundBounce, (std::max)(0.05f, camera.position.y * 0.001f + 0.08f));
                    acb.invViewProj       = unjitteredViewProj.inverse();
                    acb.camPosAndMaxDist  = Vec4(camera.position, 400.0f);

                    if (m_atmoAerialLut.isValid())
                        m_cmdCtx.asyncTransition(m_atmoAerialLut.native(), m_atmoAerialLut.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

                    if (m_atmoTransmittanceDirty)
                    {
                        acb.dims = Vec4(256.0f, 64.0f, artisticBlend, 0.0f);
                        const auto trCb = m_uploadRing.allocateConstant(frameSlot, acb);
                        m_cmdCtx.asyncTransition(m_atmoSkyViewLut.native(), m_atmoSkyViewLut.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                        m_cmdCtx.asyncTransition(m_atmoTransmittanceLut.native(), m_atmoTransmittanceLut.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                        m_cmdCtx.flushAsyncBarriers();

                        acmd->SetPipelineState(m_atmoTransmittancePso.Get());
                        acmd->SetComputeRootConstantBufferView(0, trCb.gpuAddress);
                        acmd->SetComputeRootDescriptorTable(1, m_atmoSkyViewLut.srv().gpu);
                        acmd->SetComputeRootDescriptorTable(2, m_atmoTransmittanceLut.uav().gpu);
                        if (m_atmoAerialLut.isValid())
                            acmd->SetComputeRootDescriptorTable(3, m_atmoAerialLut.uav().gpu);
                        acmd->Dispatch(256 / 8, 64 / 8, 1);

                        m_atmoTransmittanceDirty = false;
                    }

                    m_cmdCtx.asyncTransition(m_atmoTransmittanceLut.native(), m_atmoTransmittanceLut.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                    m_cmdCtx.asyncTransition(m_atmoSkyViewLut.native(), m_atmoSkyViewLut.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                    m_cmdCtx.flushAsyncBarriers();

                    acb.dims = Vec4(192.0f, 108.0f, artisticBlend, 0.0f);
                    const auto svCb = m_uploadRing.allocateConstant(frameSlot, acb);
                    acmd->SetPipelineState(m_atmoSkyViewPso.Get());
                    acmd->SetComputeRootConstantBufferView(0, svCb.gpuAddress);
                    acmd->SetComputeRootDescriptorTable(1, m_atmoTransmittanceLut.srv().gpu);
                    acmd->SetComputeRootDescriptorTable(2, m_atmoSkyViewLut.uav().gpu);
                    if (m_atmoAerialLut.isValid())
                        acmd->SetComputeRootDescriptorTable(3, m_atmoAerialLut.uav().gpu);
                    acmd->Dispatch(192 / 8, (108 + 7) / 8, 1);

                    if (m_settings.aerialPerspectiveLutEnabled && m_atmoAerialPso && m_atmoAerialLut.isValid())
                    {
                        acb.dims = Vec4(32.0f, 32.0f, 32.0f, artisticBlend);
                        const auto aeCb = m_uploadRing.allocateConstant(frameSlot, acb);
                        acmd->SetPipelineState(m_atmoAerialPso.Get());
                        acmd->SetComputeRootConstantBufferView(0, aeCb.gpuAddress);
                        acmd->SetComputeRootDescriptorTable(1, m_atmoTransmittanceLut.srv().gpu);
                        acmd->SetComputeRootDescriptorTable(2, m_atmoSkyViewLut.uav().gpu);
                        acmd->SetComputeRootDescriptorTable(3, m_atmoAerialLut.uav().gpu);
                        acmd->Dispatch(32 / 8, 32 / 8, 32 / 4);
                    }

                    m_cmdCtx.asyncTransition(m_atmoTransmittanceLut.native(), m_atmoTransmittanceLut.state(), D3D12_RESOURCE_STATE_COMMON);
                    m_cmdCtx.asyncTransition(m_atmoSkyViewLut.native(),       m_atmoSkyViewLut.state(),       D3D12_RESOURCE_STATE_COMMON);
                    if (m_atmoAerialLut.isValid())
                        m_cmdCtx.asyncTransition(m_atmoAerialLut.native(), m_atmoAerialLut.state(), D3D12_RESOURCE_STATE_COMMON);
                    m_cmdCtx.flushAsyncBarriers();
                    m_cmdCtx.endAsyncGpuPass();
                    ++asyncPasses;
                }

                // 2. Async_CloudNoise3DBake
                if (wantAsyncCloud)
                {
                    m_cmdCtx.beginAsyncGpuPass("Async_CloudNoise3DBake");
                    m_cmdCtx.asyncTransition(m_cloudShape3D.native(),  m_cloudShape3D.state(),  D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                    m_cmdCtx.asyncTransition(m_cloudDetail3D.native(), m_cloudDetail3D.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                    m_cmdCtx.flushAsyncBarriers();

                    acmd->SetComputeRootSignature(m_cloudNoiseRS.Get());
                    acmd->SetPipelineState(m_cloudNoiseShapePso.Get());
                    acmd->SetComputeRootDescriptorTable(0, m_cloudShape3D.uav().gpu);
                    acmd->Dispatch(128u / 8u, 128u / 8u, 128u / 4u);

                    acmd->SetPipelineState(m_cloudNoiseDetailPso.Get());
                    acmd->SetComputeRootDescriptorTable(0, m_cloudDetail3D.uav().gpu);
                    acmd->Dispatch(32u / 8u, 32u / 8u, 32u / 4u);

                    m_cmdCtx.asyncTransition(m_cloudShape3D.native(),  m_cloudShape3D.state(),  D3D12_RESOURCE_STATE_COMMON);
                    m_cmdCtx.asyncTransition(m_cloudDetail3D.native(), m_cloudDetail3D.state(), D3D12_RESOURCE_STATE_COMMON);
                    m_cmdCtx.flushAsyncBarriers();
                    m_cmdCtx.endAsyncGpuPass();
                    m_cloudNoiseBaked = true;
                    ++asyncPasses;
                }

                // 3. Async_ClusteredLightCull
                if (wantAsyncClust)
                {
                    m_cmdCtx.beginAsyncGpuPass("Async_ClusteredLightCull");
                    m_cmdCtx.asyncTransition(m_clusterGridBuf.Get(),    m_clusterGridState,    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                    m_cmdCtx.asyncTransition(m_clusterIndicesBuf.Get(), m_clusterIndicesState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                    m_cmdCtx.flushAsyncBarriers();

                    ClusterCullCBData ccb{};
                    ccb.view    = camera.view;
                    ccb.invProj = camera.proj.inverse();
                    ccb.zParams = Vec4(0.1f, 220.0f, static_cast<f32>(lightCount), 0.0f);
                    ccb.dims[0] = 16u; ccb.dims[1] = 9u; ccb.dims[2] = 24u; ccb.dims[3] = 64u;
                    const auto clAlloc = m_uploadRing.allocateConstant(frameSlot, ccb);

                    acmd->SetComputeRootSignature(m_clusterCullRS.Get());
                    acmd->SetPipelineState(m_clusterCullPso.Get());
                    acmd->SetComputeRootConstantBufferView(0, clAlloc.gpuAddress);
                    acmd->SetComputeRootShaderResourceView(1, lightsAlloc.gpuAddress);
                    acmd->SetComputeRootUnorderedAccessView(2, m_clusterGridBuf->GetGPUVirtualAddress());
                    acmd->SetComputeRootUnorderedAccessView(3, m_clusterIndicesBuf->GetGPUVirtualAddress());
                    acmd->Dispatch(16u / 4u, (9u + 3u) / 4u, 24u / 4u);

                    m_cmdCtx.asyncTransition(m_clusterGridBuf.Get(),    m_clusterGridState,    D3D12_RESOURCE_STATE_COMMON);
                    m_cmdCtx.asyncTransition(m_clusterIndicesBuf.Get(), m_clusterIndicesState, D3D12_RESOURCE_STATE_COMMON);
                    m_cmdCtx.flushAsyncBarriers();
                    m_cmdCtx.endAsyncGpuPass();
                    clusteredRanAsync = true;
                    ++asyncPasses;
                }

                // 4. Async_OceanSim (256x256 Stockham Radix-2 IFFT + Water Ripple Advection)
                if (wantAsyncOcean)
                {
                    rhi::GpuTexture& prevRipple = (m_waterRippleWriteIdx == 0u) ? m_waterRippleB : m_waterRippleA;
                    rhi::GpuTexture& curRipple  = (m_waterRippleWriteIdx == 0u) ? m_waterRippleA : m_waterRippleB;

                    m_cmdCtx.beginAsyncGpuPass("Async_OceanSim");
                    m_cmdCtx.asyncTransition(m_oceanDispMap.native(),   m_oceanDispMap.state(),   D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                    m_cmdCtx.asyncTransition(m_oceanNormalMap.native(), m_oceanNormalMap.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                    m_cmdCtx.asyncTransition(prevRipple.native(),       prevRipple.state(),       D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                    m_cmdCtx.asyncTransition(curRipple.native(),        curRipple.state(),        D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                    if (m_oceanFftTemp0.isValid())
                        m_cmdCtx.asyncTransition(m_oceanFftTemp0.native(), m_oceanFftTemp0.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                    if (m_oceanFftTemp1.isValid())
                        m_cmdCtx.asyncTransition(m_oceanFftTemp1.native(), m_oceanFftTemp1.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                    if (m_oceanDispScratch.isValid())
                        m_cmdCtx.asyncTransition(m_oceanDispScratch.native(), m_oceanDispScratch.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                    m_cmdCtx.flushAsyncBarriers();

                    Vec2 windDir = env.windDirectionXZ;
                    const f32 windLen = std::sqrt(windDir.x * windDir.x + windDir.y * windDir.y);
                    if (windLen > 1e-4f) { windDir.x /= windLen; windDir.y /= windLen; }
                    else { windDir = Vec2(0.86f, 0.51f); }

                    const Vec2 curCenter(camera.position.x, camera.position.z);
                    Vec2 deltaUV(0.0f, 0.0f);
                    if (m_waterRippleSeeded)
                    {
                        deltaUV = Vec2(
                            (curCenter.x - m_prevWaterRippleCenter.x) / 48.0f,
                            (curCenter.y - m_prevWaterRippleCenter.y) / 48.0f);
                    }

                    const Vec3 actorPos = (playerWorldPos.y > -500.0f) ? playerWorldPos : camera.position;
                    const Vec2 wakeXZ(actorPos.x, actorPos.z);
                    f32 wakeStrength = 0.0f;
                    if (m_waterRippleSeeded && actorPos.y <= env.waterLevel + 1.5f)
                    {
                        const f32 moveSq = (wakeXZ - m_prevWaterRipplePlayerXZ).lengthSq();
                        if (moveSq > 0.0001f)
                            wakeStrength = std::clamp(std::sqrt(moveSq) / 0.14f, 0.18f, 1.0f);
                    }

                    OceanSimCBData oscb{};
                    oscb.simTimeAndWind   = Vec4(elapsedTime, 1.5f + env.windStrength * 2.2f, env.oceanWaveChoppiness, env.oceanWaveAmplitude);
                    oscb.windDirAndPatch  = Vec4(windDir.x, windDir.y, 64.0f, 48.0f);
                    oscb.rippleCenterMove = Vec4(curCenter.x, curCenter.y, deltaUV.x, deltaUV.y);
                    oscb.rippleImpulse    = Vec4(wakeXZ.x, wakeXZ.y, wakeStrength, m_waterRippleSeeded ? 0.0f : 1.0f);
                    const auto oscbAlloc  = m_uploadRing.allocateConstant(frameSlot, oscb);

                    acmd->SetComputeRootSignature(m_oceanSimRS.Get());
                    acmd->SetComputeRootConstantBufferView(0, oscbAlloc.gpuAddress);
                    acmd->SetComputeRootDescriptorTable(1, prevRipple.srv().gpu);
                    acmd->SetComputeRootDescriptorTable(2, m_oceanDispMap.uav().gpu);
                    acmd->SetComputeRootDescriptorTable(3, m_oceanNormalMap.uav().gpu);
                    acmd->SetComputeRootDescriptorTable(4, curRipple.uav().gpu);
                    acmd->SetComputeRootDescriptorTable(5, prevRipple.srv().gpu);
                    acmd->SetComputeRootDescriptorTable(6, prevRipple.srv().gpu);
                    acmd->SetComputeRootDescriptorTable(7, prevRipple.srv().gpu);
                    if (m_oceanFftTemp0.isValid() && m_oceanFftTemp1.isValid())
                    {
                        acmd->SetComputeRootDescriptorTable(8, m_oceanFftTemp0.uav().gpu);
                        acmd->SetComputeRootDescriptorTable(9, m_oceanFftTemp1.uav().gpu);
                    }

                    const bool runFft = m_settings.oceanFftEnabled && m_oceanFftHPso && m_oceanFftVPso && m_oceanFftNormalPso &&
                                        m_oceanFftTemp0.isValid() && m_oceanFftTemp1.isValid() && m_oceanDispScratch.isValid();
                    if (runFft)
                    {
                        acmd->SetPipelineState(m_oceanFftHPso.Get());
                        acmd->Dispatch(1u, 256u, 1u);

                        m_cmdCtx.asyncTransition(m_oceanFftTemp0.native(), m_oceanFftTemp0.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                        m_cmdCtx.asyncTransition(m_oceanFftTemp1.native(), m_oceanFftTemp1.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                        m_cmdCtx.flushAsyncBarriers();

                        acmd->SetPipelineState(m_oceanFftVPso.Get());
                        acmd->SetComputeRootDescriptorTable(2, m_oceanDispScratch.uav().gpu);
                        acmd->SetComputeRootDescriptorTable(5, m_oceanFftTemp0.srv().gpu);
                        acmd->SetComputeRootDescriptorTable(6, m_oceanFftTemp1.srv().gpu);
                        acmd->SetComputeRootDescriptorTable(8, m_oceanDispMap.uav().gpu);
                        acmd->SetComputeRootDescriptorTable(9, m_oceanNormalMap.uav().gpu);
                        acmd->Dispatch(256u, 1u, 1u);

                        m_cmdCtx.asyncTransition(m_oceanDispScratch.native(), m_oceanDispScratch.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                        m_cmdCtx.asyncTransition(m_oceanFftTemp0.native(),    m_oceanFftTemp0.state(),    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                        m_cmdCtx.asyncTransition(m_oceanFftTemp1.native(),    m_oceanFftTemp1.state(),    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                        m_cmdCtx.flushAsyncBarriers();

                        acmd->SetPipelineState(m_oceanFftNormalPso.Get());
                        acmd->SetComputeRootDescriptorTable(2, m_oceanDispMap.uav().gpu);
                        acmd->SetComputeRootDescriptorTable(5, prevRipple.srv().gpu);
                        acmd->SetComputeRootDescriptorTable(6, prevRipple.srv().gpu);
                        acmd->SetComputeRootDescriptorTable(7, m_oceanDispScratch.srv().gpu);
                        acmd->SetComputeRootDescriptorTable(8, m_oceanFftTemp0.uav().gpu);
                        acmd->SetComputeRootDescriptorTable(9, m_oceanFftTemp1.uav().gpu);
                        acmd->Dispatch(256u / 8u, 256u / 8u, 1u);
                    }
                    else
                    {
                        acmd->SetPipelineState(m_oceanSpectrumPso.Get());
                        acmd->Dispatch(256u / 8u, 256u / 8u, 1u);
                    }

                    acmd->SetPipelineState(m_oceanRipplePso.Get());
                    acmd->Dispatch(256u / 8u, 256u / 8u, 1u);

                    m_cmdCtx.asyncTransition(m_oceanDispMap.native(),   m_oceanDispMap.state(),   D3D12_RESOURCE_STATE_COMMON);
                    m_cmdCtx.asyncTransition(m_oceanNormalMap.native(), m_oceanNormalMap.state(), D3D12_RESOURCE_STATE_COMMON);
                    m_cmdCtx.asyncTransition(prevRipple.native(),       prevRipple.state(),       D3D12_RESOURCE_STATE_COMMON);
                    m_cmdCtx.asyncTransition(curRipple.native(),        curRipple.state(),        D3D12_RESOURCE_STATE_COMMON);
                    if (m_oceanFftTemp0.isValid())
                        m_cmdCtx.asyncTransition(m_oceanFftTemp0.native(), m_oceanFftTemp0.state(), D3D12_RESOURCE_STATE_COMMON);
                    if (m_oceanFftTemp1.isValid())
                        m_cmdCtx.asyncTransition(m_oceanFftTemp1.native(), m_oceanFftTemp1.state(), D3D12_RESOURCE_STATE_COMMON);
                    if (m_oceanDispScratch.isValid())
                        m_cmdCtx.asyncTransition(m_oceanDispScratch.native(), m_oceanDispScratch.state(), D3D12_RESOURCE_STATE_COMMON);
                    m_cmdCtx.flushAsyncBarriers();
                    m_cmdCtx.endAsyncGpuPass();

                    m_prevWaterRippleCenter   = curCenter;
                    m_prevWaterRipplePlayerXZ = wakeXZ;
                    m_waterRippleSeeded       = true;
                    m_waterRippleWriteIdx    ^= 1u;
                    oceanCurRippleAsync       = &curRipple;
                    oceanSimRanAsync          = true;
                    ++asyncPasses;
                }

                asyncFenceVal = m_cmdCtx.submitAsyncCompute(frameSlot);
            }
        }

        // =====================================================================
        // PASS 0.9: Large-World GPU CDLOD Quadtree Terrain Selection & Hi-Z Culling
        // =====================================================================
        D3D12_GPU_VIRTUAL_ADDRESS terrainRenderCbAddr = 0;
        u32 terrainMatFlags = kMatFlagTerrainSplat;
        if (terrainCdlodActive && terrainCdlodMat)
        {
            switch (terrainCdlodMat->shadingModel)
            {
            case ShadingModel::StylizedToon: terrainMatFlags |= kMatFlagShadingToon; break;
            case ShadingModel::Foliage:      terrainMatFlags |= kMatFlagShadingFoliage; break;
            case ShadingModel::Unlit:        terrainMatFlags |= kMatFlagShadingUnlit; break;
            case ShadingModel::Eye:          terrainMatFlags |= kMatFlagShadingEye; break;
            default: break;
            }
        }
        if (terrainCdlodActive && m_terrainNodesBuf && m_terrainVisiblePatchesBuf &&
            m_terrainShadowPatchesBuf && m_terrainIndirectArgsBuf && m_terrainStatsBuf)
        {
            m_cmdCtx.beginGpuPass("TerrainCdlodCull");
            m_cmdCtx.transition(m_terrainNodesBuf.Get(),          m_terrainNodesState,          D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_terrainVisiblePatchesBuf.Get(), m_terrainVisiblePatchesState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_terrainShadowPatchesBuf.Get(),  m_terrainShadowPatchesState,  D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_terrainIndirectArgsBuf.Get(),   m_terrainIndirectArgsState,   D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_terrainStatsBuf.Get(),          m_terrainStatsState,          D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            for (u32 mip = 0; mip < 5; ++mip)
                m_cmdCtx.transition(m_hizMips[mip].native(), m_hizMips[mip].state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();

            const f32 worldSpan = (std::max)(m_terrainWorldWidth, m_terrainWorldDepth);
            const f32 r4 = (std::max)(worldSpan * 0.18f, 22.0f);
            const f32 r3 = r4 * 2.15f;
            const f32 r2 = r3 * 2.15f;
            const f32 r1 = r2 * 2.15f;
            const f32 r0 = r1 * 2.15f;

            TerrainCullCBData tcb{};
            tcb.prevViewProj = m_hizHistoryValid ? m_prevUnjitteredViewProj : unjitteredViewProj;
            for (u32 p = 0; p < 6; ++p)
                tcb.frustumPlanes[p] = Vec4(frustum.planes[p].normal, frustum.planes[p].d);
            tcb.cameraPosAndNodeCount = Vec4(camera.position, static_cast<f32>(m_terrainNodeCount));
            tcb.lodRanges0            = Vec4(r0, r1, r2, r3);
            tcb.lodRanges1            = Vec4(r4, 0.0f, 5.0f, m_settings.frustumCulling ? 1.0f : 0.0f);
            tcb.hizParams             = Vec4(
                static_cast<f32>(m_hizMips[0].extent().width),
                static_cast<f32>(m_hizMips[0].extent().height),
                hiZActiveThisFrame ? 1.0f : 0.0f,
                0.0025f);
            const auto tcbAlloc = m_uploadRing.allocateConstant(frameSlot, tcb);

            cmd->SetComputeRootSignature(m_terrainCdlodCullRS.Get());
            cmd->SetComputeRootConstantBufferView(0, tcbAlloc.gpuAddress);
            cmd->SetComputeRootShaderResourceView(1, m_terrainNodesBuf->GetGPUVirtualAddress());
            for (u32 mip = 0; mip < 5; ++mip)
                cmd->SetComputeRootDescriptorTable(2 + mip, m_hizMips[mip].srv().gpu);
            cmd->SetComputeRootUnorderedAccessView(7,  m_terrainVisiblePatchesBuf->GetGPUVirtualAddress());
            cmd->SetComputeRootUnorderedAccessView(8,  m_terrainShadowPatchesBuf->GetGPUVirtualAddress());
            cmd->SetComputeRootUnorderedAccessView(9,  m_terrainIndirectArgsBuf->GetGPUVirtualAddress());
            cmd->SetComputeRootUnorderedAccessView(10, m_terrainStatsBuf->GetGPUVirtualAddress());

            cmd->SetPipelineState(m_terrainCdlodResetPso.Get());
            cmd->Dispatch(1u, 1u, 1u);

            m_cmdCtx.uavBarrier(m_terrainIndirectArgsBuf.Get());
            m_cmdCtx.uavBarrier(m_terrainStatsBuf.Get());
            m_cmdCtx.flushBarriers();

            cmd->SetPipelineState(m_terrainCdlodCullPso.Get());
            cmd->Dispatch((m_terrainNodeCount + 63u) / 64u, 1u, 1u);

            m_cmdCtx.transition(m_terrainVisiblePatchesBuf.Get(), m_terrainVisiblePatchesState,
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_terrainShadowPatchesBuf.Get(),  m_terrainShadowPatchesState,
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_terrainIndirectArgsBuf.Get(), m_terrainIndirectArgsState, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
            m_cmdCtx.transition(m_terrainStatsBuf.Get(),        m_terrainStatsState,        D3D12_RESOURCE_STATE_COPY_SOURCE);
            m_cmdCtx.flushBarriers();

            if (m_terrainStatsReadback[frameSlot])
            {
                cmd->CopyBufferRegion(m_terrainStatsReadback[frameSlot].Get(), 0, m_terrainStatsBuf.Get(), 0, 16ull);
                m_hasTerrainStatsReadback[frameSlot] = true;
            }
            m_cmdCtx.transition(m_terrainStatsBuf.Get(), m_terrainStatsState, D3D12_RESOURCE_STATE_COMMON);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();

            TerrainRenderCBData trcb{};
            trcb.terrainBounds    = m_terrainHeightBounds;
            trcb.terrainTexelWorld = Vec4(1.0f / 512.0f, m_terrainWorldWidth / 512.0f, m_terrainWorldDepth / 512.0f, 0.0f);
            trcb.terrainPbrParams = terrainCdlodMat
                ? Vec4(terrainCdlodMat->metallic, terrainCdlodMat->roughness, terrainCdlodMat->ao, terrainCdlodMat->normalStrength)
                : Vec4(0.0f, 0.85f, 1.0f, 1.0f);
            trcb.terrainStyleParams0 = terrainCdlodMat
                ? Vec4(terrainCdlodMat->toonSteps, terrainCdlodMat->toonSmoothness, terrainCdlodMat->rimStrength, terrainCdlodMat->foliageTranslucency)
                : Vec4(3.0f, 0.08f, 0.45f, 0.0f);
            trcb.terrainMeta[0] = terrainCdlodMat ? assets.bindlessIndexOf(terrainCdlodMat->normalTexture, fallbackNormalIdx) : fallbackNormalIdx;
            trcb.terrainMeta[1] = terrainMatFlags;
            trcb.terrainMeta[2] = 0u;
            trcb.terrainMeta[3] = terrainCdlodSelected ? 1u : 0u;
            terrainRenderCbAddr = m_uploadRing.allocateConstant(frameSlot, trcb).gpuAddress;
        }
        else
        {
            m_hasTerrainStatsReadback[frameSlot] = false;
        }

        D3D12_GPU_VIRTUAL_ADDRESS vtPageTableGpuAddr = m_vtPass.pageTableGpuAddress();
        VtCBData vtCbDefault{};
        vtCbDefault.params      = Vec4(0.0f, 8192.0f, 3.0f, static_cast<f32>(kVtAtlasPagesPerAxis));
        vtCbDefault.worldBounds = m_terrainHeightBounds;
        vtCbDefault.frameMeta[0] = m_frameIndex;
        vtCbDefault.frameMeta[1] = kVtTotalVirtualTiles;
        auto vtCbAlloc = m_uploadRing.allocateConstant(frameSlot, vtCbDefault);
        const auto vtOffAlloc = vtCbAlloc;

        if (m_vtPass.resourcesReady())
        {
            m_cmdCtx.transition(m_vtPass.atlas().native(), m_vtPass.atlas().state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            if (m_vtPass.feedbackBuffer())
                m_cmdCtx.transition(m_vtPass.feedbackBuffer(), m_vtFeedbackState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();
        }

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

            if (terrainCdlodActive && terrainCdlodCastShadows && m_terrainCdlodShadowPso &&
                terrainRenderCbAddr != 0 && m_terrainHeightMap.isValid() && m_terrainSplatMap.isValid())
            {
                m_cmdCtx.transition(m_terrainHeightMap.native(), m_terrainHeightMap.state(),
                    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.transition(m_terrainSplatMap.native(),  m_terrainSplatMap.state(),
                    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.flushBarriers();

                cmd->SetGraphicsRootSignature(m_terrainCdlodRS.Get());
                cmd->SetPipelineState(m_terrainCdlodShadowPso.Get());
                cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                cmd->IASetVertexBuffers(0, 0, nullptr);
                cmd->IASetIndexBuffer(&m_terrainPatchIbv);
                cmd->SetGraphicsRootConstantBufferView(0, frameCbAlloc.gpuAddress);
                cmd->SetGraphicsRootConstantBufferView(1, terrainRenderCbAddr);
                cmd->SetGraphicsRootShaderResourceView(3, m_terrainShadowPatchesBuf->GetGPUVirtualAddress());
                cmd->SetGraphicsRootDescriptorTable(4, m_terrainHeightMap.srv().gpu);
                cmd->SetGraphicsRootDescriptorTable(5, m_terrainSplatMap.srv().gpu);
                cmd->SetGraphicsRootDescriptorTable(6, m_snowTrailMap.srv().gpu);
                cmd->SetGraphicsRootDescriptorTable(7, m_device.srvHeap().handleAt(0).gpu);
                if (m_vtPass.resourcesReady() && m_vtPass.feedbackBuffer())
                {
                    cmd->SetGraphicsRootShaderResourceView(8, vtPageTableGpuAddr);
                    cmd->SetGraphicsRootDescriptorTable(9, m_vtPass.atlasSrv().gpu);
                    cmd->SetGraphicsRootDescriptorTable(10, m_vtPass.feedbackUav().gpu);
                    cmd->SetGraphicsRootConstantBufferView(11, vtOffAlloc.gpuAddress);
                }

                for (u32 c = 0; c < 4u; ++c)
                {
                    const LONG ox = static_cast<LONG>((c % 2u) * tileRes);
                    const LONG oy = static_cast<LONG>((c / 2u) * tileRes);
                    const D3D12_VIEWPORT qVp{ static_cast<f32>(ox), static_cast<f32>(oy), static_cast<f32>(tileRes), static_cast<f32>(tileRes), 0.0f, 1.0f };
                    const D3D12_RECT qSc{ ox, oy, ox + static_cast<LONG>(tileRes), oy + static_cast<LONG>(tileRes) };
                    cmd->RSSetViewports(1, &qVp);
                    cmd->RSSetScissorRects(1, &qSc);

                    TerrainCascadeCBData ccb{ Mat4::identity(), c, 0u, { 0u, 0u } };
                    const auto ccbAlloc = m_uploadRing.allocateConstant(frameSlot, ccb);
                    cmd->SetGraphicsRootConstantBufferView(2, ccbAlloc.gpuAddress);
                    cmd->ExecuteIndirect(m_drawIndexedSig.Get(), 1, m_terrainIndirectArgsBuf.Get(),
                        sizeof(D3D12_DRAW_INDEXED_ARGUMENTS), nullptr, 0);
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
        // PASS 1.2: Acheron 26.0 — 4-Clipmap Toroidal VSM & Dirty Page Rasterization
        // =====================================================================
        bool vsmActiveThisFrame = false;
        u32  vsmDirtyRendered   = 0;
        u32  vsmCachedHits      = 0;
        u32  vsmResidentCount   = 0;
        D3D12_GPU_VIRTUAL_ADDRESS vsmPageTableGpuAddr = m_vsmPass.pageTableGpuAddress();
        VsmCBData vsmCb{};
        for (u32 c = 0; c < kVsmClipmaps; ++c)
        {
            vsmCb.clipmapViewProj[c] = Mat4::identity();
            vsmCb.toroidalOrigin[c][0] = 0;
            vsmCb.toroidalOrigin[c][1] = 0;
            vsmCb.toroidalOrigin[c][2] = static_cast<i32>(vpExt.width);
            vsmCb.toroidalOrigin[c][3] = static_cast<i32>(vpExt.height);
        }
        vsmCb.params = Vec4(0.0f, static_cast<f32>(kVsmPagesPerAxis), static_cast<f32>(kVsmAtlasPagesPerAxis), static_cast<f32>(kVsmPageTexels));
        vsmCb.clipmapTexelWorld = Vec4(0.02f, 0.05f, 0.12f, 0.25f);

        if (env.shadowsEnabled && m_settings.virtualShadowMapsEnabled && m_vsmPass.resourcesReady())
        {
            vsmActiveThisFrame = true;
            const std::array<f32, 4> vsmClipRadii  = { 14.0f, 32.0f, 72.0f, (std::max)(baseHalf * 3.8f, 165.0f) };
            const std::array<f32, 4> vsmClipFwdOff = { 6.0f, 18.0f, 40.0f, 76.0f };

            const Vec3 zAxis = (-activeLightDir).normalized();
            const Vec3 upRef = (std::abs(activeLightDir.y) > 0.98f) ? Vec3::unitZ() : Vec3::unitY();
            const Vec3 xAxis = Vec3::cross(upRef, zAxis).normalized();
            const Vec3 yAxis = Vec3::cross(zAxis, xAxis);

            const bool sunChanged = !m_vsmCacheValid || Vec3::dot(activeLightDir, m_vsmPrevSunDir) < 0.99999f;
            if (sunChanged)
            {
                for (auto& vpSlot : m_vsmVirtualPages)
                {
                    vpSlot.physSlot = -1;
                    vpSlot.valid    = false;
                    vpSlot.dirty    = true;
                }
                for (auto& pp : m_vsmPhysicalPool)
                {
                    pp.ownerVirtualIdx = -1;
                    pp.lastUseTick     = 0;
                }
            }

            std::array<i32, 4> curOriginX{};
            std::array<i32, 4> curOriginY{};
            std::array<f32, 4> curZAnchor{};
            std::array<f32, 4> clipTexelWorld{};
            std::array<Mat4, 4> clipmapVPs{};

            for (u32 c = 0; c < kVsmClipmaps; ++c)
            {
                const f32 R     = vsmClipRadii[c];
                const f32 pageW = (2.0f * R) / static_cast<f32>(kVsmPagesPerAxis);
                clipTexelWorld[c] = (2.0f * R) / static_cast<f32>(kVsmPagesPerAxis * kVsmPageTexels);

                const Vec3 focus = camera.position + camera.forward * vsmClipFwdOff[c];
                const f32  fLx   = Vec3::dot(focus, xAxis);
                const f32  fLy   = Vec3::dot(focus, yAxis);
                const f32  cLz   = Vec3::dot(camera.position, zAxis);

                curOriginX[c] = static_cast<i32>(std::floor((fLx - R) / pageW + 0.5f));
                curOriginY[c] = static_cast<i32>(std::floor(-(fLy + R) / pageW + 0.5f));
                curZAnchor[c] = std::floor(cLz / 64.0f + 0.5f) * 64.0f;

                const f32 centerX = (static_cast<f32>(curOriginX[c]) + 8.0f) * pageW;
                const f32 centerY = -(static_cast<f32>(curOriginY[c]) + 8.0f) * pageW;
                const Vec3 focusSnapped = xAxis * centerX + yAxis * centerY + zAxis * curZAnchor[c];
                const f32 backDist = (std::max)(R * 2.5f + 80.0f, 220.0f);
                const f32 farDist  = backDist + (std::max)(R * 3.5f + 160.0f, 320.0f);
                const Vec3 eye = focusSnapped - zAxis * backDist;
                clipmapVPs[c] = Mat4::lookAtLH(eye, focusSnapped, upRef) *
                                Mat4::orthographicLH(2.0f * R, 2.0f * R, 0.5f, farDist);

                const bool zChanged = sunChanged || (std::abs(curZAnchor[c] - m_vsmPrevZAnchor[c]) > 0.5f);
                for (u32 ly = 0; ly < kVsmPagesPerAxis; ++ly)
                {
                    for (u32 lx = 0; lx < kVsmPagesPerAxis; ++lx)
                    {
                        const i32 wx   = curOriginX[c] + static_cast<i32>(lx);
                        const i32 wy   = curOriginY[c] + static_cast<i32>(ly);
                        const u32 torX = static_cast<u32>(wx & 15);
                        const u32 torY = static_cast<u32>(wy & 15);
                        const u32 vIdx = c * kVsmVirtualPagesPerClip + torY * kVsmPagesPerAxis + torX;
                        VsmVirtualPage& slot = m_vsmVirtualPages[vIdx];
                        if (zChanged || slot.worldX != wx || slot.worldY != wy)
                        {
                            slot.worldX = wx;
                            slot.worldY = wy;
                            slot.valid  = false;
                            slot.dirty  = true;
                        }
                    }
                }

                vsmCb.clipmapViewProj[c] = clipmapVPs[c];
                vsmCb.toroidalOrigin[c][0] = curOriginX[c];
                vsmCb.toroidalOrigin[c][1] = curOriginY[c];
                vsmCb.toroidalOrigin[c][2] = static_cast<i32>(vpExt.width);
                vsmCb.toroidalOrigin[c][3] = static_cast<i32>(vpExt.height);
                m_vsmPrevOriginX[c] = curOriginX[c];
                m_vsmPrevOriginY[c] = curOriginY[c];
                m_vsmPrevZAnchor[c] = curZAnchor[c];
            }
            vsmCb.params = Vec4(1.0f, static_cast<f32>(kVsmPagesPerAxis), static_cast<f32>(kVsmAtlasPagesPerAxis), static_cast<f32>(kVsmPageTexels));
            vsmCb.clipmapTexelWorld = Vec4(clipTexelWorld[0], clipTexelWorld[1], clipTexelWorld[2], clipTexelWorld[3]);

            // Mark pages overlapping dynamic skinned casters dirty (clipmaps 0..1)
            for (const auto& item : m_opaqueItems)
            {
                if (!item.castShadows || !item.isSkinned || !item.worldAabb.isValid()) continue;
                const Vec3& bmin = item.worldAabb.min;
                const Vec3& bmax = item.worldAabb.max;
                for (u32 c = 0; c < 2u; ++c)
                {
                    f32 uMin = 2.0f, vMin = 2.0f, uMax = -1.0f, vMax = -1.0f;
                    for (int corner = 0; corner < 8; ++corner)
                    {
                        const Vec3 p(
                            (corner & 1) ? bmax.x : bmin.x,
                            (corner & 2) ? bmax.y : bmin.y,
                            (corner & 4) ? bmax.z : bmin.z);
                        const Vec4 lp = clipmapVPs[c].transformVec4(Vec4(p, 1.0f));
                        const f32 invW = 1.0f / (std::max)(std::abs(lp.w), 1e-5f);
                        const f32 pu = lp.x * invW * 0.5f + 0.5f;
                        const f32 pv = 0.5f - lp.y * invW * 0.5f;
                        uMin = (std::min)(uMin, pu); vMin = (std::min)(vMin, pv);
                        uMax = (std::max)(uMax, pu); vMax = (std::max)(vMax, pv);
                    }
                    if (uMax <= 0.0f || uMin >= 1.0f || vMax <= 0.0f || vMin >= 1.0f) continue;
                    const u32 lx0 = static_cast<u32>(std::clamp(static_cast<i32>(std::floor(uMin * 16.0f)), 0, 15));
                    const u32 ly0 = static_cast<u32>(std::clamp(static_cast<i32>(std::floor(vMin * 16.0f)), 0, 15));
                    const u32 lx1 = static_cast<u32>(std::clamp(static_cast<i32>(std::floor(uMax * 16.0f)), 0, 15));
                    const u32 ly1 = static_cast<u32>(std::clamp(static_cast<i32>(std::floor(vMax * 16.0f)), 0, 15));
                    for (u32 ly = ly0; ly <= ly1; ++ly)
                    {
                        for (u32 lx = lx0; lx <= lx1; ++lx)
                        {
                            const u32 torX = static_cast<u32>((curOriginX[c] + static_cast<i32>(lx)) & 15);
                            const u32 torY = static_cast<u32>((curOriginY[c] + static_cast<i32>(ly)) & 15);
                            m_vsmVirtualPages[c * kVsmVirtualPagesPerClip + torY * kVsmPagesPerAxis + torX].dirty = true;
                        }
                    }
                }
            }

            // Collect requested page indices from GPU VsmMarkReadback + cold-start camera seed
            std::array<bool, kVsmTotalVirtualPages> requestedMask{};
            if (m_hasVsmMarkReadback[frameSlot] && m_vsmMarkReadback[frameSlot])
            {
                D3D12_RANGE readRange{ 0, static_cast<usize>(kVsmTotalVirtualPages) * sizeof(u32) };
                const u32* mptr = nullptr;
                if (SUCCEEDED(m_vsmMarkReadback[frameSlot]->Map(0, &readRange, reinterpret_cast<void**>(const_cast<u32**>(&mptr)))) && mptr)
                {
                    for (u32 i = 0; i < kVsmTotalVirtualPages; ++i)
                    {
                        if (mptr[i] != 0u) requestedMask[i] = true;
                    }
                    D3D12_RANGE emptyRange{ 0, 0 };
                    m_vsmMarkReadback[frameSlot]->Unmap(0, &emptyRange);
                }
                m_hasVsmMarkReadback[frameSlot] = false;
            }
            if (sunChanged)
            {
                // Seed central 5x5 across clipmaps 0..2 and 4x4 of clipmap 3 on Frame 0
                for (u32 c = 0; c < kVsmClipmaps; ++c)
                {
                    const u32 lo = (c < 3u) ? 5u : 6u;
                    const u32 hi = (c < 3u) ? 10u : 10u;
                    for (u32 ly = lo; ly < hi; ++ly)
                    {
                        for (u32 lx = lo; lx < hi; ++lx)
                        {
                            const u32 torX = static_cast<u32>((curOriginX[c] + static_cast<i32>(lx)) & 15);
                            const u32 torY = static_cast<u32>((curOriginY[c] + static_cast<i32>(ly)) & 15);
                            requestedMask[c * kVsmVirtualPagesPerClip + torY * kVsmPagesPerAxis + torX] = true;
                        }
                    }
                }
            }

            struct VsmDirtyJob { u32 vIdx; u32 clipIdx; u32 lx; u32 ly; u32 physSlot; };
            std::vector<VsmDirtyJob> dirtyJobs;
            const u32 dirtyBudget = sunChanged ? 72u : 32u;
            dirtyJobs.reserve(dirtyBudget);

            for (u32 c = 0; c < kVsmClipmaps; ++c)
            {
                for (u32 ly = 0; ly < kVsmPagesPerAxis; ++ly)
                {
                    for (u32 lx = 0; lx < kVsmPagesPerAxis; ++lx)
                    {
                        const u32 torX = static_cast<u32>((curOriginX[c] + static_cast<i32>(lx)) & 15);
                        const u32 torY = static_cast<u32>((curOriginY[c] + static_cast<i32>(ly)) & 15);
                        const u32 vIdx = c * kVsmVirtualPagesPerClip + torY * kVsmPagesPerAxis + torX;
                        if (!requestedMask[vIdx]) continue;

                        VsmVirtualPage& vpSlot = m_vsmVirtualPages[vIdx];
                        if (vpSlot.physSlot >= 0 && vpSlot.valid && !vpSlot.dirty)
                        {
                            m_vsmPhysicalPool[static_cast<usize>(vpSlot.physSlot)].lastUseTick = ++m_vsmTick;
                            ++vsmCachedHits;
                            continue;
                        }
                        if (dirtyJobs.size() >= dirtyBudget) continue;

                        i32 targetPhys = vpSlot.physSlot;
                        if (targetPhys < 0)
                        {
                            u64 bestTick = UINT64_MAX;
                            i32 bestSlot = 0;
                            for (u32 p = 0; p < kVsmPhysicalPoolSize; ++p)
                            {
                                if (m_vsmPhysicalPool[p].ownerVirtualIdx < 0)
                                {
                                    bestSlot = static_cast<i32>(p);
                                    break;
                                }
                                if (m_vsmPhysicalPool[p].lastUseTick < bestTick)
                                {
                                    bestTick = m_vsmPhysicalPool[p].lastUseTick;
                                    bestSlot = static_cast<i32>(p);
                                }
                            }
                            const i32 oldOwner = m_vsmPhysicalPool[static_cast<usize>(bestSlot)].ownerVirtualIdx;
                            if (oldOwner >= 0 && static_cast<u32>(oldOwner) < kVsmTotalVirtualPages)
                            {
                                m_vsmVirtualPages[static_cast<usize>(oldOwner)].physSlot = -1;
                                m_vsmVirtualPages[static_cast<usize>(oldOwner)].valid    = false;
                            }
                            targetPhys = bestSlot;
                            m_vsmPhysicalPool[static_cast<usize>(targetPhys)].ownerVirtualIdx = static_cast<i32>(vIdx);
                            vpSlot.physSlot = targetPhys;
                        }
                        m_vsmPhysicalPool[static_cast<usize>(targetPhys)].lastUseTick = ++m_vsmTick;
                        dirtyJobs.push_back(VsmDirtyJob{ vIdx, c, lx, ly, static_cast<u32>(targetPhys) });
                    }
                }
            }

            if (sunChanged || !dirtyJobs.empty())
            {
                m_cmdCtx.beginGpuPass("VSMShadows");
                m_cmdCtx.transition(m_vsmPass.atlas().native(), m_vsmPass.atlas().state(), D3D12_RESOURCE_STATE_DEPTH_WRITE);
                m_cmdCtx.flushBarriers();

                const D3D12_CPU_DESCRIPTOR_HANDLE vsmDsv = m_vsmPass.atlasDsv().cpu;
                cmd->OMSetRenderTargets(0, nullptr, FALSE, &vsmDsv);
                if (sunChanged)
                {
                    cmd->ClearDepthStencilView(vsmDsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
                }

                for (const VsmDirtyJob& job : dirtyJobs)
                {
                    const u32 px = job.physSlot % kVsmAtlasPagesPerAxis;
                    const u32 py = job.physSlot / kVsmAtlasPagesPerAxis;
                    const LONG ox = static_cast<LONG>(px * kVsmPageTexels);
                    const LONG oy = static_cast<LONG>(py * kVsmPageTexels);
                    const D3D12_VIEWPORT pVp{ static_cast<f32>(ox), static_cast<f32>(oy),
                                              static_cast<f32>(kVsmPageTexels), static_cast<f32>(kVsmPageTexels), 0.0f, 1.0f };
                    const D3D12_RECT pSc{ ox, oy, ox + static_cast<LONG>(kVsmPageTexels), oy + static_cast<LONG>(kVsmPageTexels) };
                    cmd->RSSetViewports(1, &pVp);
                    cmd->RSSetScissorRects(1, &pSc);
                    if (!sunChanged)
                    {
                        cmd->ClearDepthStencilView(vsmDsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 1, &pSc);
                    }

                    Mat4 subRect = Mat4::identity();
                    subRect.m._11 = static_cast<f32>(kVsmPagesPerAxis);
                    subRect.m._22 = static_cast<f32>(kVsmPagesPerAxis);
                    subRect.m._41 = 15.0f - 2.0f * static_cast<f32>(job.lx);
                    subRect.m._42 = -(15.0f - 2.0f * static_cast<f32>(job.ly));
                    const Mat4 pageVP = clipmapVPs[job.clipIdx] * subRect;
                    const Frustum pageFrustum = Frustum::fromViewProj(pageVP);

                    cmd->SetGraphicsRootSignature(m_shadowRS.Get());
                    cmd->SetGraphicsRootDescriptorTable(3, m_device.srvHeap().handleAt(0).gpu);
                    cmd->SetGraphicsRootShaderResourceView(4, instancesGpuAddr);
                    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                    const auto shCb = m_uploadRing.allocateConstant(frameSlot, ShadowCBData{ pageVP, { elapsedTime, env.windStrength, 0.45f, 0.0f } });
                    cmd->SetGraphicsRootConstantBufferView(0, shCb.gpuAddress);

                    ID3D12PipelineState* boundShPso = nullptr;
                    const Mesh* boundShadowMesh = nullptr;
                    for (const auto& item : m_opaqueItems)
                    {
                        if (!item.castShadows) continue;
                        if (item.worldAabb.isValid() && !pageFrustum.intersects(item.worldAabb)) continue;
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
                        if (batch.combinedAabb.isValid() && !pageFrustum.intersects(batch.combinedAabb)) continue;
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

                    if (terrainCdlodActive && terrainCdlodCastShadows && m_terrainCdlodShadowPso &&
                        terrainRenderCbAddr != 0 && m_terrainHeightMap.isValid() && m_terrainSplatMap.isValid())
                    {
                        cmd->SetGraphicsRootSignature(m_terrainCdlodRS.Get());
                        cmd->SetPipelineState(m_terrainCdlodShadowPso.Get());
                        cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                        cmd->IASetVertexBuffers(0, 0, nullptr);
                        cmd->IASetIndexBuffer(&m_terrainPatchIbv);
                        cmd->SetGraphicsRootConstantBufferView(0, frameCbAlloc.gpuAddress);
                        cmd->SetGraphicsRootConstantBufferView(1, terrainRenderCbAddr);
                        TerrainCascadeCBData vcb{ pageVP, job.clipIdx, 1u, { 0u, 0u } };
                        const auto vcbAlloc = m_uploadRing.allocateConstant(frameSlot, vcb);
                        cmd->SetGraphicsRootConstantBufferView(2, vcbAlloc.gpuAddress);
                        cmd->SetGraphicsRootShaderResourceView(3, m_terrainShadowPatchesBuf->GetGPUVirtualAddress());
                        cmd->SetGraphicsRootDescriptorTable(4, m_terrainHeightMap.srv().gpu);
                        cmd->SetGraphicsRootDescriptorTable(5, m_terrainSplatMap.srv().gpu);
                        cmd->SetGraphicsRootDescriptorTable(6, m_snowTrailMap.srv().gpu);
                        cmd->SetGraphicsRootDescriptorTable(7, m_device.srvHeap().handleAt(0).gpu);
                        if (m_vtPass.resourcesReady() && m_vtPass.feedbackBuffer())
                        {
                            cmd->SetGraphicsRootShaderResourceView(8, vtPageTableGpuAddr);
                            cmd->SetGraphicsRootDescriptorTable(9, m_vtPass.atlasSrv().gpu);
                            cmd->SetGraphicsRootDescriptorTable(10, m_vtPass.feedbackUav().gpu);
                            cmd->SetGraphicsRootConstantBufferView(11, vtOffAlloc.gpuAddress);
                        }
                        cmd->ExecuteIndirect(m_drawIndexedSig.Get(), 1, m_terrainIndirectArgsBuf.Get(),
                            sizeof(D3D12_DRAW_INDEXED_ARGUMENTS), nullptr, 0);
                        ++shadowDraws;
                    }

                    m_vsmVirtualPages[job.vIdx].valid = true;
                    m_vsmVirtualPages[job.vIdx].dirty = false;
                    ++vsmDirtyRendered;
                }

                m_cmdCtx.transition(m_vsmPass.atlas().native(), m_vsmPass.atlas().state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.flushBarriers();
                m_cmdCtx.endGpuPass();
            }
            else
            {
                m_cmdCtx.transition(m_vsmPass.atlas().native(), m_vsmPass.atlas().state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.flushBarriers();
            }

            m_vsmPrevSunDir = activeLightDir;
            m_vsmCacheValid = true;

            // Upload 1,024-entry GPU VSM page table via UploadRingBuffer (zero GPU stall)
            const auto vsmPtAlloc = m_uploadRing.allocate(frameSlot, static_cast<u64>(kVsmTotalVirtualPages) * 4ull * sizeof(u32), 16);
            u32* vsmPtOut = static_cast<u32*>(vsmPtAlloc.cpuPtr);
            for (u32 i = 0; i < kVsmTotalVirtualPages; ++i)
            {
                const VsmVirtualPage& vpSlot = m_vsmVirtualPages[i];
                const bool res = (vpSlot.valid && vpSlot.physSlot >= 0);
                if (res) ++vsmResidentCount;
                const u32 p = res ? static_cast<u32>(vpSlot.physSlot) : 0u;
                vsmPtOut[i * 4u + 0u] = p % kVsmAtlasPagesPerAxis;
                vsmPtOut[i * 4u + 1u] = p / kVsmAtlasPagesPerAxis;
                vsmPtOut[i * 4u + 2u] = vpSlot.dirty ? 1u : 0u;
                vsmPtOut[i * 4u + 3u] = res ? 1u : 0u;
            }
            vsmPageTableGpuAddr = vsmPtAlloc.gpuAddress;
        }
        else if (m_vsmPass.resourcesReady())
        {
            m_cmdCtx.transition(m_vsmPass.atlas().native(), m_vsmPass.atlas().state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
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
        // PASS 1.9: GPU-Driven Frustum + 2-Pass Hi-Z Occlusion Culling -> ExecuteIndirect Buffer
        // =====================================================================
        bool gpuCullActive = false;
        D3D12_GPU_VIRTUAL_ADDRESS gpuCullBatchGpuAddr = 0;
        u32 gpuCullBatchCount = 0;
        if (m_settings.gpuDrivenCullingEnabled && m_gpuCullPso && m_indirectArgsBuf && m_cullCountersBuf && m_drawIndexedSig)
        {
            std::vector<GpuCullBatchData> cullBatches;
            cullBatches.reserve(256);

            for (auto& item : m_opaqueItems)
            {
                const bool handledByMeshlet = meshletPipelineActive && !item.isForwardOnly && !item.isSkinned && item.mesh && item.mesh->hasMeshlets();
                if (item.isForwardOnly || item.handledByVisBuffer || handledByMeshlet || cullBatches.size() >= kMaxGpuCullBatches)
                {
                    item.gpuCullIndex = UINT32_MAX;
                    continue;
                }
                item.gpuCullIndex = static_cast<u32>(cullBatches.size());
                const bool validBox = item.worldAabb.isValid();
                GpuCullBatchData b{};
                b.aabbMin = validBox ? Vec4(item.worldAabb.min, 0.0f) : Vec4(0.0f, 0.0f, 0.0f, 0.0f);
                b.aabbMax = validBox ? Vec4(item.worldAabb.max, 0.0f) : Vec4(0.0f, 0.0f, 0.0f, 0.0f);
                b.drawMeta[0] = item.indexCount;
                b.drawMeta[1] = 1u;
                b.drawMeta[2] = item.indexStart;
                b.drawMeta[3] = 0u;
                cullBatches.push_back(b);
            }
            for (auto& batch : m_instancedBatches)
            {
                const bool handledByMeshlet = meshletPipelineActive && batch.mesh && batch.mesh->hasMeshlets();
                if (batch.handledByVisBuffer || handledByMeshlet || cullBatches.size() >= kMaxGpuCullBatches)
                {
                    batch.gpuCullIndex = UINT32_MAX;
                    continue;
                }
                batch.gpuCullIndex = static_cast<u32>(cullBatches.size());
                const bool validBox = batch.combinedAabb.isValid();
                GpuCullBatchData b{};
                b.aabbMin = validBox ? Vec4(batch.combinedAabb.min, 0.0f) : Vec4(0.0f, 0.0f, 0.0f, 0.0f);
                b.aabbMax = validBox ? Vec4(batch.combinedAabb.max, 0.0f) : Vec4(0.0f, 0.0f, 0.0f, 0.0f);
                b.drawMeta[0] = batch.indexCount;
                b.drawMeta[1] = batch.instanceCount;
                b.drawMeta[2] = batch.indexStart;
                b.drawMeta[3] = 0u;
                cullBatches.push_back(b);
            }

            if (!cullBatches.empty())
            {
                gpuCullActive = true;
                m_cmdCtx.beginGpuPass("GpuCullIndirect");

                // Zero atomic counters buffer cleanly via UploadRing -> COPY_DEST
                const u32 zeroData[4] = { 0u, 0u, 0u, 0u };
                const auto zeroAlloc = m_uploadRing.allocate(frameSlot, sizeof(zeroData), 16);
                std::memcpy(zeroAlloc.cpuPtr, zeroData, sizeof(zeroData));

                m_cmdCtx.transition(m_cullCountersBuf.Get(), m_cullCountersState, D3D12_RESOURCE_STATE_COPY_DEST);
                m_cmdCtx.flushBarriers();
                cmd->CopyBufferRegion(m_cullCountersBuf.Get(), 0, m_uploadRing.native(), zeroAlloc.offset, sizeof(zeroData));

                m_cmdCtx.transition(m_cullCountersBuf.Get(), m_cullCountersState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                m_cmdCtx.transition(m_indirectArgsBuf.Get(), m_indirectArgsState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                m_cmdCtx.transition(m_occludedFlagsBuf.Get(), m_occludedFlagsState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                for (u32 mip = 0; mip < 5; ++mip)
                {
                    m_cmdCtx.transition(m_hizMips[mip].native(), m_hizMips[mip].state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                }
                m_cmdCtx.flushBarriers();

                const auto batchAlloc = m_uploadRing.allocate(frameSlot, cullBatches.size() * sizeof(GpuCullBatchData), 16);
                std::memcpy(batchAlloc.cpuPtr, cullBatches.data(), cullBatches.size() * sizeof(GpuCullBatchData));
                gpuCullBatchGpuAddr = batchAlloc.gpuAddress;
                gpuCullBatchCount   = static_cast<u32>(cullBatches.size());

                GpuCullCBData cullCb{};
                cullCb.prevViewProj = m_hizHistoryValid ? m_prevUnjitteredViewProj : unjitteredViewProj;
                for (u32 p = 0; p < 6; ++p)
                {
                    cullCb.frustumPlanes[p] = Vec4(frustum.planes[p].normal, frustum.planes[p].d);
                }
                cullCb.hizParams = Vec4(
                    static_cast<f32>(m_hizMips[0].extent().width),
                    static_cast<f32>(m_hizMips[0].extent().height),
                    hiZActiveThisFrame ? 1.0f : 0.0f,
                    0.0012f);
                cullCb.batchMeta[0] = gpuCullBatchCount;
                cullCb.batchMeta[1] = m_settings.frustumCulling ? 1u : 0u;
                cullCb.batchMeta[2] = 0u;
                cullCb.batchMeta[3] = 0u;
                const auto cullCbAlloc = m_uploadRing.allocateConstant(frameSlot, cullCb);

                cmd->SetComputeRootSignature(m_gpuCullRS.Get());
                cmd->SetPipelineState(m_gpuCullPso.Get());
                cmd->SetComputeRootConstantBufferView(0, cullCbAlloc.gpuAddress);
                cmd->SetComputeRootShaderResourceView(1, gpuCullBatchGpuAddr);
                for (u32 mip = 0; mip < 5; ++mip)
                {
                    cmd->SetComputeRootDescriptorTable(2 + mip, m_hizMips[mip].srv().gpu);
                }
                cmd->SetComputeRootUnorderedAccessView(7, m_indirectArgsBuf->GetGPUVirtualAddress());
                cmd->SetComputeRootUnorderedAccessView(8, m_cullCountersBuf->GetGPUVirtualAddress());
                cmd->SetComputeRootUnorderedAccessView(9, m_occludedFlagsBuf->GetGPUVirtualAddress());
                cmd->Dispatch((gpuCullBatchCount + 63u) / 64u, 1, 1);

                m_cmdCtx.transition(m_indirectArgsBuf.Get(), m_indirectArgsState, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
                m_cmdCtx.transition(m_cullCountersBuf.Get(), m_cullCountersState, D3D12_RESOURCE_STATE_COPY_SOURCE);
                m_cmdCtx.flushBarriers();
                if (m_cullCountersReadback[frameSlot])
                {
                    cmd->CopyBufferRegion(m_cullCountersReadback[frameSlot].Get(), 0, m_cullCountersBuf.Get(), 0, 16);
                    m_hasCullReadback[frameSlot] = true;
                }
                m_cmdCtx.endGpuPass();
            }
            else
            {
                m_hasCullReadback[frameSlot] = false;
            }
        }
        else
        {
            m_hasCullReadback[frameSlot] = false;
        }

        // =====================================================================
        // PASS 1.95: Acheron 26.0 — Multi-Mip Streaming VT Resolve, GPU Tile Bake & Clear
        // =====================================================================
        bool vtActiveThisFrame = false;
        u32  vtResidentCount   = 0;
        u32  vtBakedThisFrame  = 0;
        u32  vtMissesThisFrame = 0;

        if (m_settings.virtualTexturingEnabled && m_vtPass.resourcesReady() && m_vtPass.feedbackBuffer() &&
            m_vtTileBakeRS && m_vtFeedbackClearPso && m_vtTileBakePso && m_terrainHeightBounds.z > 1e-6f)
        {
            vtActiveThisFrame = true;
            static constexpr u32 kVtMipOff[4] = { 0u, 4096u, 5120u, 5376u };
            static constexpr u32 kVtMipDim[4] = { 64u, 32u, 16u, 8u };

            const bool vtParamsChanged = !m_vtCacheValid ||
                std::abs(env.snowCoverage - m_vtBakedSnow) > 0.01f ||
                std::abs(env.waterLevel   - m_vtBakedWaterLevel) > 0.05f ||
                (terrainMatFlags != m_vtBakedMatFlags);

            std::vector<VtBakeJob> bakeJobs;
            if (vtParamsChanged)
            {
                std::fill(m_vtVirtualTiles.begin(), m_vtVirtualTiles.end(), VtVirtualTile{});
                for (u32 p = 0; p < kVtPhysicalPoolSize; ++p)
                {
                    m_vtPhysicalPool[p].ownerTileIdx = -1;
                    m_vtPhysicalPool[p].lastUseTick  = 0;
                    m_vtPhysicalPool[p].pinned       = (p < kVtPinnedMip3Count);
                }
                bakeJobs.reserve(kVtPinnedMip3Count);
                for (u32 y = 0; y < 8u; ++y)
                {
                    for (u32 x = 0; x < 8u; ++x)
                    {
                        const u32 flatIdx  = kVtMipOff[3] + y * 8u + x;
                        const u32 physSlot = y * 8u + x;
                        m_vtPhysicalPool[physSlot].ownerTileIdx = static_cast<i32>(flatIdx);
                        m_vtPhysicalPool[physSlot].lastUseTick  = ++m_vtTick;
                        m_vtVirtualTiles[flatIdx].physSlot      = static_cast<i32>(physSlot);
                        m_vtVirtualTiles[flatIdx].resident      = true;
                        bakeJobs.push_back(VtBakeJob{ x, y, 3u, physSlot });
                    }
                }
                m_vtBakedSnow       = env.snowCoverage;
                m_vtBakedWaterLevel = env.waterLevel;
                m_vtBakedMatFlags   = terrainMatFlags;
                m_vtCacheValid      = true;
                m_hasVtReadback[frameSlot] = false;
            }
            else if (m_hasVtReadback[frameSlot] && m_vtReadback[frameSlot])
            {
                D3D12_RANGE readRange{ 0, static_cast<usize>(m_vtPass.feedbackBytes()) };
                const u32* fb = nullptr;
                if (SUCCEEDED(m_vtReadback[frameSlot]->Map(0, &readRange, reinterpret_cast<void**>(const_cast<u32**>(&fb)))) && fb)
                {
                    struct VtMiss { u32 flatIdx; u32 x; u32 y; u32 mip; };
                    std::vector<VtMiss> misses;
                    misses.reserve(128);

                    const u32 count = (std::min)(kVtTotalVirtualTiles, static_cast<u32>(m_vtPass.feedbackBytes() / sizeof(u32)));
                    for (u32 flatIdx = 0; flatIdx < count; ++flatIdx)
                    {
                        if (fb[flatIdx] == 0u) continue;
                        VtVirtualTile& vt = m_vtVirtualTiles[flatIdx];
                        if (vt.resident && vt.physSlot >= 0)
                        {
                            m_vtPhysicalPool[static_cast<usize>(vt.physSlot)].lastUseTick = ++m_vtTick;
                            continue;
                        }
                        u32 mip = 0u;
                        for (u32 m = 0; m < 4u; ++m)
                        {
                            const u32 dim = kVtMipDim[m];
                            if (flatIdx >= kVtMipOff[m] && flatIdx < kVtMipOff[m] + dim * dim)
                            {
                                mip = m;
                                break;
                            }
                        }
                        const u32 rel = flatIdx - kVtMipOff[mip];
                        const u32 dim = kVtMipDim[mip];
                        misses.push_back(VtMiss{ flatIdx, rel % dim, rel / dim, mip });
                    }
                    D3D12_RANGE emptyRange{ 0, 0 };
                    m_vtReadback[frameSlot]->Unmap(0, &emptyRange);
                    m_hasVtReadback[frameSlot] = false;

                    vtMissesThisFrame = static_cast<u32>(misses.size());
                    if (!misses.empty())
                    {
                        std::sort(misses.begin(), misses.end(), [](const VtMiss& a, const VtMiss& b) {
                            return a.mip > b.mip; // coarsest fallback mips first
                        });
                        const u32 bakeBudget = (std::min<u32>)(16u, static_cast<u32>(misses.size()));
                        bakeJobs.reserve(bakeBudget);
                        for (u32 i = 0; i < bakeBudget; ++i)
                        {
                            const VtMiss& miss = misses[i];
                            if (m_vtVirtualTiles[miss.flatIdx].resident) continue;

                            u64 bestTick = UINT64_MAX;
                            u32 bestSlot = kVtPinnedMip3Count;
                            for (u32 p = kVtPinnedMip3Count; p < kVtPhysicalPoolSize; ++p)
                            {
                                if (m_vtPhysicalPool[p].ownerTileIdx < 0)
                                {
                                    bestSlot = p;
                                    break;
                                }
                                if (m_vtPhysicalPool[p].lastUseTick < bestTick)
                                {
                                    bestTick = m_vtPhysicalPool[p].lastUseTick;
                                    bestSlot = p;
                                }
                            }
                            const i32 oldOwner = m_vtPhysicalPool[bestSlot].ownerTileIdx;
                            if (oldOwner >= 0 && static_cast<u32>(oldOwner) < kVtTotalVirtualTiles)
                            {
                                m_vtVirtualTiles[static_cast<usize>(oldOwner)].physSlot = -1;
                                m_vtVirtualTiles[static_cast<usize>(oldOwner)].resident = false;
                            }
                            m_vtPhysicalPool[bestSlot].ownerTileIdx = static_cast<i32>(miss.flatIdx);
                            m_vtPhysicalPool[bestSlot].lastUseTick  = ++m_vtTick;
                            m_vtVirtualTiles[miss.flatIdx].physSlot = static_cast<i32>(bestSlot);
                            m_vtVirtualTiles[miss.flatIdx].resident = true;
                            bakeJobs.push_back(VtBakeJob{ miss.x, miss.y, miss.mip, bestSlot });
                        }
                    }
                }
                else
                {
                    m_hasVtReadback[frameSlot] = false;
                }
            }

            m_cmdCtx.beginGpuPass("StreamingVtBakeAndClear");
            m_cmdCtx.transition(m_terrainHeightMap.native(), m_terrainHeightMap.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_terrainSplatMap.native(),  m_terrainSplatMap.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_vtPass.atlas().native(), m_vtPass.atlas().state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_vtPass.feedbackBuffer(), m_vtFeedbackState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            VtBakeCBData bakeCb{};
            bakeCb.terrainBounds = m_terrainHeightBounds;
            bakeCb.terrainSize   = Vec4(m_terrainWorldWidth, m_terrainWorldDepth, env.snowCoverage, env.waterLevel);
            bakeCb.bakeMeta[0]   = static_cast<u32>(bakeJobs.size());
            bakeCb.bakeMeta[1]   = kVtTotalVirtualTiles;
            bakeCb.bakeMeta[2]   = terrainMatFlags;
            bakeCb.bakeMeta[3]   = kVtAtlasPagesPerAxis;
            const auto bakeCbAlloc = m_uploadRing.allocateConstant(frameSlot, bakeCb);

            D3D12_GPU_VIRTUAL_ADDRESS bakeJobsGpuAddr = m_vtPass.pageTableGpuAddress();
            if (!bakeJobs.empty())
            {
                const auto jobsAlloc = m_uploadRing.allocate(frameSlot, bakeJobs.size() * sizeof(VtBakeJob), 16);
                std::memcpy(jobsAlloc.cpuPtr, bakeJobs.data(), bakeJobs.size() * sizeof(VtBakeJob));
                bakeJobsGpuAddr = jobsAlloc.gpuAddress;
            }

            cmd->SetComputeRootSignature(m_vtTileBakeRS.Get());
            cmd->SetComputeRootConstantBufferView(0, bakeCbAlloc.gpuAddress);
            cmd->SetComputeRootShaderResourceView(1, bakeJobsGpuAddr);
            cmd->SetComputeRootDescriptorTable(2, m_terrainHeightMap.srv().gpu);
            cmd->SetComputeRootDescriptorTable(3, m_terrainSplatMap.srv().gpu);
            cmd->SetComputeRootDescriptorTable(4, m_vtPass.atlasUav().gpu);
            cmd->SetComputeRootDescriptorTable(5, m_vtPass.feedbackUav().gpu);

            cmd->SetPipelineState(m_vtFeedbackClearPso.Get());
            cmd->Dispatch((kVtTotalVirtualTiles + 63u) / 64u, 1u, 1u);
            m_cmdCtx.uavBarrier(m_vtPass.feedbackBuffer());
            m_cmdCtx.flushBarriers();

            if (!bakeJobs.empty())
            {
                cmd->SetPipelineState(m_vtTileBakePso.Get());
                cmd->Dispatch(16u, 16u, static_cast<u32>(bakeJobs.size()));
                m_cmdCtx.uavBarrier(m_vtPass.atlas().native());
                vtBakedThisFrame = static_cast<u32>(bakeJobs.size());
            }

            m_cmdCtx.transition(m_vtPass.atlas().native(), m_vtPass.atlas().state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();

            // Upload 5,440-entry GPU VT page table via UploadRingBuffer
            const auto vtPtAlloc = m_uploadRing.allocate(frameSlot, static_cast<u64>(kVtTotalVirtualTiles) * 4ull * sizeof(u32), 16);
            u32* vtPtOut = static_cast<u32*>(vtPtAlloc.cpuPtr);
            for (u32 i = 0; i < kVtTotalVirtualTiles; ++i)
            {
                const VtVirtualTile& vt = m_vtVirtualTiles[i];
                const bool res = (vt.resident && vt.physSlot >= 0);
                if (res) ++vtResidentCount;
                const u32 p = res ? static_cast<u32>(vt.physSlot) : 0u;
                u32 mip = 0u;
                for (u32 m = 0; m < 4u; ++m)
                {
                    const u32 dim = kVtMipDim[m];
                    if (i >= kVtMipOff[m] && i < kVtMipOff[m] + dim * dim) { mip = m; break; }
                }
                vtPtOut[i * 4u + 0u] = p % kVtAtlasPagesPerAxis;
                vtPtOut[i * 4u + 1u] = p / kVtAtlasPagesPerAxis;
                vtPtOut[i * 4u + 2u] = mip;
                vtPtOut[i * 4u + 3u] = res ? 1u : 0u;
            }
            vtPageTableGpuAddr = vtPtAlloc.gpuAddress;

            VtCBData vtActiveCb{};
            vtActiveCb.params       = Vec4(1.0f, 8192.0f, 3.0f, static_cast<f32>(kVtAtlasPagesPerAxis));
            vtActiveCb.worldBounds  = m_terrainHeightBounds;
            vtActiveCb.frameMeta[0] = m_frameIndex;
            vtActiveCb.frameMeta[1] = kVtTotalVirtualTiles;
            vtCbAlloc = m_uploadRing.allocateConstant(frameSlot, vtActiveCb);
        }

        // =====================================================================
        // PASS 2: Deferred PBR G-Buffer Geometry Pass (5 High-Precision MRTs w/ Velocity + Depth)
        // =====================================================================
        const D3D12_VIEWPORT vp{ 0.0f, 0.0f, static_cast<f32>(vpExt.width), static_cast<f32>(vpExt.height), 0.0f, 1.0f };
        const D3D12_RECT scissor{ 0, 0, static_cast<LONG>(vpExt.width), static_cast<LONG>(vpExt.height) };
        const D3D12_CPU_DESCRIPTOR_HANDLE hdrRtv  = m_hdrColor.rtv().cpu;
        const D3D12_CPU_DESCRIPTOR_HANDLE mainDsv = m_mainDepth.dsv().cpu;
        const D3D12_CPU_DESCRIPTOR_HANDLE gbufRtvs[5] = {
            m_gbufAlbedoMetal.rtv().cpu,
            m_gbufNormalRough.rtv().cpu,
            m_gbufEmissiveAo.rtv().cpu,
            m_gbufSurfaceMeta.rtv().cpu,
            m_gbufVelocity.rtv().cpu
        };

        m_cmdCtx.beginGpuPass("GBufferPass");
        m_cmdCtx.transition(m_gbufAlbedoMetal.native(), m_gbufAlbedoMetal.state(), D3D12_RESOURCE_STATE_RENDER_TARGET);
        m_cmdCtx.transition(m_gbufNormalRough.native(), m_gbufNormalRough.state(), D3D12_RESOURCE_STATE_RENDER_TARGET);
        m_cmdCtx.transition(m_gbufEmissiveAo.native(),  m_gbufEmissiveAo.state(),  D3D12_RESOURCE_STATE_RENDER_TARGET);
        m_cmdCtx.transition(m_gbufSurfaceMeta.native(), m_gbufSurfaceMeta.state(), D3D12_RESOURCE_STATE_RENDER_TARGET);
        m_cmdCtx.transition(m_gbufVelocity.native(),    m_gbufVelocity.state(),    D3D12_RESOURCE_STATE_RENDER_TARGET);
        m_cmdCtx.transition(m_mainDepth.native(),       m_mainDepth.state(),       D3D12_RESOURCE_STATE_DEPTH_WRITE);
        if (m_vtPass.resourcesReady())
        {
            m_cmdCtx.transition(m_vtPass.atlas().native(), m_vtPass.atlas().state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            if (m_vtPass.feedbackBuffer())
                m_cmdCtx.transition(m_vtPass.feedbackBuffer(), m_vtFeedbackState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
        if (meshletPipelineActive || visBufferPipelineActive)
        {
            for (u32 mip = 0; mip < 5; ++mip)
                m_cmdCtx.transition(m_hizMips[mip].native(), m_hizMips[mip].state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
        m_cmdCtx.flushBarriers();

        const f32 clrAlb[4]  = { 0.0f, 0.0f, 0.0f, 0.0f };
        const f32 clrNorm[4] = { 0.0f, 1.0f, 0.0f, 1.0f };
        const f32 clrEm[4]   = { 0.0f, 0.0f, 0.0f, 1.0f };
        const f32 clrMeta[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        const f32 clrVel[4]  = { 0.0f, 0.0f, 0.0f, 0.0f };
        cmd->OMSetRenderTargets(5, gbufRtvs, FALSE, &mainDsv);
        cmd->ClearRenderTargetView(gbufRtvs[0], clrAlb,  0, nullptr);
        cmd->ClearRenderTargetView(gbufRtvs[1], clrNorm, 0, nullptr);
        cmd->ClearRenderTargetView(gbufRtvs[2], clrEm,   0, nullptr);
        cmd->ClearRenderTargetView(gbufRtvs[3], clrMeta, 0, nullptr);
        cmd->ClearRenderTargetView(gbufRtvs[4], clrVel,  0, nullptr);
        cmd->ClearDepthStencilView(mainDsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
        cmd->RSSetViewports(1, &vp);
        cmd->RSSetScissorRects(1, &scissor);

        // =====================================================================
        // PASS 2A-Vis: Visibility Buffer, SW Micro-Triangle Rasterizer & Tile Compute Shading (SM 6.6)
        // =====================================================================
        const bool visBufferActiveThisFrame = visBufferPipelineActive && !visJobs.empty() && m_visVertexPool.isValid();
        if (visBufferActiveThisFrame)
        {
            const f32 visProjScaleY = 0.5f * static_cast<f32>(vpExt.height) * std::abs(activeProj.m._22);
            VisCullCBData vccb{};
            for (u32 p = 0; p < 6u; ++p)
                vccb.frustumPlanes[p] = Vec4(frustum.planes[p].normal, frustum.planes[p].d);
            vccb.hiZViewProj = m_hizHistoryValid ? m_prevUnjitteredViewProj : unjitteredViewProj;
            vccb.lodParams   = Vec4(visProjScaleY, m_settings.meshletLodErrorPx,
                                    m_settings.swRasterTriThresholdPx, m_settings.swMicroTriRasterEnabled ? 1.0f : 0.0f);
            vccb.hizMipDims  = Vec4(static_cast<f32>(m_hizMips[0].extent().width),
                                    static_cast<f32>(m_hizMips[0].extent().height), 0.0025f, 0.0f);
            vccb.cullMeta[0] = static_cast<u32>(visJobs.size());
            vccb.cullMeta[1] = vpExt.width;
            vccb.cullMeta[2] = vpExt.height;
            vccb.cullMeta[3] = (m_settings.frustumCulling ? 1u : 0u)
                             | (m_settings.meshletConeCullingEnabled ? 2u : 0u)
                             | (hiZActiveThisFrame ? 4u : 0u);
            const auto visCullCbAlloc = m_uploadRing.allocateConstant(frameSlot, vccb);

            VisShadeCBData vscb{};
            vscb.shadeMeta[0] = vpExt.width;
            vscb.shadeMeta[1] = vpExt.height;
            vscb.shadeMeta[2] = static_cast<u32>(m_settings.debugViewMode);
            vscb.shadeMeta[3] = (vpExt.width + 7u) / 8u;
            const auto visShadeCbAlloc = m_uploadRing.allocateConstant(frameSlot, vscb);

            VisDepthCBData vdcb{};
            vdcb.visScreen[0] = vpExt.width;
            vdcb.visScreen[1] = vpExt.height;
            const auto visDepthCbAlloc = m_uploadRing.allocateConstant(frameSlot, vdcb);

            // 1. Clear VisBuffer + Cluster Culling (SW vs HW bucket classification)
            m_cmdCtx.transition(m_visBuffer.Get(),             m_visBufferState,             D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_visVisibleClustersBuf.Get(), m_visVisibleClustersState,    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_visSwClusterListBuf.Get(),   m_visSwClusterListState,      D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_visHwClusterListBuf.Get(),   m_visHwClusterListState,      D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_visIndirectArgsBuf.Get(),    m_visIndirectArgsState,       D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_visStatsBuf.Get(),           m_visStatsState,              D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            cmd->SetComputeRootSignature(m_visClearCullRS.Get());
            cmd->SetComputeRootConstantBufferView(0, frameCbAlloc.gpuAddress);
            cmd->SetComputeRootConstantBufferView(1, visCullCbAlloc.gpuAddress);
            cmd->SetComputeRootShaderResourceView(2, m_visMeshletPool.gpuAddress());
            cmd->SetComputeRootShaderResourceView(3, m_visMeshletCullPool.gpuAddress());
            cmd->SetComputeRootShaderResourceView(4, visDrawsGpuAddr);
            cmd->SetComputeRootShaderResourceView(5, visJobsGpuAddr);
            cmd->SetComputeRootShaderResourceView(6, instancesGpuAddr);
            for (u32 mip = 0; mip < 5u; ++mip)
                cmd->SetComputeRootDescriptorTable(7u + mip, m_hizMips[mip].srv().gpu);
            cmd->SetComputeRootUnorderedAccessView(12, m_visBuffer->GetGPUVirtualAddress());
            cmd->SetComputeRootUnorderedAccessView(13, m_visVisibleClustersBuf->GetGPUVirtualAddress());
            cmd->SetComputeRootUnorderedAccessView(14, m_visSwClusterListBuf->GetGPUVirtualAddress());
            cmd->SetComputeRootUnorderedAccessView(15, m_visHwClusterListBuf->GetGPUVirtualAddress());
            cmd->SetComputeRootUnorderedAccessView(16, m_visIndirectArgsBuf->GetGPUVirtualAddress());
            cmd->SetComputeRootUnorderedAccessView(17, m_visStatsBuf->GetGPUVirtualAddress());

            cmd->SetPipelineState(m_visClearPso.Get());
            cmd->Dispatch((vpExt.width + 7u) / 8u, (vpExt.height + 7u) / 8u, 1u);
            m_cmdCtx.uavBarrier(m_visBuffer.Get());
            m_cmdCtx.uavBarrier(m_visIndirectArgsBuf.Get());
            m_cmdCtx.uavBarrier(m_visStatsBuf.Get());
            m_cmdCtx.flushBarriers();

            cmd->SetPipelineState(m_visClusterCullPso.Get());
            cmd->Dispatch((static_cast<u32>(visJobs.size()) + 63u) / 64u, 1u, 1u);

            // 2. SW Micro-Triangle Compute Rasterizer (Indirect Dispatch)
            m_cmdCtx.transition(m_visIndirectArgsBuf.Get(),    m_visIndirectArgsState,    D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
            m_cmdCtx.transition(m_visVisibleClustersBuf.Get(), m_visVisibleClustersState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_visSwClusterListBuf.Get(),   m_visSwClusterListState,   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_visHwClusterListBuf.Get(),   m_visHwClusterListState,   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_windFieldMap.native(),       m_windFieldMap.state(),    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();

            cmd->SetComputeRootSignature(m_visRasterRS.Get());
            cmd->SetComputeRootConstantBufferView(0, frameCbAlloc.gpuAddress);
            cmd->SetComputeRootConstantBufferView(1, visCullCbAlloc.gpuAddress);
            cmd->SetComputeRootShaderResourceView(2, m_visVertexPool.gpuAddress());
            cmd->SetComputeRootShaderResourceView(3, m_visMeshletPool.gpuAddress());
            cmd->SetComputeRootShaderResourceView(4, m_visMeshletVertPool.gpuAddress());
            cmd->SetComputeRootShaderResourceView(5, m_visMeshletTriPool.gpuAddress());
            cmd->SetComputeRootShaderResourceView(6, visDrawsGpuAddr);
            cmd->SetComputeRootShaderResourceView(7, instancesGpuAddr);
            cmd->SetComputeRootDescriptorTable(8, m_windFieldMap.srv().gpu);
            cmd->SetComputeRootShaderResourceView(9,  m_visVisibleClustersBuf->GetGPUVirtualAddress());
            cmd->SetComputeRootShaderResourceView(10, m_visSwClusterListBuf->GetGPUVirtualAddress());
            cmd->SetComputeRootShaderResourceView(11, m_visHwClusterListBuf->GetGPUVirtualAddress());
            cmd->SetComputeRootUnorderedAccessView(12, m_visBuffer->GetGPUVirtualAddress());
            cmd->SetComputeRootUnorderedAccessView(13, m_visStatsBuf->GetGPUVirtualAddress());
            cmd->SetPipelineState(m_visSwRasterPso.Get());
            cmd->ExecuteIndirect(m_dispatchSig.Get(), 1, m_visIndirectArgsBuf.Get(), 0, nullptr, 0);

            m_cmdCtx.uavBarrier(m_visBuffer.Get());
            m_cmdCtx.uavBarrier(m_visStatsBuf.Get());
            m_cmdCtx.flushBarriers();

            // 3. HW Rasterizer (SM 6.6 VS+PS atomic 64-bit depth-payload resolve)
            cmd->OMSetRenderTargets(0, nullptr, FALSE, &mainDsv);
            cmd->RSSetViewports(1, &vp);
            cmd->RSSetScissorRects(1, &scissor);
            cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            cmd->SetGraphicsRootSignature(m_visRasterRS.Get());
            cmd->SetPipelineState(m_visHwRasterPso.Get());
            cmd->SetGraphicsRootConstantBufferView(0, frameCbAlloc.gpuAddress);
            cmd->SetGraphicsRootConstantBufferView(1, visCullCbAlloc.gpuAddress);
            cmd->SetGraphicsRootShaderResourceView(2, m_visVertexPool.gpuAddress());
            cmd->SetGraphicsRootShaderResourceView(3, m_visMeshletPool.gpuAddress());
            cmd->SetGraphicsRootShaderResourceView(4, m_visMeshletVertPool.gpuAddress());
            cmd->SetGraphicsRootShaderResourceView(5, m_visMeshletTriPool.gpuAddress());
            cmd->SetGraphicsRootShaderResourceView(6, visDrawsGpuAddr);
            cmd->SetGraphicsRootShaderResourceView(7, instancesGpuAddr);
            cmd->SetGraphicsRootDescriptorTable(8, m_windFieldMap.srv().gpu);
            cmd->SetGraphicsRootShaderResourceView(9,  m_visVisibleClustersBuf->GetGPUVirtualAddress());
            cmd->SetGraphicsRootShaderResourceView(10, m_visSwClusterListBuf->GetGPUVirtualAddress());
            cmd->SetGraphicsRootShaderResourceView(11, m_visHwClusterListBuf->GetGPUVirtualAddress());
            cmd->SetGraphicsRootUnorderedAccessView(12, m_visBuffer->GetGPUVirtualAddress());
            cmd->SetGraphicsRootUnorderedAccessView(13, m_visStatsBuf->GetGPUVirtualAddress());
            cmd->ExecuteIndirect(m_drawInstancedSig.Get(), 1, m_visIndirectArgsBuf.Get(), 16, nullptr, 0);

            // 4. 8x8 Tile Classify
            m_cmdCtx.transition(m_visBuffer.Get(),          m_visBufferState,       D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_visActiveTilesBuf.Get(),  m_visActiveTilesState,  D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_visIndirectArgsBuf.Get(), m_visIndirectArgsState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            cmd->SetComputeRootSignature(m_visTileClassifyRS.Get());
            cmd->SetPipelineState(m_visTileClassifyPso.Get());
            cmd->SetComputeRootConstantBufferView(0, visShadeCbAlloc.gpuAddress);
            cmd->SetComputeRootShaderResourceView(1, m_visBuffer->GetGPUVirtualAddress());
            cmd->SetComputeRootUnorderedAccessView(2, m_visActiveTilesBuf->GetGPUVirtualAddress());
            cmd->SetComputeRootUnorderedAccessView(3, m_visIndirectArgsBuf->GetGPUVirtualAddress());
            cmd->SetComputeRootUnorderedAccessView(4, m_visStatsBuf->GetGPUVirtualAddress());
            cmd->Dispatch((vpExt.width + 7u) / 8u, (vpExt.height + 7u) / 8u, 1u);

            // 5. Indirect Tile Material Compute Shading -> 5 G-Buffer MRT UAVs + Telemetry Readback
            m_cmdCtx.transition(m_visActiveTilesBuf.Get(),  m_visActiveTilesState,   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_visIndirectArgsBuf.Get(), m_visIndirectArgsState,  D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
            m_cmdCtx.transition(m_gbufAlbedoMetal.native(), m_gbufAlbedoMetal.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_gbufNormalRough.native(), m_gbufNormalRough.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_gbufEmissiveAo.native(),  m_gbufEmissiveAo.state(),  D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_gbufSurfaceMeta.native(), m_gbufSurfaceMeta.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_gbufVelocity.native(),    m_gbufVelocity.state(),    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_visStatsBuf.Get(),        m_visStatsState,         D3D12_RESOURCE_STATE_COPY_SOURCE);
            m_cmdCtx.flushBarriers();

            if (m_visStatsReadback[frameSlot])
            {
                cmd->CopyBufferRegion(m_visStatsReadback[frameSlot].Get(), 0, m_visStatsBuf.Get(), 0, 32ull);
                m_hasVisStatsReadback[frameSlot] = true;
            }

            cmd->SetComputeRootSignature(m_visTileShadeRS.Get());
            cmd->SetPipelineState(m_visTileShadePso.Get());
            cmd->SetComputeRootConstantBufferView(0, frameCbAlloc.gpuAddress);
            cmd->SetComputeRootConstantBufferView(1, visShadeCbAlloc.gpuAddress);
            cmd->SetComputeRootShaderResourceView(2, m_visBuffer->GetGPUVirtualAddress());
            cmd->SetComputeRootShaderResourceView(3, m_visVisibleClustersBuf->GetGPUVirtualAddress());
            cmd->SetComputeRootShaderResourceView(4, visDrawsGpuAddr);
            cmd->SetComputeRootShaderResourceView(5, m_visVertexPool.gpuAddress());
            cmd->SetComputeRootShaderResourceView(6, m_visMeshletPool.gpuAddress());
            cmd->SetComputeRootShaderResourceView(7, m_visMeshletVertPool.gpuAddress());
            cmd->SetComputeRootShaderResourceView(8, m_visMeshletTriPool.gpuAddress());
            cmd->SetComputeRootShaderResourceView(9, instancesGpuAddr);
            cmd->SetComputeRootShaderResourceView(10, m_visActiveTilesBuf->GetGPUVirtualAddress());
            cmd->SetComputeRootDescriptorTable(11, m_windFieldMap.srv().gpu);
            cmd->SetComputeRootDescriptorTable(12, m_device.srvHeap().handleAt(0).gpu);
            cmd->SetComputeRootDescriptorTable(13, m_gbufAlbedoMetal.uav().gpu);
            cmd->SetComputeRootDescriptorTable(14, m_gbufNormalRough.uav().gpu);
            cmd->SetComputeRootDescriptorTable(15, m_gbufEmissiveAo.uav().gpu);
            cmd->SetComputeRootDescriptorTable(16, m_gbufSurfaceMeta.uav().gpu);
            cmd->SetComputeRootDescriptorTable(17, m_gbufVelocity.uav().gpu);
            cmd->ExecuteIndirect(m_dispatchSig.Get(), 1, m_visIndirectArgsBuf.Get(), 32, nullptr, 0);

            // 6. Hardware Depth Blit -> D32_FLOAT DSV + Restore G-Buffer RTVs for Terrain/Skinned/Fallback passes
            m_cmdCtx.transition(m_gbufAlbedoMetal.native(), m_gbufAlbedoMetal.state(), D3D12_RESOURCE_STATE_RENDER_TARGET);
            m_cmdCtx.transition(m_gbufNormalRough.native(), m_gbufNormalRough.state(), D3D12_RESOURCE_STATE_RENDER_TARGET);
            m_cmdCtx.transition(m_gbufEmissiveAo.native(),  m_gbufEmissiveAo.state(),  D3D12_RESOURCE_STATE_RENDER_TARGET);
            m_cmdCtx.transition(m_gbufSurfaceMeta.native(), m_gbufSurfaceMeta.state(), D3D12_RESOURCE_STATE_RENDER_TARGET);
            m_cmdCtx.transition(m_gbufVelocity.native(),    m_gbufVelocity.state(),    D3D12_RESOURCE_STATE_RENDER_TARGET);
            m_cmdCtx.transition(m_visStatsBuf.Get(),        m_visStatsState,           D3D12_RESOURCE_STATE_COMMON);
            m_cmdCtx.flushBarriers();

            cmd->OMSetRenderTargets(0, nullptr, FALSE, &mainDsv);
            cmd->RSSetViewports(1, &vp);
            cmd->RSSetScissorRects(1, &scissor);
            cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            cmd->SetGraphicsRootSignature(m_visDepthWriteRS.Get());
            cmd->SetPipelineState(m_visDepthWritePso.Get());
            cmd->SetGraphicsRootConstantBufferView(0, visDepthCbAlloc.gpuAddress);
            cmd->SetGraphicsRootShaderResourceView(1, m_visBuffer->GetGPUVirtualAddress());
            cmd->DrawInstanced(3, 1, 0, 0);

            cmd->OMSetRenderTargets(5, gbufRtvs, FALSE, &mainDsv);
            ++mainDraws;
        }

        // =====================================================================
        // PASS 2A: Hardware Mesh-Shader Cluster & Multi-LOD G-Buffer (as_6_5 / ms_6_5 / ps_6_5)
        // =====================================================================
        u32 meshletDrawCount = 0;
        if (meshletPipelineActive && m_meshletStatsBuf)
        {
            const u32 zeroStats[8] = { 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u };
            const auto zAlloc = m_uploadRing.allocate(frameSlot, sizeof(zeroStats), 16);
            std::memcpy(zAlloc.cpuPtr, zeroStats, sizeof(zeroStats));

            m_cmdCtx.transition(m_meshletStatsBuf.Get(), m_meshletStatsState, D3D12_RESOURCE_STATE_COPY_DEST);
            m_cmdCtx.flushBarriers();
            cmd->CopyBufferRegion(m_meshletStatsBuf.Get(), 0, m_uploadRing.native(), zAlloc.offset, sizeof(zeroStats));
            m_cmdCtx.transition(m_meshletStatsBuf.Get(), m_meshletStatsState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            ID3D12GraphicsCommandList6* cmd6 = m_cmdCtx.cmdList6();
            cmd->SetGraphicsRootSignature(m_meshletGBufRS.Get());
            cmd->SetGraphicsRootConstantBufferView(0, frameCbAlloc.gpuAddress);
            for (u32 mip = 0; mip < 5; ++mip)
                cmd->SetGraphicsRootDescriptorTable(8 + mip, m_hizMips[mip].srv().gpu);
            cmd->SetGraphicsRootDescriptorTable(13, m_snowTrailMap.srv().gpu);
            cmd->SetGraphicsRootDescriptorTable(14, m_windFieldMap.srv().gpu);
            cmd->SetGraphicsRootDescriptorTable(15, m_device.srvHeap().handleAt(0).gpu);
            cmd->SetGraphicsRootUnorderedAccessView(16, m_meshletStatsBuf->GetGPUVirtualAddress());
            cmd->SetGraphicsRootShaderResourceView(17, instancesGpuAddr);

            const f32 projScaleY = 0.5f * static_cast<f32>(vpExt.height) * std::abs(activeProj.m._22);
            ID3D12PipelineState* boundMeshPso = nullptr;
            const Mesh* boundMeshPtr = nullptr;

            for (const auto& item : m_opaqueItems)
            {
                if (item.isForwardOnly || item.isSkinned || item.handledByVisBuffer || !item.mesh || !item.mesh->hasMeshlets()) continue;
                if (m_settings.frustumCulling && !frustum.intersects(item.worldAabb))
                {
                    ++culledCount;
                    continue;
                }
                const SubMeshMeshletRange range = item.mesh->subMeshMeshletRange(item.submeshIndex);
                if (range.meshletCount == 0u) continue;

                ID3D12PipelineState* targetPso = item.doubleSided
                    ? m_meshletGBufDoubleSidedPso.Get()
                    : m_meshletGBufSolidPso.Get();
                if (targetPso != boundMeshPso)
                {
                    cmd->SetPipelineState(targetPso);
                    boundMeshPso = targetPso;
                }
                if (item.mesh != boundMeshPtr)
                {
                    cmd->SetGraphicsRootShaderResourceView(3, item.mesh->meshletVertexPoolGpuAddress());
                    cmd->SetGraphicsRootShaderResourceView(4, item.mesh->meshletBufferGpuAddress());
                    cmd->SetGraphicsRootShaderResourceView(5, item.mesh->meshletCullBufferGpuAddress());
                    cmd->SetGraphicsRootShaderResourceView(6, item.mesh->meshletVertBufferGpuAddress());
                    cmd->SetGraphicsRootShaderResourceView(7, item.mesh->meshletTriBufferGpuAddress());
                    boundMeshPtr = item.mesh;
                }

                MeshletPassCBData mcb{};
                for (u32 p = 0; p < 6; ++p)
                    mcb.frustumPlanes[p] = Vec4(frustum.planes[p].normal, frustum.planes[p].d);
                mcb.hiZViewProj      = m_hizHistoryValid ? m_prevUnjitteredViewProj : unjitteredViewProj;
                mcb.meshletRange[0]  = range.firstMeshlet;
                mcb.meshletRange[1]  = range.meshletCount;
                mcb.meshletRange[2]  = item.doubleSided ? 1u : 0u;
                mcb.meshletRange[3]  = static_cast<u32>(m_settings.debugViewMode);
                mcb.lodParams        = Vec4(projScaleY, m_settings.meshletLodErrorPx, item.maxWorldScale,
                                            m_settings.meshletLodCrossfadeWidthPx);
                mcb.cullFlags[0]     = m_settings.frustumCulling ? 1u : 0u;
                mcb.cullFlags[1]     = m_settings.meshletConeCullingEnabled ? 1u : 0u;
                mcb.cullFlags[2]     = hiZActiveThisFrame ? 1u : 0u;
                mcb.cullFlags[3]     = 0u;
                mcb.hizMipDims       = Vec4(static_cast<f32>(m_hizMips[0].extent().width),
                                            static_cast<f32>(m_hizMips[0].extent().height), 0.0025f, 0.0f);
                mcb.instanceRange[0] = 0u;
                mcb.instanceRange[1] = 1u;
                mcb.instanceRange[2] = 0u;
                mcb.instanceRange[3] = 0u;
                const auto mcbAlloc = m_uploadRing.allocateConstant(frameSlot, mcb);

                cmd->SetGraphicsRootConstantBufferView(1, item.objCbAddr);
                cmd->SetGraphicsRootConstantBufferView(2, mcbAlloc.gpuAddress);

                const u32 threadGroups = (range.meshletCount + 31u) / 32u;
                cmd6->DispatchMesh(threadGroups, 1u, 1u);
                ++mainDraws;
                ++meshletDrawCount;
            }

            // Acheron 13.0 — Multi-Instance Hardware Meshlet Dispatch (100% static opaque instanced batches on AS/MS!)
            for (const auto& batch : m_instancedBatches)
            {
                if (batch.handledByVisBuffer || !batch.mesh || !batch.mesh->hasMeshlets() || batch.instanceCount == 0u) continue;
                if (m_settings.frustumCulling && batch.combinedAabb.isValid() && !frustum.intersects(batch.combinedAabb))
                {
                    culledCount += batch.instanceCount;
                    continue;
                }
                const SubMeshMeshletRange range = batch.mesh->subMeshMeshletRange(batch.submeshIndex);
                if (range.meshletCount == 0u) continue;

                ID3D12PipelineState* targetPso = batch.doubleSided
                    ? m_meshletGBufDoubleSidedPso.Get()
                    : m_meshletGBufSolidPso.Get();
                if (targetPso != boundMeshPso)
                {
                    cmd->SetPipelineState(targetPso);
                    boundMeshPso = targetPso;
                }
                if (batch.mesh != boundMeshPtr)
                {
                    cmd->SetGraphicsRootShaderResourceView(3, batch.mesh->meshletVertexPoolGpuAddress());
                    cmd->SetGraphicsRootShaderResourceView(4, batch.mesh->meshletBufferGpuAddress());
                    cmd->SetGraphicsRootShaderResourceView(5, batch.mesh->meshletCullBufferGpuAddress());
                    cmd->SetGraphicsRootShaderResourceView(6, batch.mesh->meshletVertBufferGpuAddress());
                    cmd->SetGraphicsRootShaderResourceView(7, batch.mesh->meshletTriBufferGpuAddress());
                    boundMeshPtr = batch.mesh;
                }

                MeshletPassCBData mcb{};
                for (u32 p = 0; p < 6; ++p)
                    mcb.frustumPlanes[p] = Vec4(frustum.planes[p].normal, frustum.planes[p].d);
                mcb.hiZViewProj      = m_hizHistoryValid ? m_prevUnjitteredViewProj : unjitteredViewProj;
                mcb.meshletRange[0]  = range.firstMeshlet;
                mcb.meshletRange[1]  = range.meshletCount;
                mcb.meshletRange[2]  = batch.doubleSided ? 1u : 0u;
                mcb.meshletRange[3]  = static_cast<u32>(m_settings.debugViewMode);
                mcb.lodParams        = Vec4(projScaleY, m_settings.meshletLodErrorPx, 1.0f,
                                            m_settings.meshletLodCrossfadeWidthPx);
                mcb.cullFlags[0]     = m_settings.frustumCulling ? 1u : 0u;
                mcb.cullFlags[1]     = m_settings.meshletConeCullingEnabled ? 1u : 0u;
                mcb.cullFlags[2]     = hiZActiveThisFrame ? 1u : 0u;
                mcb.cullFlags[3]     = 0u;
                mcb.hizMipDims       = Vec4(static_cast<f32>(m_hizMips[0].extent().width),
                                            static_cast<f32>(m_hizMips[0].extent().height), 0.0025f, 0.0f);
                mcb.instanceRange[0] = batch.instanceBase;
                mcb.instanceRange[1] = batch.instanceCount;
                mcb.instanceRange[2] = 1u;
                mcb.instanceRange[3] = 0u;
                const auto mcbAlloc = m_uploadRing.allocateConstant(frameSlot, mcb);

                cmd->SetGraphicsRootConstantBufferView(1, batch.objCbAddr);
                cmd->SetGraphicsRootConstantBufferView(2, mcbAlloc.gpuAddress);

                const u32 threadGroups = (range.meshletCount + 31u) / 32u;
                cmd6->DispatchMesh(threadGroups, batch.instanceCount, 1u);
                ++mainDraws;
                ++meshletDrawCount;
            }

            m_cmdCtx.transition(m_meshletStatsBuf.Get(), m_meshletStatsState, D3D12_RESOURCE_STATE_COPY_SOURCE);
            m_cmdCtx.flushBarriers();
            if (m_meshletStatsReadback[frameSlot])
            {
                cmd->CopyBufferRegion(m_meshletStatsReadback[frameSlot].Get(), 0, m_meshletStatsBuf.Get(), 0, 32ull);
                m_hasMeshletStatsReadback[frameSlot] = true;
            }
            m_cmdCtx.transition(m_meshletStatsBuf.Get(), m_meshletStatsState, D3D12_RESOURCE_STATE_COMMON);
            m_cmdCtx.flushBarriers();
        }
        else
        {
            m_hasMeshletStatsReadback[frameSlot] = false;
        }

        // =====================================================================
        // PASS 2B: Vertex/Pixel G-Buffer Pass (CDLOD Terrain + Skinned + Instanced + ExecuteIndirect)
        // =====================================================================
        if (terrainCdlodActive && m_terrainCdlodGbufPso && terrainRenderCbAddr != 0 &&
            m_terrainHeightMap.isValid() && m_terrainSplatMap.isValid())
        {
            m_cmdCtx.transition(m_terrainHeightMap.native(), m_terrainHeightMap.state(),
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_terrainSplatMap.native(),  m_terrainSplatMap.state(),
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();

            TerrainCascadeCBData gcb{ Mat4::identity(), 0u, 0u, { 0u, 0u } };
            const auto gcbAlloc = m_uploadRing.allocateConstant(frameSlot, gcb);

            cmd->SetGraphicsRootSignature(m_terrainCdlodRS.Get());
            cmd->SetPipelineState(m_terrainCdlodGbufPso.Get());
            cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            cmd->IASetVertexBuffers(0, 0, nullptr);
            cmd->IASetIndexBuffer(&m_terrainPatchIbv);
            cmd->SetGraphicsRootConstantBufferView(0, frameCbAlloc.gpuAddress);
            cmd->SetGraphicsRootConstantBufferView(1, terrainRenderCbAddr);
            cmd->SetGraphicsRootConstantBufferView(2, gcbAlloc.gpuAddress);
            cmd->SetGraphicsRootShaderResourceView(3, m_terrainVisiblePatchesBuf->GetGPUVirtualAddress());
            cmd->SetGraphicsRootDescriptorTable(4, m_terrainHeightMap.srv().gpu);
            cmd->SetGraphicsRootDescriptorTable(5, m_terrainSplatMap.srv().gpu);
            cmd->SetGraphicsRootDescriptorTable(6, m_snowTrailMap.srv().gpu);
            cmd->SetGraphicsRootDescriptorTable(7, m_device.srvHeap().handleAt(0).gpu);
            if (m_vtPass.resourcesReady() && m_vtPass.feedbackBuffer())
            {
                cmd->SetGraphicsRootShaderResourceView(8, vtPageTableGpuAddr);
                cmd->SetGraphicsRootDescriptorTable(9, m_vtPass.atlasSrv().gpu);
                cmd->SetGraphicsRootDescriptorTable(10, m_vtPass.feedbackUav().gpu);
                cmd->SetGraphicsRootConstantBufferView(11, vtCbAlloc.gpuAddress);
            }
            cmd->ExecuteIndirect(m_drawIndexedSig.Get(), 1, m_terrainIndirectArgsBuf.Get(), 0, nullptr, 0);
            ++mainDraws;
        }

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
        cmd->SetGraphicsRootDescriptorTable(10, m_windFieldMap.srv().gpu);

        // Bind Acheron 26.0 Streaming VT descriptors unconditionally for strict D3D12 GBV compliance
        if (m_vtPass.resourcesReady() && m_vtPass.feedbackBuffer())
        {
            cmd->SetGraphicsRootShaderResourceView(11, vtPageTableGpuAddr);
            cmd->SetGraphicsRootDescriptorTable(12, m_vtPass.atlasSrv().gpu);
            cmd->SetGraphicsRootDescriptorTable(13, m_vtPass.feedbackUav().gpu);
            cmd->SetGraphicsRootConstantBufferView(14, vtCbAlloc.gpuAddress);
        }

        ID3D12PipelineState* boundPso = nullptr;
        const Mesh* boundMesh = nullptr;
        for (const auto& item : m_opaqueItems)
        {
            if (item.isForwardOnly || item.handledByVisBuffer) continue;
            if (meshletPipelineActive && !item.isSkinned && item.mesh && item.mesh->hasMeshlets()) continue;
            const bool useIndirect = gpuCullActive && item.gpuCullIndex < kMaxGpuCullBatches;
            if (!useIndirect && m_settings.frustumCulling && !frustum.intersects(item.worldAabb))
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
            if (useIndirect)
            {
                cmd->ExecuteIndirect(m_drawIndexedSig.Get(), 1, m_indirectArgsBuf.Get(),
                    static_cast<u64>(item.gpuCullIndex) * sizeof(D3D12_DRAW_INDEXED_ARGUMENTS), nullptr, 0);
            }
            else
            {
                cmd->DrawIndexedInstanced(item.indexCount, 1, item.indexStart, 0, 0);
            }
            ++mainDraws;
            totalTris += item.indexCount / 3;
        }
        // Hardware-Instanced Batches (fallback for batches without meshlets when meshlet pipeline is inactive)
        for (const auto& batch : m_instancedBatches)
        {
            if (batch.handledByVisBuffer) continue;
            if (meshletPipelineActive && batch.mesh && batch.mesh->hasMeshlets()) continue;
            const bool useIndirect = gpuCullActive && batch.gpuCullIndex < kMaxGpuCullBatches;
            if (!useIndirect && m_settings.frustumCulling && batch.combinedAabb.isValid() && !frustum.intersects(batch.combinedAabb))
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
            if (useIndirect)
            {
                cmd->ExecuteIndirect(m_drawIndexedSig.Get(), 1, m_indirectArgsBuf.Get(),
                    static_cast<u64>(batch.gpuCullIndex) * sizeof(D3D12_DRAW_INDEXED_ARGUMENTS), nullptr, 0);
            }
            else
            {
                cmd->DrawIndexedInstanced(batch.indexCount, batch.instanceCount, batch.indexStart, 0, 0);
            }
            ++mainDraws;
            totalTris += (batch.indexCount / 3) * batch.instanceCount;
        }

        // PASS 2C: GPU-Driven Procedural World Scatter (Rocks, Shrubs, Ruins via ExecuteIndirect)
        if (m_settings.worldScatterEnabled && scene.landscape().active && !scene.worldScatterRules().empty() &&
            m_worldScatterPso && m_worldScatterRS && m_drawIndexedSig && m_terrainHeightBounds.z > 1e-6f &&
            m_scatterInstancesBuf && m_scatterIndirectArgsBuf)
        {
            m_cmdCtx.transition(m_terrainHeightMap.native(), m_terrainHeightMap.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();

            const bool useVtScat = m_settings.virtualTexturingEnabled && m_vtPass.resourcesReady() && m_vtPass.feedbackBuffer();
            const f32 uvScaleScat = 1.0f;

            for (const auto& rule : scene.worldScatterRules())
            {
                if (!rule.enabled) continue;
                const Mesh* smesh = assets.getMesh(rule.mesh);
                if (!smesh || smesh->indexCount() == 0) continue;
                const Material* smat = assets.getMaterial(rule.material);

                const f32 step = (std::max)(rule.cellSpacing, 0.75f);
                const u32 gridDim = std::clamp(
                    static_cast<u32>(std::ceil((rule.maxDistance * 2.0f) / step)) + 2u, 8u, 128u);
                const f32 originX = std::floor(camera.position.x / step) * step - static_cast<f32>(gridDim) * 0.5f * step;
                const f32 originZ = std::floor(camera.position.z / step) * step - static_cast<f32>(gridDim) * 0.5f * step;

                const D3D12_DRAW_INDEXED_ARGUMENTS initArgs{ smesh->indexCount(), 0u, 0u, 0, 0u };
                const auto initAlloc = m_uploadRing.allocate(frameSlot, sizeof(initArgs), 16);
                std::memcpy(initAlloc.cpuPtr, &initArgs, sizeof(initArgs));

                m_cmdCtx.transition(m_scatterIndirectArgsBuf.Get(), m_scatterIndirectArgsState, D3D12_RESOURCE_STATE_COPY_DEST);
                m_cmdCtx.flushBarriers();
                cmd->CopyBufferRegion(m_scatterIndirectArgsBuf.Get(), 0, m_uploadRing.native(), initAlloc.offset, sizeof(initArgs));

                m_cmdCtx.transition(m_scatterIndirectArgsBuf.Get(), m_scatterIndirectArgsState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                m_cmdCtx.transition(m_scatterInstancesBuf.Get(), m_scatterInstancesState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                m_cmdCtx.flushBarriers();

                WorldScatterCBData wscb{};
                for (u32 p = 0; p < 6; ++p)
                    wscb.frustumPlanes[p] = Vec4(frustum.planes[p].normal, frustum.planes[p].d);
                wscb.camPosAndMaxDist  = Vec4(camera.position, (std::max)(rule.maxDistance, 4.0f));
                wscb.terrainBounds     = m_terrainHeightBounds;
                wscb.gridOriginAndStep = Vec4(originX, originZ, step, static_cast<f32>(gridDim));
                wscb.scaleAndSlope     = Vec4(
                    (std::min)(rule.minScale, rule.maxScale),
                    (std::max)(rule.minScale, rule.maxScale),
                    std::cos(std::clamp(rule.maxSlopeDeg, 0.0f, 89.0f) * kDegToRad),
                    std::cos(std::clamp(rule.minSlopeDeg, 0.0f, 89.0f) * kDegToRad));
                wscb.altWaterAlign     = Vec4(rule.minAltitude, rule.maxAltitude, env.waterLevel + rule.waterClearance, rule.alignToNormal);
                wscb.drawAndSeed[0]    = smesh->indexCount();
                wscb.drawAndSeed[1]    = 0u;
                wscb.drawAndSeed[2]    = rule.seed;
                wscb.drawAndSeed[3]    = 4096u;
                wscb.jitterAndPad      = Vec4(rule.jitter, 0.0f, 0.0f, 0.0f);
                const auto wsAlloc = m_uploadRing.allocateConstant(frameSlot, wscb);

                cmd->SetComputeRootSignature(m_worldScatterRS.Get());
                cmd->SetPipelineState(m_worldScatterPso.Get());
                cmd->SetComputeRootConstantBufferView(0, wsAlloc.gpuAddress);
                cmd->SetComputeRootDescriptorTable(1, m_terrainHeightMap.srv().gpu);
                cmd->SetComputeRootUnorderedAccessView(2, m_scatterInstancesBuf->GetGPUVirtualAddress());
                cmd->SetComputeRootUnorderedAccessView(3, m_scatterIndirectArgsBuf->GetGPUVirtualAddress());
                cmd->Dispatch((gridDim + 7u) / 8u, (gridDim + 7u) / 8u, 1u);

                m_cmdCtx.transition(m_scatterInstancesBuf.Get(), m_scatterInstancesState,
                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.transition(m_scatterIndirectArgsBuf.Get(), m_scatterIndirectArgsState, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
                m_cmdCtx.flushBarriers();

                ObjectCBData obj{};
                obj.world                = Mat4::identity();
                obj.normalMatrix         = Mat4::identity();
                obj.prevWorld            = Mat4::identity();
                obj.baseColor            = smat ? smat->baseColor : Vec4(0.45f, 0.44f, 0.42f, 1.0f);
                obj.pbrParams            = smat ? Vec4(smat->metallic, smat->roughness, smat->ao, smat->normalStrength)
                                                : Vec4(0.0f, 0.85f, 1.0f, 1.0f);
                obj.emissiveAndStrength  = smat ? Vec4(smat->emissiveColor, smat->emissiveStrength) : Vec4(0.0f);
                obj.uvAndSelection       = smat ? Vec4(smat->uvTiling.x, smat->uvTiling.y, 0.0f, 0.0f) : Vec4(uvScaleScat, uvScaleScat, 0.0f, 0.0f);
                obj.clearcoatAndUvOffset = smat ? Vec4(smat->clearcoat, smat->clearcoatRoughness, smat->uvOffset.x, smat->uvOffset.y) : Vec4(0.0f, 0.1f, 0.0f, 0.0f);
                obj.specialParams        = smat ? Vec4(smat->subsurfaceStrength, smat->windStrength, 0.0f, 0.0f) : Vec4(0.0f);
                obj.textureIndices[0]    = smat ? assets.bindlessIndexOf(smat->albedoTexture, fallbackWhiteIdx) : fallbackWhiteIdx;
                obj.textureIndices[1]    = smat ? assets.bindlessIndexOf(smat->normalTexture, fallbackNormalIdx) : fallbackNormalIdx;
                obj.textureIndices[2]    = smat ? assets.bindlessIndexOf(smat->metallicRoughnessTexture, fallbackWhiteIdx) : fallbackWhiteIdx;
                u32 sflags = kMatFlagInstanced;
                if (smat && smat->windStrength > 0.001f) sflags |= kMatFlagFoliageWind;
                if (smat && smat->shadingModel == ShadingModel::Foliage)      sflags |= kMatFlagShadingFoliage;
                if (smat && smat->shadingModel == ShadingModel::StylizedToon) sflags |= kMatFlagShadingToon;
                if (smat && smat->shadingModel == ShadingModel::Unlit)        sflags |= kMatFlagShadingUnlit;
                if (smat && smat->shadingModel == ShadingModel::Eye)          sflags |= kMatFlagShadingEye;
                obj.textureIndices[3]    = sflags;
                obj.styleParams0         = smat ? Vec4(smat->toonSteps, smat->toonSmoothness, smat->rimStrength, smat->foliageTranslucency) : Vec4(3.0f, 0.08f, 0.45f, 0.0f);
                obj.styleParams1         = smat ? Vec4(smat->outlineColor, smat->outlineWidth) : Vec4(0.10f, 0.06f, 0.08f, 0.0f);
                obj.heroBrdfParams       = smat ? Vec4(smat->sheenStrength, smat->anisotropy, smat->iridescence, smat->heightScale) : Vec4(0.0f);
                const auto objAlloc = m_uploadRing.allocateConstant(frameSlot, obj);

                cmd->SetGraphicsRootSignature(m_pbrRS.Get());
                cmd->SetPipelineState((smat && smat->doubleSided) ? m_gbufDoubleSidedPso.Get() : m_gbufSolidPso.Get());
                cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                cmd->SetGraphicsRootConstantBufferView(0, frameCbAlloc.gpuAddress);
                cmd->SetGraphicsRootConstantBufferView(1, objAlloc.gpuAddress);
                cmd->SetGraphicsRootShaderResourceView(2, lightsAlloc.gpuAddress);
                cmd->SetGraphicsRootDescriptorTable(3, m_shadowMap.srv().gpu);
                cmd->SetGraphicsRootDescriptorTable(4, m_device.srvHeap().handleAt(0).gpu);
                cmd->SetGraphicsRootShaderResourceView(5, identityBoneAlloc.gpuAddress);
                cmd->SetGraphicsRootDescriptorTable(6, m_brdfLut.srv().gpu);
                cmd->SetGraphicsRootDescriptorTable(7, m_envMap.srv().gpu);
                cmd->SetGraphicsRootDescriptorTable(8, m_snowTrailMap.srv().gpu);
                cmd->SetGraphicsRootShaderResourceView(9, m_scatterInstancesBuf->GetGPUVirtualAddress());
                cmd->SetGraphicsRootDescriptorTable(10, m_windFieldMap.srv().gpu);
                if (m_vtPass.resourcesReady() && m_vtPass.feedbackBuffer())
                {
                    cmd->SetGraphicsRootShaderResourceView(11, vtPageTableGpuAddr);
                    cmd->SetGraphicsRootDescriptorTable(12, m_vtPass.atlasSrv().gpu);
                    cmd->SetGraphicsRootDescriptorTable(13, m_vtPass.feedbackUav().gpu);
                    cmd->SetGraphicsRootConstantBufferView(14, vtCbAlloc.gpuAddress);
                }
                (void)useVtScat;

                const auto vbv = smesh->vertexBufferView();
                const auto ibv = smesh->indexBufferView();
                cmd->IASetVertexBuffers(0, 1, &vbv);
                cmd->IASetIndexBuffer(&ibv);
                cmd->ExecuteIndirect(m_drawIndexedSig.Get(), 1, m_scatterIndirectArgsBuf.Get(), 0, nullptr, 0);
                ++mainDraws;
            }
        }
        m_cmdCtx.endGpuPass();

        // Transition Depth to read-only SRV so Hi-Z Pyramid, VSM Page Mark, Deferred Decals, DXR 1.1, Volumetric Fog, GTAO & Deferred Lighting can read it!
        m_cmdCtx.transition(m_mainDepth.native(), m_mainDepth.state(),
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        m_cmdCtx.flushBarriers();

        // =====================================================================
        // PASS 2.2: 5-Mip Hierarchical Max-Z Depth Pyramid (Hi-Z for Next-Frame GPU Culling)
        // =====================================================================
        if (m_hizMip0Pso && m_hizDownsamplePso)
        {
            m_cmdCtx.beginGpuPass("HiZPyramid");
            cmd->SetComputeRootSignature(m_hizRS.Get());

            // Mip 0 from full-res D32F depth
            m_cmdCtx.transition(m_hizMips[0].native(), m_hizMips[0].state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();
            const u32 m0w = m_hizMips[0].extent().width;
            const u32 m0h = m_hizMips[0].extent().height;
            const u32 d0[4] = { vpExt.width, vpExt.height, m0w, m0h };
            cmd->SetPipelineState(m_hizMip0Pso.Get());
            cmd->SetComputeRoot32BitConstants(0, 4, d0, 0);
            cmd->SetComputeRootDescriptorTable(1, m_mainDepth.srv().gpu);
            cmd->SetComputeRootDescriptorTable(2, m_hizMips[0].uav().gpu);
            cmd->Dispatch((m0w + 7u) / 8u, (m0h + 7u) / 8u, 1);

            cmd->SetPipelineState(m_hizDownsamplePso.Get());
            for (u32 mip = 1; mip < 5; ++mip)
            {
                m_cmdCtx.transition(m_hizMips[mip - 1].native(), m_hizMips[mip - 1].state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.transition(m_hizMips[mip].native(),     m_hizMips[mip].state(),     D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                m_cmdCtx.flushBarriers();

                const u32 sw = m_hizMips[mip - 1].extent().width;
                const u32 sh = m_hizMips[mip - 1].extent().height;
                const u32 dw = m_hizMips[mip].extent().width;
                const u32 dh = m_hizMips[mip].extent().height;
                const u32 dims[4] = { sw, sh, dw, dh };
                cmd->SetComputeRoot32BitConstants(0, 4, dims, 0);
                cmd->SetComputeRootDescriptorTable(1, m_hizMips[mip - 1].srv().gpu);
                cmd->SetComputeRootDescriptorTable(2, m_hizMips[mip].uav().gpu);
                cmd->Dispatch((dw + 7u) / 8u, (dh + 7u) / 8u, 1);
            }
            m_cmdCtx.transition(m_hizMips[4].native(), m_hizMips[4].state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();
            m_hizHistoryValid = true;
        }

        // PASS 2.2B/2.2C: Two-Pass Hi-Z Disocclusion Rescue + Hi-Z Refresh (zero popping during fast camera motion)
        if (gpuCullActive && hiZActiveThisFrame && m_settings.twoPassHiZEnabled && m_gpuCullPass2Pso &&
            m_hizMip0Pso && m_hizDownsamplePso && gpuCullBatchGpuAddr != 0 &&
            m_indirectArgsPass2Buf && m_occludedFlagsBuf)
        {
            m_cmdCtx.beginGpuPass("GpuCullPass2");
            m_cmdCtx.transition(m_indirectArgsPass2Buf.Get(), m_indirectArgsPass2State, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_occludedFlagsBuf.Get(),     m_occludedFlagsState,     D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_cullCountersBuf.Get(),      m_cullCountersState,      D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            for (u32 mip = 0; mip < 5; ++mip)
                m_cmdCtx.transition(m_hizMips[mip].native(), m_hizMips[mip].state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();

            GpuCullCBData cullCb2{};
            cullCb2.prevViewProj = unjitteredViewProj;
            for (u32 p = 0; p < 6; ++p)
                cullCb2.frustumPlanes[p] = Vec4(frustum.planes[p].normal, frustum.planes[p].d);
            cullCb2.hizParams = Vec4(
                static_cast<f32>(m_hizMips[0].extent().width),
                static_cast<f32>(m_hizMips[0].extent().height),
                1.0f, 0.0012f);
            cullCb2.batchMeta[0] = gpuCullBatchCount;
            cullCb2.batchMeta[1] = m_settings.frustumCulling ? 1u : 0u;
            const auto cullCb2Alloc = m_uploadRing.allocateConstant(frameSlot, cullCb2);

            cmd->SetComputeRootSignature(m_gpuCullRS.Get());
            cmd->SetPipelineState(m_gpuCullPass2Pso.Get());
            cmd->SetComputeRootConstantBufferView(0, cullCb2Alloc.gpuAddress);
            cmd->SetComputeRootShaderResourceView(1, gpuCullBatchGpuAddr);
            for (u32 mip = 0; mip < 5; ++mip)
                cmd->SetComputeRootDescriptorTable(2 + mip, m_hizMips[mip].srv().gpu);
            cmd->SetComputeRootUnorderedAccessView(7, m_indirectArgsPass2Buf->GetGPUVirtualAddress());
            cmd->SetComputeRootUnorderedAccessView(8, m_cullCountersBuf->GetGPUVirtualAddress());
            cmd->SetComputeRootUnorderedAccessView(9, m_occludedFlagsBuf->GetGPUVirtualAddress());
            cmd->Dispatch((gpuCullBatchCount + 63u) / 64u, 1u, 1u);

            m_cmdCtx.transition(m_indirectArgsPass2Buf.Get(), m_indirectArgsPass2State, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
            m_cmdCtx.transition(m_mainDepth.native(), m_mainDepth.state(), D3D12_RESOURCE_STATE_DEPTH_WRITE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();

            m_cmdCtx.beginGpuPass("GBufferPass2");
            cmd->OMSetRenderTargets(5, gbufRtvs, FALSE, &mainDsv);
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
            cmd->SetGraphicsRootDescriptorTable(10, m_windFieldMap.srv().gpu);
            if (m_vtPass.resourcesReady() && m_vtPass.feedbackBuffer())
            {
                cmd->SetGraphicsRootShaderResourceView(11, vtPageTableGpuAddr);
                cmd->SetGraphicsRootDescriptorTable(12, m_vtPass.atlasSrv().gpu);
                cmd->SetGraphicsRootDescriptorTable(13, m_vtPass.feedbackUav().gpu);
                cmd->SetGraphicsRootConstantBufferView(14, vtCbAlloc.gpuAddress);
            }

            ID3D12PipelineState* p2Pso = nullptr;
            const Mesh* p2Mesh = nullptr;
            for (const auto& item : m_opaqueItems)
            {
                if (item.isForwardOnly || item.handledByVisBuffer || item.gpuCullIndex >= kMaxGpuCullBatches) continue;
                if (meshletPipelineActive && !item.isSkinned && item.mesh && item.mesh->hasMeshlets()) continue;
                if (item.pso != p2Pso) { cmd->SetPipelineState(item.pso); p2Pso = item.pso; }
                if (item.mesh != p2Mesh)
                {
                    const auto vbv = item.mesh->vertexBufferView();
                    const auto ibv = item.mesh->indexBufferView();
                    cmd->IASetVertexBuffers(0, 1, &vbv);
                    cmd->IASetIndexBuffer(&ibv);
                    p2Mesh = item.mesh;
                }
                cmd->SetGraphicsRootConstantBufferView(1, item.objCbAddr);
                cmd->SetGraphicsRootShaderResourceView(5, item.bonePaletteAddr);
                cmd->ExecuteIndirect(m_drawIndexedSig.Get(), 1, m_indirectArgsPass2Buf.Get(),
                    static_cast<u64>(item.gpuCullIndex) * sizeof(D3D12_DRAW_INDEXED_ARGUMENTS), nullptr, 0);
            }
            for (const auto& batch : m_instancedBatches)
            {
                if (batch.handledByVisBuffer || batch.gpuCullIndex >= kMaxGpuCullBatches) continue;
                if (meshletPipelineActive && batch.mesh && batch.mesh->hasMeshlets()) continue;
                if (batch.pso != p2Pso) { cmd->SetPipelineState(batch.pso); p2Pso = batch.pso; }
                if (batch.mesh != p2Mesh)
                {
                    const auto vbv = batch.mesh->vertexBufferView();
                    const auto ibv = batch.mesh->indexBufferView();
                    cmd->IASetVertexBuffers(0, 1, &vbv);
                    cmd->IASetIndexBuffer(&ibv);
                    p2Mesh = batch.mesh;
                }
                cmd->SetGraphicsRootConstantBufferView(1, batch.objCbAddr);
                cmd->SetGraphicsRootShaderResourceView(5, identityBoneAlloc.gpuAddress);
                cmd->ExecuteIndirect(m_drawIndexedSig.Get(), 1, m_indirectArgsPass2Buf.Get(),
                    static_cast<u64>(batch.gpuCullIndex) * sizeof(D3D12_DRAW_INDEXED_ARGUMENTS), nullptr, 0);
            }
            m_cmdCtx.transition(m_mainDepth.native(), m_mainDepth.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();

            m_cmdCtx.beginGpuPass("HiZPyramidPass2");
            cmd->SetComputeRootSignature(m_hizRS.Get());
            m_cmdCtx.transition(m_hizMips[0].native(), m_hizMips[0].state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();
            const u32 m0w2 = m_hizMips[0].extent().width;
            const u32 m0h2 = m_hizMips[0].extent().height;
            const u32 d02[4] = { vpExt.width, vpExt.height, m0w2, m0h2 };
            cmd->SetPipelineState(m_hizMip0Pso.Get());
            cmd->SetComputeRoot32BitConstants(0, 4, d02, 0);
            cmd->SetComputeRootDescriptorTable(1, m_mainDepth.srv().gpu);
            cmd->SetComputeRootDescriptorTable(2, m_hizMips[0].uav().gpu);
            cmd->Dispatch((m0w2 + 7u) / 8u, (m0h2 + 7u) / 8u, 1);

            cmd->SetPipelineState(m_hizDownsamplePso.Get());
            for (u32 mip = 1; mip < 5; ++mip)
            {
                m_cmdCtx.transition(m_hizMips[mip - 1].native(), m_hizMips[mip - 1].state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.transition(m_hizMips[mip].native(),     m_hizMips[mip].state(),     D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                m_cmdCtx.flushBarriers();
                const u32 sw2 = m_hizMips[mip - 1].extent().width;
                const u32 sh2 = m_hizMips[mip - 1].extent().height;
                const u32 dw2 = m_hizMips[mip].extent().width;
                const u32 dh2 = m_hizMips[mip].extent().height;
                const u32 dims2[4] = { sw2, sh2, dw2, dh2 };
                cmd->SetComputeRoot32BitConstants(0, 4, dims2, 0);
                cmd->SetComputeRootDescriptorTable(1, m_hizMips[mip - 1].srv().gpu);
                cmd->SetComputeRootDescriptorTable(2, m_hizMips[mip].uav().gpu);
                cmd->Dispatch((dw2 + 7u) / 8u, (dh2 + 7u) / 8u, 1);
            }
            m_cmdCtx.transition(m_hizMips[4].native(), m_hizMips[4].state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();
        }

        // Acheron 26.0 — Copy GPU Streaming VT feedback to triple-buffered readback AFTER GBufferPass2
        if (m_vtFeedbackState == D3D12_RESOURCE_STATE_UNORDERED_ACCESS && m_vtPass.feedbackBuffer())
        {
            if (vtActiveThisFrame && m_vtReadback[frameSlot])
            {
                m_cmdCtx.transition(m_vtPass.feedbackBuffer(), m_vtFeedbackState, D3D12_RESOURCE_STATE_COPY_SOURCE);
                m_cmdCtx.flushBarriers();
                cmd->CopyBufferRegion(m_vtReadback[frameSlot].Get(), 0, m_vtPass.feedbackBuffer(), 0,
                    static_cast<u64>(m_vtPass.feedbackBytes()));
                m_hasVtReadback[frameSlot] = true;
            }
            m_cmdCtx.transition(m_vtPass.feedbackBuffer(), m_vtFeedbackState, D3D12_RESOURCE_STATE_COMMON);
            m_cmdCtx.flushBarriers();
        }

        // =====================================================================
        // PASS 2.15: Acheron 26.0 — GPU VSM Depth-Buffer Page-Mark Compute
        // =====================================================================
        if (vsmActiveThisFrame && m_vsmMarkBuf && m_vsmPageMarkRS && m_vsmMarkClearPso && m_vsmPageMarkPso)
        {
            m_cmdCtx.beginGpuPass("VsmPageMark");
            m_cmdCtx.transition(m_mainDepth.native(), m_mainDepth.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_vsmMarkBuf.Get(), m_vsmMarkState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            VsmMarkCBData mcb{};
            for (u32 c = 0; c < kVsmClipmaps; ++c)
            {
                mcb.clipmapViewProj[c] = vsmCb.clipmapViewProj[c];
                for (u32 k = 0; k < 4u; ++k) mcb.toroidalOrigin[c][k] = vsmCb.toroidalOrigin[c][k];
            }
            mcb.params            = vsmCb.params;
            mcb.clipmapTexelWorld = vsmCb.clipmapTexelWorld;
            mcb.markMeta[0]       = m_frameIndex;
            mcb.markMeta[1]       = kVsmTotalVirtualPages;
            const auto mcbAlloc = m_uploadRing.allocateConstant(frameSlot, mcb);

            cmd->SetComputeRootSignature(m_vsmPageMarkRS.Get());
            cmd->SetComputeRootConstantBufferView(0, frameCbAlloc.gpuAddress);
            cmd->SetComputeRootConstantBufferView(1, mcbAlloc.gpuAddress);
            cmd->SetComputeRootDescriptorTable(2, m_mainDepth.srv().gpu);
            cmd->SetComputeRootDescriptorTable(3, m_vsmMarkUav.gpu);

            cmd->SetPipelineState(m_vsmMarkClearPso.Get());
            cmd->Dispatch((kVsmTotalVirtualPages + 63u) / 64u, 1u, 1u);
            m_cmdCtx.uavBarrier(m_vsmMarkBuf.Get());
            m_cmdCtx.flushBarriers();

            cmd->SetPipelineState(m_vsmPageMarkPso.Get());
            const u32 gx = ((vpExt.width  + 3u) / 4u + 7u) / 8u;
            const u32 gy = ((vpExt.height + 3u) / 4u + 7u) / 8u;
            cmd->Dispatch((std::max)(gx, 1u), (std::max)(gy, 1u), 1u);

            m_cmdCtx.transition(m_vsmMarkBuf.Get(), m_vsmMarkState, D3D12_RESOURCE_STATE_COPY_SOURCE);
            m_cmdCtx.flushBarriers();
            if (m_vsmMarkReadback[frameSlot])
            {
                cmd->CopyBufferRegion(m_vsmMarkReadback[frameSlot].Get(), 0, m_vsmMarkBuf.Get(), 0,
                    static_cast<u64>(kVsmTotalVirtualPages) * sizeof(u32));
                m_hasVsmMarkReadback[frameSlot] = true;
            }
            m_cmdCtx.transition(m_vsmMarkBuf.Get(), m_vsmMarkState, D3D12_RESOURCE_STATE_COMMON);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();
        }

        // =====================================================================
        // ASYNC COMPUTE FENCE SYNC (Graphics Queue awaits Async Compute outputs)
        // =====================================================================
        if (useAsyncCompute)
        {
            if (asyncFenceVal != 0)
            {
                m_cmdCtx.syncGraphicsWaitAsyncCompute(frameSlot, asyncFenceVal);
            }
            m_cmdCtx.transition(m_atmoTransmittanceLut.native(), m_atmoTransmittanceLut.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_atmoSkyViewLut.native(), m_atmoSkyViewLut.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            if (m_atmoAerialLut.isValid())
                m_cmdCtx.transition(m_atmoAerialLut.native(), m_atmoAerialLut.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_cloudShape3D.native(),  m_cloudShape3D.state(),  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_cloudDetail3D.native(), m_cloudDetail3D.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            if (clusteredRanAsync)
            {
                m_cmdCtx.transition(m_clusterGridBuf.Get(),    m_clusterGridState,    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.transition(m_clusterIndicesBuf.Get(), m_clusterIndicesState, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            }
            if (oceanSimRanAsync && oceanCurRippleAsync)
            {
                m_cmdCtx.transition(m_oceanDispMap.native(),       m_oceanDispMap.state(),       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.transition(m_oceanNormalMap.native(),     m_oceanNormalMap.state(),     D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.transition(oceanCurRippleAsync->native(), oceanCurRippleAsync->state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            }
            m_cmdCtx.flushBarriers();
        }

        // =====================================================================
        // PASS 2.3: Depth-Integrated Fly-Through Volumetric Clouds & Cloud Shadows
        // =====================================================================
        if (!m_cloudNoiseBaked && m_cloudNoiseShapePso && m_cloudNoiseDetailPso)
        {
            m_cmdCtx.beginGpuPass("CloudNoise3DBake");
            m_cmdCtx.transition(m_cloudShape3D.native(),  m_cloudShape3D.state(),  D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_cloudDetail3D.native(), m_cloudDetail3D.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            cmd->SetComputeRootSignature(m_cloudNoiseRS.Get());
            cmd->SetPipelineState(m_cloudNoiseShapePso.Get());
            cmd->SetComputeRootDescriptorTable(0, m_cloudShape3D.uav().gpu);
            cmd->Dispatch(128u / 8u, 128u / 8u, 128u / 4u);

            cmd->SetPipelineState(m_cloudNoiseDetailPso.Get());
            cmd->SetComputeRootDescriptorTable(0, m_cloudDetail3D.uav().gpu);
            cmd->Dispatch(32u / 8u, 32u / 8u, 32u / 4u);

            m_cmdCtx.transition(m_cloudShape3D.native(),  m_cloudShape3D.state(),  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_cloudDetail3D.native(), m_cloudDetail3D.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();
            m_cloudNoiseBaked = true;
        }
        else
        {
            m_cmdCtx.transition(m_cloudShape3D.native(),  m_cloudShape3D.state(),  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_cloudDetail3D.native(), m_cloudDetail3D.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
        }

        rhi::GpuTexture& srcCloudTex = (m_cloudWriteIdx == 0) ? m_cloudB : m_cloudA;
        rhi::GpuTexture& dstCloudTex = (m_cloudWriteIdx == 0) ? m_cloudA : m_cloudB;
        m_cloudWriteIdx ^= 1u;
        {
            const Extent2u cExt = dstCloudTex.extent();
            const f32 effectiveCov = m_settings.volumetricCloudsEnabled ? env.cloudCoverage : 0.0f;
            const bool cloudHist = m_cloudHistoryValid && m_settings.volumetricCloudsEnabled;
            const f32 wLen = std::sqrt(env.windDirectionXZ.x * env.windDirectionXZ.x + env.windDirectionXZ.y * env.windDirectionXZ.y);
            const f32 wx = (wLen > 1e-4f) ? (env.windDirectionXZ.x / wLen) : 0.86f;
            const f32 wz = (wLen > 1e-4f) ? (env.windDirectionXZ.y / wLen) : 0.51f;

            CloudCBData ccb{};
            ccb.invViewProj    = unjitteredViewProj.inverse();
            ccb.prevViewProj   = cloudHist ? m_prevCloudViewProj : unjitteredViewProj;
            ccb.camPosAndTime  = Vec4(camera.position, elapsedTime);
            ccb.sunDirAndInt   = Vec4(sunDir, env.sunIntensity);
            ccb.sunColorAndCov = Vec4(env.sunColor, effectiveCov);
            ccb.zenithAndType  = Vec4(env.skyZenith, env.cloudType);
            ccb.horizonAndAlt  = Vec4(env.skyHorizon, env.cloudAltitude);
            ccb.groundAndThick = Vec4(env.groundBounce, env.cloudThickness);
            ccb.windAndShadow  = Vec4(wx, wz, env.cloudSpeed, m_settings.volumetricCloudsEnabled ? env.cloudShadowStrength : 0.0f);
            ccb.texAndFrame    = Vec4(static_cast<f32>(cExt.width), static_cast<f32>(cExt.height),
                                      static_cast<f32>(m_frameIndex), cloudHist ? 1.0f : 0.0f);
            const auto cAlloc = m_uploadRing.allocateConstant(frameSlot, ccb);

            m_cmdCtx.beginGpuPass("VolumetricClouds");
            m_cmdCtx.transition(srcCloudTex.native(),      srcCloudTex.state(),      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(dstCloudTex.native(),      dstCloudTex.state(),      D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_cloudShadowMap.native(), m_cloudShadowMap.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            cmd->SetComputeRootSignature(m_cloudRS.Get());
            cmd->SetPipelineState(m_cloudRenderPso.Get());
            cmd->SetComputeRootConstantBufferView(0, cAlloc.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, srcCloudTex.srv().gpu);
            cmd->SetComputeRootDescriptorTable(2, m_cloudShape3D.srv().gpu);
            cmd->SetComputeRootDescriptorTable(3, m_cloudDetail3D.srv().gpu);
            cmd->SetComputeRootDescriptorTable(4, m_atmoSkyViewLut.srv().gpu);
            cmd->SetComputeRootDescriptorTable(5, m_atmoTransmittanceLut.srv().gpu);
            cmd->SetComputeRootDescriptorTable(6, m_mainDepth.srv().gpu);
            cmd->SetComputeRootDescriptorTable(7, dstCloudTex.uav().gpu);
            cmd->SetComputeRootDescriptorTable(8, m_cloudShadowMap.uav().gpu);
            cmd->Dispatch((cExt.width + 7u) / 8u, (cExt.height + 7u) / 8u, 1);

            cmd->SetPipelineState(m_cloudShadowPso.Get());
            cmd->Dispatch(256u / 8u, 256u / 8u, 1);

            m_cmdCtx.transition(dstCloudTex.native(),      dstCloudTex.state(),      D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_cloudShadowMap.native(), m_cloudShadowMap.state(),
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();

            m_cloudHistoryValid = m_settings.volumetricCloudsEnabled;
            m_prevCloudViewProj = unjitteredViewProj;
        }

        // =====================================================================
        // PASS 2.5: True Deferred PBR 3D Box Decals (Blends into G-Buffer Albedo, Normal & Emissive BEFORE Lighting!)
        // =====================================================================
        {
            u32 decalDrawn = 0;
            reg.each<ecs::TransformComponent, ecs::DecalComponent>(
                [&](ecs::EntityId e, const auto& tr, const auto& dc) {
                    const auto* tag = reg.tryGet<ecs::TagComponent>(e);
                    if ((tag && !tag->active) || !dc.enabled || dc.color.w <= 0.001f) return;
                    if (decalDrawn == 0)
                    {
                        m_cmdCtx.beginGpuPass("DeferredDecals");
                        m_cmdCtx.flushBarriers();
                        const D3D12_CPU_DESCRIPTOR_HANDLE decalRtvs[3] = { gbufRtvs[0], gbufRtvs[1], gbufRtvs[2] };
                        cmd->OMSetRenderTargets(3, decalRtvs, FALSE, nullptr);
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

        // Transition all 5 G-Buffer MRTs to SRV for DXR 1.1, Deferred Lighting & TAA Velocity Reprojection!
        m_cmdCtx.transition(m_gbufAlbedoMetal.native(), m_gbufAlbedoMetal.state(),
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        m_cmdCtx.transition(m_gbufNormalRough.native(), m_gbufNormalRough.state(),
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        m_cmdCtx.transition(m_gbufEmissiveAo.native(),  m_gbufEmissiveAo.state(),
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        m_cmdCtx.transition(m_gbufSurfaceMeta.native(), m_gbufSurfaceMeta.state(),
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        m_cmdCtx.transition(m_gbufVelocity.native(), m_gbufVelocity.state(),
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);

        // =====================================================================
        // PASS 3: Hardware DXR 1.1 Inline RayQuery (Exact G-Buffer Normal/Roughness GI + Shadows + Reflections)
        // =====================================================================
        u32 dxrRtMatCount = 1u;
        D3D12_GPU_VIRTUAL_ADDRESS dxrRtMatGpuAddr = 0;
        if (dxrActiveThisFrame)
        {
            GpuRtMaterialData fallbackMat{};
            fallbackMat.albedoAndRough   = Vec4(0.42f, 0.44f, 0.46f, 0.65f);
            fallbackMat.emissiveAndMetal = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
            dxrRtMatCount = m_rtMaterials.empty() ? 1u : static_cast<u32>(m_rtMaterials.size());
            const auto rtMatAlloc = m_uploadRing.allocate(frameSlot, static_cast<u64>(dxrRtMatCount) * sizeof(GpuRtMaterialData), 16);
            if (m_rtMaterials.empty())
                std::memcpy(rtMatAlloc.cpuPtr, &fallbackMat, sizeof(GpuRtMaterialData));
            else
                std::memcpy(rtMatAlloc.cpuPtr, m_rtMaterials.data(), m_rtMaterials.size() * sizeof(GpuRtMaterialData));
            dxrRtMatGpuAddr = rtMatAlloc.gpuAddress;
        }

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

            m_cmdCtx.transition(m_rtGiA.native(),           m_rtGiA.state(),           D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_rtReflA.native(),         m_rtReflA.state(),         D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_rtBounceA.native(),       m_rtBounceA.state(),       D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_opaqueSceneCopy.native(), m_opaqueSceneCopy.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_atmoSkyViewLut.native(),  m_atmoSkyViewLut.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();

            RtGiCBData rcb{};
            rcb.invViewProj           = frameCB.invViewProj;
            rcb.viewProj              = viewProj;
            rcb.cameraPosAndTime      = Vec4(camera.position, elapsedTime);
            rcb.sunDirAndSoftness     = Vec4(activeLightDir, m_settings.rtShadowSoftness);
            rcb.rtParams              = Vec4(m_settings.rtAoRadius,
                                             static_cast<f32>(m_frameIndex),
                                             m_settings.rtSoftShadows ? 1.0f : 0.0f,
                                             m_settings.rtAmbientOcclusion ? 1.0f : 0.0f);
            rcb.texSizeAndStep        = Vec4(static_cast<f32>(rtExt.width), static_cast<f32>(rtExt.height), 1.0f,
                                             m_settings.rtReflectionsEnabled ? 1.0f : 0.0f);
            rcb.localLightPosAndRange = nearestTorch;
            rcb.prevViewProj          = m_taaHistoryValid ? m_prevUnjitteredViewProj : unjitteredViewProj;
            rcb.svgfParams            = Vec4((m_settings.svgfTemporalEnabled && m_rtHistoryValid) ? 1.0f : 0.0f,
                                             m_settings.svgfTemporalAlpha, 32.0f, 1.0f);
            rcb.rtSunColAndMaxMat     = Vec4(activeLightColor * activeLightInt, static_cast<f32>(dxrRtMatCount - 1u));
            const auto rtCbAlloc      = m_uploadRing.allocateConstant(frameSlot, rcb);

            // Step 1: Hardware DXR 1.1 Trace (cs_6_5) reading EXACT G-Buffer Albedo & WorldNormal/Roughness + Prev HDR Bounce + Off-Screen Material/Sky LUT!
            cmd->SetComputeRootSignature(m_rtGiRS.Get());
            cmd->SetPipelineState(m_rtGiPso.Get());
            cmd->SetComputeRootConstantBufferView(0, rtCbAlloc.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, m_rtScene.tlasSrv(frameSlot).gpu);
            cmd->SetComputeRootDescriptorTable(2, m_mainDepth.srv().gpu);
            cmd->SetComputeRootDescriptorTable(3, m_gbufAlbedoMetal.srv().gpu);
            cmd->SetComputeRootDescriptorTable(4, m_envMap.srv().gpu);
            cmd->SetComputeRootDescriptorTable(5, m_gbufNormalRough.srv().gpu);
            cmd->SetComputeRootDescriptorTable(6, m_opaqueSceneCopy.srv().gpu);
            cmd->SetComputeRootDescriptorTable(7, m_rtGiA.uav().gpu);
            cmd->SetComputeRootDescriptorTable(8, m_rtReflA.uav().gpu);
            cmd->SetComputeRootDescriptorTable(9, m_rtBounceA.uav().gpu);
            cmd->SetComputeRootShaderResourceView(10, dxrRtMatGpuAddr);
            cmd->SetComputeRootDescriptorTable(11, m_atmoSkyViewLut.srv().gpu);
            cmd->Dispatch(gx, gy, 1);

            // Step 2: SVGF Temporal Reprojection + 5x5 Normal/Depth Bilateral A-Trous Spatial Denoise
            auto runSvgfSignal = [&](rhi::GpuTexture& rawIn,
                                     rhi::GpuTexture& scratchOut,
                                     rhi::GpuTexture& finalOut,
                                     rhi::GpuTexture& histTex,
                                     f32 normalPower,
                                     f32 isShadowPass) {
                RtGiCBData cb1 = rcb;
                cb1.texSizeAndStep.z = 1.0f;
                cb1.svgfParams = Vec4((m_settings.svgfTemporalEnabled && m_rtHistoryValid) ? 1.0f : 0.0f,
                                      m_settings.svgfTemporalAlpha,
                                      normalPower,
                                      isShadowPass);
                const auto cb1Alloc = m_uploadRing.allocateConstant(frameSlot, cb1);

                m_cmdCtx.transition(rawIn.native(),      rawIn.state(),      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.transition(histTex.native(),    histTex.state(),    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.transition(scratchOut.native(), scratchOut.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                m_cmdCtx.flushBarriers();

                cmd->SetComputeRootSignature(m_rtDenoiseRS.Get());
                cmd->SetPipelineState(m_rtTemporalPso.Get());
                cmd->SetComputeRootConstantBufferView(0, cb1Alloc.gpuAddress);
                cmd->SetComputeRootDescriptorTable(1, m_mainDepth.srv().gpu);
                cmd->SetComputeRootDescriptorTable(2, rawIn.srv().gpu);
                cmd->SetComputeRootDescriptorTable(3, m_gbufNormalRough.srv().gpu);
                cmd->SetComputeRootDescriptorTable(4, m_gbufVelocity.srv().gpu);
                cmd->SetComputeRootDescriptorTable(5, histTex.srv().gpu);
                cmd->SetComputeRootDescriptorTable(6, scratchOut.uav().gpu);
                cmd->Dispatch(gx, gy, 1);

                m_cmdCtx.transition(scratchOut.native(), scratchOut.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.transition(histTex.native(),    histTex.state(),    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                m_cmdCtx.flushBarriers();

                cmd->SetPipelineState(m_rtDenoisePso.Get());
                cmd->SetComputeRootConstantBufferView(0, cb1Alloc.gpuAddress);
                cmd->SetComputeRootDescriptorTable(1, m_mainDepth.srv().gpu);
                cmd->SetComputeRootDescriptorTable(2, scratchOut.srv().gpu);
                cmd->SetComputeRootDescriptorTable(3, m_gbufNormalRough.srv().gpu);
                cmd->SetComputeRootDescriptorTable(4, m_gbufVelocity.srv().gpu);
                cmd->SetComputeRootDescriptorTable(5, rawIn.srv().gpu);
                cmd->SetComputeRootDescriptorTable(6, histTex.uav().gpu);
                cmd->Dispatch(gx, gy, 1);

                RtGiCBData cb2 = cb1;
                cb2.texSizeAndStep.z = 2.0f;
                const auto cb2Alloc = m_uploadRing.allocateConstant(frameSlot, cb2);

                m_cmdCtx.transition(histTex.native(),  histTex.state(),  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.transition(finalOut.native(), finalOut.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                m_cmdCtx.flushBarriers();

                rhi::GpuTexture& safeDummyT4 = (finalOut.native() == scratchOut.native()) ? rawIn : scratchOut;
                cmd->SetComputeRootConstantBufferView(0, cb2Alloc.gpuAddress);
                cmd->SetComputeRootDescriptorTable(1, m_mainDepth.srv().gpu);
                cmd->SetComputeRootDescriptorTable(2, histTex.srv().gpu);
                cmd->SetComputeRootDescriptorTable(3, m_gbufNormalRough.srv().gpu);
                cmd->SetComputeRootDescriptorTable(4, m_gbufVelocity.srv().gpu);
                cmd->SetComputeRootDescriptorTable(5, safeDummyT4.srv().gpu);
                cmd->SetComputeRootDescriptorTable(6, finalOut.uav().gpu);
                cmd->Dispatch(gx, gy, 1);
            };

            runSvgfSignal(m_rtGiA, m_rtGiB, m_rtGiA, m_rtGiHistory, 32.0f, 1.0f);
            if (m_settings.rtReflectionsEnabled)
            {
                runSvgfSignal(m_rtReflA, m_rtReflB, m_rtReflB, m_rtReflHistory, 48.0f, 0.0f);
            }
            if (m_settings.rtAmbientOcclusion)
            {
                runSvgfSignal(m_rtBounceA, m_rtBounceB, m_rtBounceB, m_rtBounceHistory, 24.0f, 0.0f);
            }

            m_cmdCtx.transition(m_rtGiA.native(),     m_rtGiA.state(),     D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_rtReflB.native(),   m_rtReflB.state(),   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_rtBounceB.native(), m_rtBounceB.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_rtHistoryValid = true;
            m_cmdCtx.endGpuPass();
        }
        else
        {
            m_cmdCtx.transition(m_rtGiA.native(),     m_rtGiA.state(),     D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_rtReflB.native(),   m_rtReflB.state(),   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_rtBounceB.native(), m_rtBounceB.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_rtHistoryValid = false;
        }

        // =====================================================================
        // PASS 3.2: Hardware DXR 1.1 Material-Aware Toroidal 3D DDGI Probe Volume (12x6x12)
        // =====================================================================
        constexpr f32 kDdgiStepXZ = 6.0f;
        constexpr f32 kDdgiStepY  = 3.0f;
        const int targetScrollX = static_cast<int>(std::floor(camera.position.x / kDdgiStepXZ));
        const int targetScrollY = static_cast<int>(std::floor(camera.position.y / kDdgiStepY));
        const int targetScrollZ = static_cast<int>(std::floor(camera.position.z / kDdgiStepXZ));
        int deltaScrollX = 0;
        int deltaScrollY = 0;
        int deltaScrollZ = 0;
        if (!m_ddgiHistoryValid)
        {
            m_ddgiScrollX = targetScrollX;
            m_ddgiScrollY = targetScrollY;
            m_ddgiScrollZ = targetScrollZ;
        }
        else
        {
            deltaScrollX = targetScrollX - m_ddgiScrollX;
            deltaScrollY = targetScrollY - m_ddgiScrollY;
            deltaScrollZ = targetScrollZ - m_ddgiScrollZ;
            m_ddgiScrollX = targetScrollX;
            m_ddgiScrollY = targetScrollY;
            m_ddgiScrollZ = targetScrollZ;
        }
        m_ddgiGridOrigin = Vec3(
            static_cast<f32>(m_ddgiScrollX) * kDdgiStepXZ - 33.0f,
            static_cast<f32>(m_ddgiScrollY) * kDdgiStepY  - 4.5f,
            static_cast<f32>(m_ddgiScrollZ) * kDdgiStepXZ - 33.0f);
        const bool runDdgi = dxrActiveThisFrame && m_settings.ddgiEnabled && m_settings.ddgiStrength > 0.01f &&
                             m_ddgiTracePso && m_ddgiIrradiancePso && m_ddgiDepthPso;
        u32 ddgiReadIdx = m_ddgiWriteIdx ^ 1u;
        if (runDdgi)
        {
            rhi::GpuTexture& prevIrr = m_ddgiIrradiance[m_ddgiWriteIdx ^ 1u];
            rhi::GpuTexture& prevDep = m_ddgiDepth[m_ddgiWriteIdx ^ 1u];
            rhi::GpuTexture& curIrr  = m_ddgiIrradiance[m_ddgiWriteIdx];
            rhi::GpuTexture& curDep  = m_ddgiDepth[m_ddgiWriteIdx];

            m_cmdCtx.beginGpuPass("DDGI_Probes");
            m_cmdCtx.transition(m_atmoSkyViewLut.native(), m_atmoSkyViewLut.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(prevIrr.native(), prevIrr.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(prevDep.native(), prevDep.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_ddgiRayData.native(), m_ddgiRayData.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_ddgiProbeOffsetsBuf.Get(), m_ddgiProbeOffsetsState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();

            DdgiCBData dcb{};
            dcb.originAndSpacingX   = Vec4(m_ddgiGridOrigin, kDdgiStepXZ);
            dcb.gridDimsAndSpacingY = Vec4(12.0f, 6.0f, 12.0f, kDdgiStepY);
            dcb.sunDirAndInt        = Vec4(activeLightDir, activeLightInt);
            dcb.sunColAndFrame      = Vec4(activeLightColor, static_cast<f32>(m_frameIndex));
            dcb.hysteresisAndAtlas  = Vec4(m_ddgiHistoryValid ? 0.94f : 0.0f, 0.85f, 36.0f, 32.0f);
            dcb.scrollOffset[0]     = m_ddgiScrollX;
            dcb.scrollOffset[1]     = m_ddgiScrollY;
            dcb.scrollOffset[2]     = m_ddgiScrollZ;
            dcb.scrollOffset[3]     = static_cast<int>(dxrRtMatCount - 1u);
            dcb.scrollDelta[0]      = deltaScrollX;
            dcb.scrollDelta[1]      = deltaScrollY;
            dcb.scrollDelta[2]      = deltaScrollZ;
            dcb.scrollDelta[3]      = m_settings.ddgiLocalLightBounceEnabled ? static_cast<int>(lightCount) : 0;
            dcb.relocationParams    = Vec4(m_settings.ddgiProbeRelocationEnabled ? 1.0f : 0.0f,
                                           0.42f, 0.28f, m_ddgiHistoryValid ? 1.0f : 0.0f);
            const auto ddgiAlloc = m_uploadRing.allocateConstant(frameSlot, dcb);

            cmd->SetComputeRootSignature(m_ddgiTraceRS.Get());
            cmd->SetPipelineState(m_ddgiTracePso.Get());
            cmd->SetComputeRootConstantBufferView(0, ddgiAlloc.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, m_rtScene.tlasSrv(frameSlot).gpu);
            cmd->SetComputeRootDescriptorTable(2, m_atmoSkyViewLut.srv().gpu);
            cmd->SetComputeRootDescriptorTable(3, prevIrr.srv().gpu);
            cmd->SetComputeRootDescriptorTable(4, prevDep.srv().gpu);
            cmd->SetComputeRootDescriptorTable(5, m_ddgiRayData.uav().gpu);
            cmd->SetComputeRootShaderResourceView(6, dxrRtMatGpuAddr);
            cmd->SetComputeRootShaderResourceView(7, lightsAlloc.gpuAddress);
            cmd->SetComputeRootShaderResourceView(8, m_ddgiProbeOffsetsBuf->GetGPUVirtualAddress());
            cmd->Dispatch(864, 1, 1);

            m_cmdCtx.transition(m_ddgiRayData.native(), m_ddgiRayData.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(curIrr.native(), curIrr.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(curDep.native(), curDep.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_ddgiProbeOffsetsBuf.Get(), m_ddgiProbeOffsetsState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            cmd->SetComputeRootSignature(m_ddgiUpdateRS.Get());
            cmd->SetComputeRootConstantBufferView(0, ddgiAlloc.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, prevIrr.srv().gpu);
            cmd->SetComputeRootDescriptorTable(2, prevDep.srv().gpu);
            cmd->SetComputeRootDescriptorTable(3, m_ddgiRayData.srv().gpu);
            cmd->SetComputeRootDescriptorTable(4, curIrr.uav().gpu);
            cmd->SetComputeRootDescriptorTable(5, curDep.uav().gpu);
            cmd->SetComputeRootUnorderedAccessView(6, m_ddgiProbeOffsetsBuf->GetGPUVirtualAddress());

            cmd->SetPipelineState(m_ddgiIrradiancePso.Get());
            cmd->Dispatch(36, 24, 1);
            cmd->SetPipelineState(m_ddgiDepthPso.Get());
            cmd->Dispatch(36, 24, 1);
            if (m_ddgiRelocatePso)
            {
                cmd->SetPipelineState(m_ddgiRelocatePso.Get());
                cmd->Dispatch(14, 1, 1);
            }

            m_cmdCtx.transition(curIrr.native(), curIrr.state(),
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(curDep.native(), curDep.state(),
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_ddgiProbeOffsetsBuf.Get(), m_ddgiProbeOffsetsState,
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();

            ddgiReadIdx = m_ddgiWriteIdx;
            m_ddgiWriteIdx ^= 1u;
            m_ddgiHistoryValid = true;
        }
        else
        {
            m_cmdCtx.transition(m_ddgiIrradiance[ddgiReadIdx].native(), m_ddgiIrradiance[ddgiReadIdx].state(),
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_ddgiDepth[ddgiReadIdx].native(), m_ddgiDepth[ddgiReadIdx].state(),
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_ddgiProbeOffsetsBuf.Get(), m_ddgiProbeOffsetsState,
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
        }

        // =====================================================================
        // PASS 3.2b: 2nd Far-World Toroidal 3D DDGI Probe Cascade (12x6x12 @ 18m x 8m)
        // =====================================================================
        constexpr f32 kDdgiFarStepXZ = 18.0f;
        constexpr f32 kDdgiFarStepY  = 8.0f;
        const int targetFarScrollX = static_cast<int>(std::floor(camera.position.x / kDdgiFarStepXZ));
        const int targetFarScrollY = static_cast<int>(std::floor(camera.position.y / kDdgiFarStepY));
        const int targetFarScrollZ = static_cast<int>(std::floor(camera.position.z / kDdgiFarStepXZ));
        int deltaFarScrollX = 0;
        int deltaFarScrollY = 0;
        int deltaFarScrollZ = 0;
        if (!m_ddgiFarHistoryValid)
        {
            m_ddgiFarScrollX = targetFarScrollX;
            m_ddgiFarScrollY = targetFarScrollY;
            m_ddgiFarScrollZ = targetFarScrollZ;
        }
        else
        {
            deltaFarScrollX = targetFarScrollX - m_ddgiFarScrollX;
            deltaFarScrollY = targetFarScrollY - m_ddgiFarScrollY;
            deltaFarScrollZ = targetFarScrollZ - m_ddgiFarScrollZ;
            m_ddgiFarScrollX = targetFarScrollX;
            m_ddgiFarScrollY = targetFarScrollY;
            m_ddgiFarScrollZ = targetFarScrollZ;
        }
        m_ddgiFarGridOrigin = Vec3(
            static_cast<f32>(m_ddgiFarScrollX) * kDdgiFarStepXZ - 99.0f,
            static_cast<f32>(m_ddgiFarScrollY) * kDdgiFarStepY  - 12.0f,
            static_cast<f32>(m_ddgiFarScrollZ) * kDdgiFarStepXZ - 99.0f);

        const bool ddgiFarEnabledThisFrame = runDdgi && m_settings.ddgiFarCascadeEnabled;
        const bool runDdgiFar = ddgiFarEnabledThisFrame && (!m_ddgiFarHistoryValid || (m_frameIndex & 1u) == 0u);
        u32 ddgiFarReadIdx = m_ddgiFarWriteIdx ^ 1u;
        if (runDdgiFar)
        {
            rhi::GpuTexture& prevFarIrr = m_ddgiFarIrradiance[m_ddgiFarWriteIdx ^ 1u];
            rhi::GpuTexture& prevFarDep = m_ddgiFarDepth[m_ddgiFarWriteIdx ^ 1u];
            rhi::GpuTexture& curFarIrr  = m_ddgiFarIrradiance[m_ddgiFarWriteIdx];
            rhi::GpuTexture& curFarDep  = m_ddgiFarDepth[m_ddgiFarWriteIdx];

            m_cmdCtx.beginGpuPass("DDGI_FarCascade");
            m_cmdCtx.transition(m_atmoSkyViewLut.native(), m_atmoSkyViewLut.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(prevFarIrr.native(), prevFarIrr.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(prevFarDep.native(), prevFarDep.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_ddgiRayData.native(), m_ddgiRayData.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_ddgiFarProbeOffsetsBuf.Get(), m_ddgiFarProbeOffsetsState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();

            DdgiCBData fdcb{};
            fdcb.originAndSpacingX   = Vec4(m_ddgiFarGridOrigin, kDdgiFarStepXZ);
            fdcb.gridDimsAndSpacingY = Vec4(12.0f, 6.0f, 12.0f, kDdgiFarStepY);
            fdcb.sunDirAndInt        = Vec4(sunDir, env.sunIntensity);
            fdcb.sunColAndFrame      = Vec4(env.sunColor, static_cast<f32>(m_frameIndex + 7u));
            fdcb.hysteresisAndAtlas  = Vec4(m_ddgiFarHistoryValid ? 0.94f : 0.0f, 0.85f, 36.0f, 32.0f);
            fdcb.scrollOffset[0]     = m_ddgiFarScrollX;
            fdcb.scrollOffset[1]     = m_ddgiFarScrollY;
            fdcb.scrollOffset[2]     = m_ddgiFarScrollZ;
            fdcb.scrollOffset[3]     = static_cast<int>(dxrRtMatCount - 1u);
            fdcb.scrollDelta[0]      = deltaFarScrollX;
            fdcb.scrollDelta[1]      = deltaFarScrollY;
            fdcb.scrollDelta[2]      = deltaFarScrollZ;
            fdcb.scrollDelta[3]      = m_settings.ddgiLocalLightBounceEnabled ? static_cast<int>(lightCount) : 0;
            fdcb.relocationParams    = Vec4(m_settings.ddgiProbeRelocationEnabled ? 1.0f : 0.0f,
                                            0.42f, 0.28f, m_ddgiFarHistoryValid ? 1.0f : 0.0f);
            const auto farAlloc = m_uploadRing.allocateConstant(frameSlot, fdcb);

            cmd->SetComputeRootSignature(m_ddgiTraceRS.Get());
            cmd->SetPipelineState(m_ddgiTracePso.Get());
            cmd->SetComputeRootConstantBufferView(0, farAlloc.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, m_rtScene.tlasSrv(frameSlot).gpu);
            cmd->SetComputeRootDescriptorTable(2, m_atmoSkyViewLut.srv().gpu);
            cmd->SetComputeRootDescriptorTable(3, prevFarIrr.srv().gpu);
            cmd->SetComputeRootDescriptorTable(4, prevFarDep.srv().gpu);
            cmd->SetComputeRootDescriptorTable(5, m_ddgiRayData.uav().gpu);
            cmd->SetComputeRootShaderResourceView(6, dxrRtMatGpuAddr);
            cmd->SetComputeRootShaderResourceView(7, lightsAlloc.gpuAddress);
            cmd->SetComputeRootShaderResourceView(8, m_ddgiFarProbeOffsetsBuf->GetGPUVirtualAddress());
            cmd->Dispatch(864, 1, 1);

            m_cmdCtx.transition(m_ddgiRayData.native(), m_ddgiRayData.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(curFarIrr.native(), curFarIrr.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(curFarDep.native(), curFarDep.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_ddgiFarProbeOffsetsBuf.Get(), m_ddgiFarProbeOffsetsState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            cmd->SetComputeRootSignature(m_ddgiUpdateRS.Get());
            cmd->SetComputeRootConstantBufferView(0, farAlloc.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, prevFarIrr.srv().gpu);
            cmd->SetComputeRootDescriptorTable(2, prevFarDep.srv().gpu);
            cmd->SetComputeRootDescriptorTable(3, m_ddgiRayData.srv().gpu);
            cmd->SetComputeRootDescriptorTable(4, curFarIrr.uav().gpu);
            cmd->SetComputeRootDescriptorTable(5, curFarDep.uav().gpu);
            cmd->SetComputeRootUnorderedAccessView(6, m_ddgiFarProbeOffsetsBuf->GetGPUVirtualAddress());

            cmd->SetPipelineState(m_ddgiIrradiancePso.Get());
            cmd->Dispatch(36, 24, 1);
            cmd->SetPipelineState(m_ddgiDepthPso.Get());
            cmd->Dispatch(36, 24, 1);
            if (m_ddgiRelocatePso)
            {
                cmd->SetPipelineState(m_ddgiRelocatePso.Get());
                cmd->Dispatch(14, 1, 1);
            }

            m_cmdCtx.transition(curFarIrr.native(), curFarIrr.state(),
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(curFarDep.native(), curFarDep.state(),
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_ddgiFarProbeOffsetsBuf.Get(), m_ddgiFarProbeOffsetsState,
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();

            ddgiFarReadIdx = m_ddgiFarWriteIdx;
            m_ddgiFarWriteIdx ^= 1u;
            m_ddgiFarHistoryValid = true;
        }
        else
        {
            m_cmdCtx.transition(m_ddgiFarIrradiance[ddgiFarReadIdx].native(), m_ddgiFarIrradiance[ddgiFarReadIdx].state(),
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_ddgiFarDepth[ddgiFarReadIdx].native(), m_ddgiFarDepth[ddgiFarReadIdx].state(),
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_ddgiFarProbeOffsetsBuf.Get(), m_ddgiFarProbeOffsetsState,
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
        }

        // =====================================================================
        // PASS 3.3: Parallax-Corrected Local Reflection Probe Atlas Bake (up to 4 x 256x256 tiles)
        // =====================================================================
        struct LocalReflProbeEntry
        {
            Vec3 pos{ 0.0f };
            Vec3 extents{ 10.0f, 5.0f, 10.0f };
            f32  blendDist{ 2.0f };
            f32  intensity{ 1.0f };
            u32  priority{ 0 };
        };
        std::vector<LocalReflProbeEntry> activeReflProbes;
        if (m_settings.localReflectionProbesEnabled)
        {
            reg.each<ecs::TransformComponent, ecs::ReflectionProbeComponent>(
                [&](ecs::EntityId e, const auto& tr, const auto& rp) {
                    if (!rp.enabled) return;
                    const auto* tag = reg.tryGet<ecs::TagComponent>(e);
                    if (tag && !tag->active) return;
                    const Vec3 wp(tr.worldMatrix.m._41, tr.worldMatrix.m._42, tr.worldMatrix.m._43);
                    activeReflProbes.push_back(LocalReflProbeEntry{
                        .pos       = wp,
                        .extents   = rp.boxExtents,
                        .blendDist = rp.blendDistance,
                        .intensity = rp.intensity,
                        .priority  = rp.priority
                    });
                });
            std::sort(activeReflProbes.begin(), activeReflProbes.end(),
                [&](const LocalReflProbeEntry& a, const LocalReflProbeEntry& b) {
                    if (a.priority != b.priority) return a.priority > b.priority;
                    return (a.pos - camera.position).lengthSq() < (b.pos - camera.position).lengthSq();
                });
            if (activeReflProbes.size() > 4) activeReflProbes.resize(4);
            if (activeReflProbes.empty() && dxrActiveThisFrame)
            {
                activeReflProbes.push_back(LocalReflProbeEntry{
                    .pos       = Vec3(camera.position.x, camera.position.y + 1.5f, camera.position.z),
                    .extents   = Vec3(24.0f, 12.0f, 24.0f),
                    .blendDist = 4.0f,
                    .intensity = 0.85f,
                    .priority  = 0u
                });
            }
        }

        const bool wantProbeBake = dxrActiveThisFrame && m_settings.localReflectionProbesEnabled &&
                                   m_reflProbeBakePso && m_reflProbeBakeRS && m_localReflProbeAtlas.isValid() &&
                                   !activeReflProbes.empty() &&
                                   (m_reflProbesDirty || (elapsedTime - m_lastReflProbeBakeTime) > 0.75f || elapsedTime < m_lastReflProbeBakeTime);
        if (wantProbeBake)
        {
            m_cmdCtx.beginGpuPass("LocalReflProbeBake");
            m_cmdCtx.transition(m_atmoSkyViewLut.native(), m_atmoSkyViewLut.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_localReflProbeAtlas.native(), m_localReflProbeAtlas.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            cmd->SetComputeRootSignature(m_reflProbeBakeRS.Get());
            cmd->SetPipelineState(m_reflProbeBakePso.Get());
            cmd->SetComputeRootDescriptorTable(1, m_rtScene.tlasSrv(frameSlot).gpu);
            cmd->SetComputeRootDescriptorTable(2, m_atmoSkyViewLut.srv().gpu);
            cmd->SetComputeRootShaderResourceView(3, dxrRtMatGpuAddr);
            cmd->SetComputeRootShaderResourceView(4, lightsAlloc.gpuAddress);
            cmd->SetComputeRootDescriptorTable(5, m_localReflProbeAtlas.uav().gpu);

            for (u32 pi = 0; pi < static_cast<u32>(activeReflProbes.size()); ++pi)
            {
                ProbeBakeCBData pbcb{};
                pbcb.probePosAndFlags    = Vec4(activeReflProbes[pi].pos, static_cast<f32>(pi));
                pbcb.sunDirAndInt        = Vec4(sunDir, env.sunIntensity);
                pbcb.sunColAndCounts     = Vec4(env.sunColor, static_cast<f32>(dxrRtMatCount - 1u));
                pbcb.skyZenithAndLightCnt = Vec4(env.skyZenith, static_cast<f32>(lightCount));
                pbcb.skyHorizonAndAmb    = Vec4(env.skyHorizon, env.ambientIblStrength);
                pbcb.groundColorAndHasDxr = Vec4(env.groundBounce, dxrActiveThisFrame ? 1.0f : 0.0f);
                const auto pbAlloc = m_uploadRing.allocateConstant(frameSlot, pbcb);
                cmd->SetComputeRootConstantBufferView(0, pbAlloc.gpuAddress);
                cmd->Dispatch(32, 32, 1);
            }

            m_cmdCtx.uavBarrier(m_localReflProbeAtlas.native());
            m_cmdCtx.transition(m_localReflProbeAtlas.native(), m_localReflProbeAtlas.state(),
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();
            m_reflProbesDirty = false;
            m_lastReflProbeBakeTime = elapsedTime;
        }
        else if (m_localReflProbeAtlas.isValid())
        {
            m_cmdCtx.transition(m_localReflProbeAtlas.native(), m_localReflProbeAtlas.state(),
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
        }
        m_activeReflProbeCount = (!m_reflProbesDirty && m_settings.localReflectionProbesEnabled && dxrActiveThisFrame)
                                 ? static_cast<u32>(activeReflProbes.size()) : 0u;

        // =====================================================================
        // PASS 3.5: Legacy 2D Volumetric Fog (only when 3D Froxel Fog is disabled)
        // =====================================================================
        const bool runFroxelFog = m_settings.froxelFogEnabled && m_froxelInjectPso && m_froxelAccumPso;
        const bool runVolFog = !runFroxelFog && m_settings.volumetricFogEnabled && env.volumetricFogDensity > 1e-5f;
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
            vcb.sunDirAndIntensity    = Vec4(activeLightDir, activeLightInt);
            vcb.sunColorAndAniso      = Vec4(activeLightColor, env.volumetricAnisotropy);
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
        // PASS 3.5B: Unified 3D Frustum-Aligned Froxel Volumetric Fog (160x90x64)
        // =====================================================================
        if (runFroxelFog || !m_froxelHistoryValid)
        {
            rhi::GpuTexture& prevFrox = (m_froxelWriteIdx == 0u) ? m_froxelRawB : m_froxelRawA;
            rhi::GpuTexture& curFrox  = (m_froxelWriteIdx == 0u) ? m_froxelRawA : m_froxelRawB;

            m_cmdCtx.beginGpuPass("FroxelVolumetricFog");
            m_cmdCtx.transition(m_shadowMap.native(), m_shadowMap.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_cloudShadowMap.native(), m_cloudShadowMap.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_localShadowAtlas.native(), m_localShadowAtlas.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(prevFrox.native(), prevFrox.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(curFrox.native(),  curFrox.state(),  D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            FroxelCBData fcb{};
            fcb.invViewProj       = unjitteredViewProj.inverse();
            fcb.prevViewProj      = m_froxelHistoryValid ? m_prevUnjitteredViewProj : unjitteredViewProj;
            for (u32 c = 0; c < 4; ++c) fcb.cascadeVP[c] = cascadeVPs[c];
            fcb.cascadeSplits     = frameCB.cascadeSplits;
            fcb.camPosAndTime     = Vec4(camera.position, elapsedTime);
            fcb.camForwardAndHist = Vec4(camera.forward, m_froxelHistoryValid ? 1.0f : 0.0f);
            fcb.sunDirAndInt      = Vec4(activeLightDir, activeLightInt);
            fcb.sunColAndAniso    = Vec4(activeLightColor, env.volumetricAnisotropy);
            const f32 froxelDens  = (runFroxelFog && m_settings.volumetricFogEnabled)
                ? env.volumetricFogDensity * m_settings.volumetricFogStrength : 0.0f;
            fcb.fogParams         = Vec4(froxelDens, env.volumetricHeightFalloff, 0.25f, 140.0f);
            fcb.skyAndLights      = Vec4(env.skyHorizon, static_cast<f32>(lightCount));
            fcb.cloudAndFrame     = Vec4(camera.position.x, camera.position.z, 1.0f / 240.0f,
                                         m_settings.volumetricCloudsEnabled ? env.cloudShadowStrength : 0.0f);
            fcb.gridDims          = Vec4(160.0f, 90.0f, 64.0f, static_cast<f32>(m_frameIndex));
            fcb.localShadowParams = Vec4(m_settings.localShadowsEnabled ? m_settings.localShadowStrength : 0.0f,
                                         static_cast<f32>(localTileCount), nightWeight, 0.0f);
            const auto froxelAlloc = m_uploadRing.allocateConstant(frameSlot, fcb);

            cmd->SetComputeRootSignature(m_froxelRS.Get());
            cmd->SetPipelineState(m_froxelInjectPso.Get());
            cmd->SetComputeRootConstantBufferView(0, froxelAlloc.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, m_shadowMap.srv().gpu);
            cmd->SetComputeRootDescriptorTable(2, m_cloudShadowMap.srv().gpu);
            cmd->SetComputeRootShaderResourceView(3, lightsAlloc.gpuAddress);
            cmd->SetComputeRootDescriptorTable(4, prevFrox.srv().gpu);
            cmd->SetComputeRootDescriptorTable(5, prevFrox.srv().gpu);
            cmd->SetComputeRootDescriptorTable(6, curFrox.uav().gpu);
            cmd->SetComputeRootDescriptorTable(7, m_localShadowAtlas.srv().gpu);
            cmd->SetComputeRootShaderResourceView(8, localTilesAlloc.gpuAddress);
            cmd->Dispatch(160u / 8u, (90u + 7u) / 8u, 64u / 4u);

            m_cmdCtx.transition(curFrox.native(), curFrox.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_froxelIntegrated.native(), m_froxelIntegrated.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            cmd->SetPipelineState(m_froxelAccumPso.Get());
            cmd->SetComputeRootDescriptorTable(5, curFrox.srv().gpu);
            cmd->SetComputeRootDescriptorTable(6, m_froxelIntegrated.uav().gpu);
            cmd->Dispatch(160u / 8u, (90u + 7u) / 8u, 1);

            m_cmdCtx.transition(m_froxelIntegrated.native(), m_froxelIntegrated.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();

            m_froxelWriteIdx ^= 1u;
            m_froxelHistoryValid = true;
        }
        else
        {
            m_cmdCtx.transition(m_froxelIntegrated.native(), m_froxelIntegrated.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
        }

        // =====================================================================
        // PASS 4: Compute GTAO + Coupled Multi-Bounce SSGI + Bilateral Blur
        // =====================================================================
        if (m_settings.ssaoEnabled && m_settings.ssaoIntensity > 0.001f)
        {
            m_cmdCtx.beginGpuPass("ComputeGTAO_SSGI");
            const Extent2u sExt = m_ssaoRaw.extent();
            const u32 gx = (sExt.width + 7) / 8;
            const u32 gy = (sExt.height + 7) / 8;
            const f32 ssgiStr = m_settings.ssgiEnabled ? m_settings.ssgiStrength : 0.0f;

            cmd->SetComputeRootSignature(m_ssaoRS.Get());
            m_cmdCtx.transition(m_ssaoRaw.native(),         m_ssaoRaw.state(),         D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_ssaoBlur.native(),        m_ssaoBlur.state(),        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_ssgiRaw.native(),         m_ssgiRaw.state(),         D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_ssgiBlur.native(),        m_ssgiBlur.state(),        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_opaqueSceneCopy.native(), m_opaqueSceneCopy.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();

            SsaoCBData scb{};
            scb.invProj          = activeProj.inverse();
            scb.view             = camera.view;
            scb.texSizeAndRadius = { static_cast<f32>(sExt.width), static_cast<f32>(sExt.height), m_settings.ssaoRadius, m_settings.ssaoIntensity };
            scb.blurDirAndDepth  = { 1.0f / static_cast<f32>(sExt.width), 0.0f, m_settings.ssaoBias, ssgiStr };
            scb.invViewProj      = frameCB.invViewProj;
            scb.prevViewProj     = m_taaHistoryValid ? m_prevUnjitteredViewProj : unjitteredViewProj;
            scb.invView          = camera.view.inverse();
            const auto genCb = m_uploadRing.allocateConstant(frameSlot, scb);

            cmd->SetPipelineState(m_ssaoGenPso.Get());
            cmd->SetComputeRootConstantBufferView(0, genCb.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, m_mainDepth.srv().gpu);
            cmd->SetComputeRootDescriptorTable(2, m_ssaoBlur.srv().gpu);
            cmd->SetComputeRootDescriptorTable(3, m_ssaoRaw.uav().gpu);
            cmd->SetComputeRootDescriptorTable(4, m_gbufNormalRough.srv().gpu);
            cmd->SetComputeRootDescriptorTable(5, m_opaqueSceneCopy.srv().gpu);
            cmd->SetComputeRootDescriptorTable(6, m_ssgiBlur.srv().gpu);
            cmd->SetComputeRootDescriptorTable(7, m_ssgiRaw.uav().gpu);
            cmd->Dispatch(gx, gy, 1);

            m_cmdCtx.transition(m_ssaoRaw.native(),  m_ssaoRaw.state(),  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_ssaoBlur.native(), m_ssaoBlur.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_ssgiRaw.native(),  m_ssgiRaw.state(),  D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_ssgiBlur.native(), m_ssgiBlur.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            cmd->SetPipelineState(m_ssaoBlurPso.Get());
            cmd->SetComputeRootConstantBufferView(0, genCb.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, m_mainDepth.srv().gpu);
            cmd->SetComputeRootDescriptorTable(2, m_ssaoRaw.srv().gpu);
            cmd->SetComputeRootDescriptorTable(3, m_ssaoBlur.uav().gpu);
            cmd->SetComputeRootDescriptorTable(4, m_gbufNormalRough.srv().gpu);
            cmd->SetComputeRootDescriptorTable(5, m_opaqueSceneCopy.srv().gpu);
            cmd->SetComputeRootDescriptorTable(6, m_ssgiRaw.srv().gpu);
            cmd->SetComputeRootDescriptorTable(7, m_ssgiBlur.uav().gpu);
            cmd->Dispatch(gx, gy, 1);

            m_cmdCtx.transition(m_ssaoBlur.native(), m_ssaoBlur.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_ssaoRaw.native(),  m_ssaoRaw.state(),  D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_ssgiBlur.native(), m_ssgiBlur.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_ssgiRaw.native(),  m_ssgiRaw.state(),  D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            scb.blurDirAndDepth = { 0.0f, 1.0f / static_cast<f32>(sExt.height), m_settings.ssaoBias, ssgiStr };
            const auto blurVCb = m_uploadRing.allocateConstant(frameSlot, scb);
            cmd->SetComputeRootConstantBufferView(0, blurVCb.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, m_mainDepth.srv().gpu);
            cmd->SetComputeRootDescriptorTable(2, m_ssaoBlur.srv().gpu);
            cmd->SetComputeRootDescriptorTable(3, m_ssaoRaw.uav().gpu);
            cmd->SetComputeRootDescriptorTable(4, m_gbufNormalRough.srv().gpu);
            cmd->SetComputeRootDescriptorTable(5, m_opaqueSceneCopy.srv().gpu);
            cmd->SetComputeRootDescriptorTable(6, m_ssgiBlur.srv().gpu);
            cmd->SetComputeRootDescriptorTable(7, m_ssgiRaw.uav().gpu);
            cmd->Dispatch(gx, gy, 1);

            m_cmdCtx.transition(m_ssaoRaw.native(), m_ssaoRaw.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_ssgiRaw.native(), m_ssgiRaw.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();
        }
        else
        {
            m_cmdCtx.transition(m_ssaoRaw.native(), m_ssaoRaw.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_ssgiRaw.native(), m_ssgiRaw.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
        }

        // Compute projected screen-space Sun / Moon UV once (shared by Contact Shadows & PostProcess Shafts/Optics)
        f32 sunUvX = 0.5f, sunUvY = 0.2f, activeGodRays = 0.0f, sunOpticsWeight = 0.0f;
        bool sunInFront = false;
        const bool projectMoon = (sunDir.y < -0.02f) && (moonDir.y > 0.01f);
        const Vec3 celestialDir = projectMoon ? moonDir : sunDir;
        const Vec3 celestialColor = projectMoon ? Vec3{ 0.62f, 0.78f, 1.00f } : env.sunColor;
        {
            const f32 sunAlign = Vec3::dot(camera.forward, celestialDir);
            const f32 skyFade  = projectMoon
                ? std::clamp((moonDir.y + 0.02f) * 5.0f, 0.0f, 1.0f)
                : std::clamp((sunDir.y + 0.04f) * 6.0f, 0.0f, 1.0f);
            if (sunAlign > 0.05f)
            {
                const Vec3 sunWorld = camera.position + celestialDir * 400.0f;
                const Vec4 sunClip  = unjitteredViewProj.transformVec4({ sunWorld.x, sunWorld.y, sunWorld.z, 1.0f });
                if (sunClip.w > 0.001f)
                {
                    sunInFront = true;
                    sunUvX = (sunClip.x / sunClip.w) * 0.5f + 0.5f;
                    sunUvY = -(sunClip.y / sunClip.w) * 0.5f + 0.5f;
                    const f32 alignFade = std::clamp((sunAlign - 0.05f) * 2.2f, 0.0f, 1.0f);
                    sunOpticsWeight = alignFade * skyFade * (projectMoon ? 0.45f : 1.0f);
                    if (m_settings.godRaysEnabled && m_settings.godRayIntensity > 0.001f)
                        activeGodRays = m_settings.godRayIntensity * alignFade * skyFade * (projectMoon ? 0.56f : 1.0f);
                }
            }
        }

        // =====================================================================
        // PASS 4.5: 3D Frustum-Clustered Light Grid Culling (16x9x24 clusters, up to 1,024 lights)
        // =====================================================================
        const bool runClustered = m_settings.clusteredLightingEnabled && (m_clusterCullPso != nullptr);
        if (runClustered && !clusteredRanAsync)
        {
            m_cmdCtx.beginGpuPass("ClusteredLightCull");
            m_cmdCtx.transition(m_clusterGridBuf.Get(),    m_clusterGridState,    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_clusterIndicesBuf.Get(), m_clusterIndicesState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            ClusterCullCBData ccb{};
            ccb.view    = camera.view;
            ccb.invProj = camera.proj.inverse();
            ccb.zParams = Vec4(0.1f, 220.0f, static_cast<f32>(lightCount), 0.0f);
            ccb.dims[0] = 16u; ccb.dims[1] = 9u; ccb.dims[2] = 24u; ccb.dims[3] = 64u;
            const auto clAlloc = m_uploadRing.allocateConstant(frameSlot, ccb);

            cmd->SetComputeRootSignature(m_clusterCullRS.Get());
            cmd->SetPipelineState(m_clusterCullPso.Get());
            cmd->SetComputeRootConstantBufferView(0, clAlloc.gpuAddress);
            cmd->SetComputeRootShaderResourceView(1, lightsAlloc.gpuAddress);
            cmd->SetComputeRootUnorderedAccessView(2, m_clusterGridBuf->GetGPUVirtualAddress());
            cmd->SetComputeRootUnorderedAccessView(3, m_clusterIndicesBuf->GetGPUVirtualAddress());
            cmd->Dispatch(16u / 4u, (9u + 3u) / 4u, 24u / 4u);

            m_cmdCtx.transition(m_clusterGridBuf.Get(),    m_clusterGridState,    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_clusterIndicesBuf.Get(), m_clusterIndicesState, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();
        }
        else if (!clusteredRanAsync)
        {
            m_cmdCtx.transition(m_clusterGridBuf.Get(),    m_clusterGridState,    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_clusterIndicesBuf.Get(), m_clusterIndicesState, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
        }

        // =====================================================================
        // PASS 4.6: Hardware VRS Tier 2 Shading Rate Classifier (CSVrsGenerate)
        // =====================================================================
        bool useVrs = false;
        if (m_settings.vrsEnabled && m_device.adapterInfo().supportsVrsTier2 &&
            m_vrsImage.isValid() && m_vrsGenPso && m_vrsGenRS && m_cmdCtx.cmdList6())
        {
            m_cmdCtx.beginGpuPass("VrsGenerate");
            m_cmdCtx.transition(m_opaqueSceneCopy.native(), m_opaqueSceneCopy.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_gbufVelocity.native(), m_gbufVelocity.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_mainDepth.native(), m_mainDepth.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_vrsImage.native(), m_vrsImage.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            const Extent2u vrsExt = m_vrsImage.extent();
            const u32      tileSz = (std::max)(m_device.adapterInfo().vrsTileSize, 4u);
            VrsCBData vcb{};
            vcb.screenW           = vpExt.width;
            vcb.screenH           = vpExt.height;
            vcb.tileSize          = tileSz;
            vcb.tilesX            = vrsExt.width;
            vcb.varianceThreshold = m_settings.vrsVarianceThreshold;
            vcb.motionThresholdPx = 1.5f;
            vcb.hasPrevHdr        = m_taaHistoryValid ? 1.0f : 0.0f;
            vcb.tilesY            = static_cast<f32>(vrsExt.height);
            const auto vrsAlloc   = m_uploadRing.allocateConstant(frameSlot, vcb);

            cmd->SetComputeRootSignature(m_vrsGenRS.Get());
            cmd->SetPipelineState(m_vrsGenPso.Get());
            cmd->SetComputeRootConstantBufferView(0, vrsAlloc.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, m_opaqueSceneCopy.srv().gpu);
            cmd->SetComputeRootDescriptorTable(2, m_gbufVelocity.srv().gpu);
            cmd->SetComputeRootDescriptorTable(3, m_mainDepth.srv().gpu);
            cmd->SetComputeRootDescriptorTable(4, m_vrsImage.uav().gpu);
            cmd->Dispatch((vrsExt.width + 7u) / 8u, (vrsExt.height + 7u) / 8u, 1u);

            m_cmdCtx.transition(m_vrsImage.native(), m_vrsImage.state(), D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();
            useVrs = true;
        }

        // =====================================================================
        // PASS 5: Fullscreen Deferred PBR Lighting (1024 Clustered Lights + CSM + DDGI + Froxel + DXR 1.1)
        // =====================================================================
        m_cmdCtx.beginGpuPass("DeferredLighting");
        m_cmdCtx.transition(m_hdrColor.native(), m_hdrColor.state(), D3D12_RESOURCE_STATE_RENDER_TARGET);
        if (m_terrainHeightMap.native())
            m_cmdCtx.transition(m_terrainHeightMap.native(), m_terrainHeightMap.state(),
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        m_cmdCtx.flushBarriers();

        const f32 clearHdr[4] = { 0.05f, 0.06f, 0.08f, 500.0f };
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
                                       sunInFront ? m_settings.contactShadowStrength : 0.0f,
                                       m_settings.ssaoEnabled ? m_settings.ssaoIntensity : 0.0f);
        defCb.sunScreenAndDebug = Vec4(sunUvX, sunUvY, static_cast<f32>(static_cast<u32>(m_settings.debugViewMode)), env.weatherWetness);
        defCb.interiorGiParams  = Vec4(m_settings.interiorSkyOcclusion,
                                       m_settings.localShadowsEnabled ? m_settings.localShadowStrength : 0.0f,
                                       m_settings.localBounceStrength,
                                       static_cast<f32>(localTileCount));
        defCb.cloudShadowParams = Vec4(camera.position.x, camera.position.z, 1.0f / 240.0f,
                                       m_settings.volumetricCloudsEnabled ? env.cloudShadowStrength : 0.0f);
        defCb.aerialParams      = Vec4(m_settings.aerialPerspectiveStrength * env.aerialPerspectiveStrength,
                                       env.fogStart, env.fogDensity, m_settings.physicalAtmosphereEnabled ? 1.0f : 0.0f);
        const auto defCbAlloc   = m_uploadRing.allocateConstant(frameSlot, defCb);

        if (m_vsmPass.resourcesReady())
        {
            m_cmdCtx.transition(m_vsmPass.atlas().native(), m_vsmPass.atlas().state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
        }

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
        cmd->SetGraphicsRootDescriptorTable(16, m_cloudShadowMap.srv().gpu);

        // Acheron 26.0 — bind 4-clipmap virtual shadow map atlas + page table unconditionally (D3D12 GBV safe)
        {
            const auto vsmAlloc = m_uploadRing.allocateConstant(frameSlot, vsmCb);
            if (m_vsmPass.resourcesReady())
            {
                cmd->SetGraphicsRootDescriptorTable(17, m_vsmPass.atlasSrv().gpu);
                cmd->SetGraphicsRootShaderResourceView(18, vsmPageTableGpuAddr);
            }
            else
            {
                cmd->SetGraphicsRootDescriptorTable(17, m_shadowMap.srv().gpu);
                cmd->SetGraphicsRootShaderResourceView(18, localTilesAlloc.gpuAddress);
            }
            cmd->SetGraphicsRootConstantBufferView(19, vsmAlloc.gpuAddress);
        }
        cmd->SetGraphicsRootDescriptorTable(20, m_atmoSkyViewLut.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(21, m_rtBounceB.srv().gpu);
        {
            ClusterDdgiCBData cdCb{};
            cdCb.clusterDimsAndEnable  = Vec4(16.0f, 9.0f, 24.0f, runClustered ? 1.0f : 0.0f);
            cdCb.clusterZRange         = Vec4(0.1f, 220.0f,
                                              (runFroxelFog && m_settings.volumetricFogEnabled) ? 1.0f : 0.0f,
                                              runDdgi ? m_settings.ddgiStrength : 0.0f);
            cdCb.ddgiOriginAndSpacingX = Vec4(m_ddgiGridOrigin, kDdgiStepXZ);
            cdCb.ddgiDimsAndSpacingY   = Vec4(12.0f, 6.0f, 12.0f, kDdgiStepY);
            cdCb.ssgiParams            = Vec4((m_settings.ssaoEnabled && m_settings.ssgiEnabled) ? m_settings.ssgiStrength : 0.0f,
                                              m_settings.underwaterCausticsEnabled ? 1.0f : 0.0f,
                                              (m_settings.ssaoEnabled && m_settings.bentNormalsEnabled) ? 1.0f : 0.0f,
                                              (m_settings.physicalAtmosphereEnabled && m_settings.aerialPerspectiveLutEnabled && m_atmoAerialLut.isValid()) ? 1.0f : 0.0f);
            cdCb.ddgiScrollOffset[0]   = m_ddgiScrollX;
            cdCb.ddgiScrollOffset[1]   = m_ddgiScrollY;
            cdCb.ddgiScrollOffset[2]   = m_ddgiScrollZ;
            cdCb.ddgiScrollOffset[3]   = 0;
            cdCb.terrainShadowBounds   = m_settings.distantHorizonShadowsEnabled ? m_terrainHeightBounds : Vec4(0.0f);
            cdCb.ddgiFarOriginAndSpacingX = Vec4(m_ddgiFarGridOrigin, kDdgiFarStepXZ);
            cdCb.ddgiFarDimsAndSpacingY   = Vec4(12.0f, 6.0f, 12.0f, kDdgiFarStepY);
            cdCb.ddgiFarScrollOffset[0]   = m_ddgiFarScrollX;
            cdCb.ddgiFarScrollOffset[1]   = m_ddgiFarScrollY;
            cdCb.ddgiFarScrollOffset[2]   = m_ddgiFarScrollZ;
            cdCb.ddgiFarScrollOffset[3]   = ddgiFarEnabledThisFrame ? 1 : 0;
            cdCb.reflProbeCountAndFlags   = Vec4(static_cast<f32>(m_activeReflProbeCount),
                                                 (m_activeReflProbeCount > 0) ? 1.0f : 0.0f, 0.0f, 0.0f);
            for (u32 pi = 0; pi < 4u; ++pi)
            {
                if (pi < static_cast<u32>(activeReflProbes.size()) && pi < m_activeReflProbeCount)
                {
                    cdCb.reflProbePosRadius[pi]  = Vec4(activeReflProbes[pi].pos, activeReflProbes[pi].intensity);
                    cdCb.reflProbeBoxExtents[pi] = Vec4(activeReflProbes[pi].extents, activeReflProbes[pi].blendDist);
                }
                else
                {
                    cdCb.reflProbePosRadius[pi]  = Vec4(0.0f);
                    cdCb.reflProbeBoxExtents[pi] = Vec4(1.0f, 1.0f, 1.0f, 0.25f);
                }
            }
            const auto cdAlloc = m_uploadRing.allocateConstant(frameSlot, cdCb);

            cmd->SetGraphicsRootDescriptorTable(22, m_froxelIntegrated.srv().gpu);
            cmd->SetGraphicsRootShaderResourceView(23, m_clusterGridBuf->GetGPUVirtualAddress());
            cmd->SetGraphicsRootShaderResourceView(24, m_clusterIndicesBuf->GetGPUVirtualAddress());
            cmd->SetGraphicsRootDescriptorTable(25, m_ddgiIrradiance[ddgiReadIdx].srv().gpu);
            cmd->SetGraphicsRootDescriptorTable(26, m_ddgiDepth[ddgiReadIdx].srv().gpu);
            cmd->SetGraphicsRootConstantBufferView(27, cdAlloc.gpuAddress);
            cmd->SetGraphicsRootDescriptorTable(28, m_ssgiRaw.srv().gpu);
            cmd->SetGraphicsRootDescriptorTable(29, m_terrainHeightMap.srv().gpu);
            if (m_atmoAerialLut.isValid())
                cmd->SetGraphicsRootDescriptorTable(30, m_atmoAerialLut.srv().gpu);
            cmd->SetGraphicsRootShaderResourceView(31, m_ddgiProbeOffsetsBuf->GetGPUVirtualAddress());
            cmd->SetGraphicsRootDescriptorTable(32, m_ddgiFarIrradiance[ddgiFarReadIdx].srv().gpu);
            cmd->SetGraphicsRootDescriptorTable(33, m_ddgiFarDepth[ddgiFarReadIdx].srv().gpu);
            cmd->SetGraphicsRootShaderResourceView(34, m_ddgiFarProbeOffsetsBuf->GetGPUVirtualAddress());
            cmd->SetGraphicsRootDescriptorTable(35, m_localReflProbeAtlas.srv().gpu);
        }
        if (useVrs)
        {
            if (auto* cmd6 = m_cmdCtx.cmdList6())
            {
                static constexpr D3D12_SHADING_RATE_COMBINER kCombiners[D3D12_RS_SET_SHADING_RATE_COMBINER_COUNT] = {
                    D3D12_SHADING_RATE_COMBINER_PASSTHROUGH,
                    D3D12_SHADING_RATE_COMBINER_OVERRIDE
                };
                cmd6->RSSetShadingRateImage(m_vrsImage.native());
                cmd6->RSSetShadingRate(D3D12_SHADING_RATE_1X1, kCombiners);
            }
        }
        cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        cmd->DrawInstanced(3, 1, 0, 0);
        if (useVrs)
        {
            if (auto* cmd6 = m_cmdCtx.cmdList6())
            {
                cmd6->RSSetShadingRate(D3D12_SHADING_RATE_1X1, nullptr);
                cmd6->RSSetShadingRateImage(nullptr);
            }
        }
        m_cmdCtx.endGpuPass();

        // =====================================================================
        // PASS 5.2: Screen-Space Reflections (SSR) — Works with or without DXR
        // =====================================================================
        if (m_settings.ssrEnabled && m_ssrPso && m_ssrRS)
        {
            m_cmdCtx.beginGpuPass("ScreenSpaceReflections");
            m_cmdCtx.transition(m_ssrTex.native(), m_ssrTex.state(), D3D12_RESOURCE_STATE_RENDER_TARGET);
            m_cmdCtx.transition(m_gbufNormalRough.native(), m_gbufNormalRough.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_mainDepth.native(), m_mainDepth.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_hdrColor.native(), m_hdrColor.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_rtReflB.native(), m_rtReflB.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            const auto& prevTaaRef = (m_taaWriteIdx == 0u) ? m_taaHistoryB : m_taaHistoryA;
            auto& prevTaa = const_cast<rhi::GpuTexture&>(prevTaaRef);
            m_cmdCtx.transition(prevTaa.native(), prevTaa.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_hizMips[1].native(), m_hizMips[1].state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_hizMips[2].native(), m_hizMips[2].state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();

            const D3D12_CPU_DESCRIPTOR_HANDLE ssrRtv = m_ssrTex.rtv().cpu;
            cmd->OMSetRenderTargets(1, &ssrRtv, FALSE, nullptr);
            const f32 ssrClear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
            cmd->ClearRenderTargetView(ssrRtv, ssrClear, 0, nullptr);
            cmd->RSSetViewports(1, &vp);
            cmd->RSSetScissorRects(1, &scissor);
            cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

            cmd->SetGraphicsRootSignature(m_ssrRS.Get());
            cmd->SetPipelineState(m_ssrPso.Get());

            SsrPassCB ssrCb{};
            ssrCb.gViewProj         = viewProj;
            ssrCb.gInvViewProj      = viewProj.inverse();
            ssrCb.gPrevViewProj     = m_taaHistoryValid ? m_prevUnjitteredViewProj : unjitteredViewProj;
            ssrCb.gCameraPosAndTime = Vec4(camera.position, elapsedTime);
            ssrCb.gScreenAndFade    = Vec4(1.0f / static_cast<f32>(vpExt.width), 1.0f / static_cast<f32>(vpExt.height),
                                           m_settings.ssrMaxTraceDist, m_settings.ssrRoughnessMax);
            ssrCb.gRayStepAndMax    = Vec4(m_settings.ssrStepSize, 64.0f, 1.0f, 0.5f);
            ssrCb.gRoughnessParams  = Vec4(m_settings.ssrRoughnessMin, m_settings.ssrRoughnessMax, 2.0f, dxrActiveThisFrame ? 1.0f : 0.0f);
            const auto ssrCbAlloc = m_uploadRing.allocateConstant(frameSlot, ssrCb);
            cmd->SetGraphicsRootConstantBufferView(0, ssrCbAlloc.gpuAddress);

            cmd->SetGraphicsRootDescriptorTable(1, m_gbufNormalRough.srv().gpu);
            cmd->SetGraphicsRootDescriptorTable(2, m_mainDepth.srv().gpu);
            cmd->SetGraphicsRootDescriptorTable(3, m_hdrColor.srv().gpu);
            cmd->SetGraphicsRootDescriptorTable(4, m_rtReflB.srv().gpu);
            cmd->SetGraphicsRootDescriptorTable(5, prevTaa.srv().gpu);
            cmd->SetGraphicsRootDescriptorTable(6, m_hizMips[1].srv().gpu);
            cmd->SetGraphicsRootDescriptorTable(7, m_hizMips[2].srv().gpu);
            cmd->DrawInstanced(3, 1, 0, 0);

            m_cmdCtx.transition(m_ssrTex.native(), m_ssrTex.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();
        }
        else
        {
            m_cmdCtx.transition(m_ssrTex.native(), m_ssrTex.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
        }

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
        else if (!m_refractiveItems.empty() || !m_waterItems.empty())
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
                    hcb.headWorld          = headWorld;
                    hcb.simParams          = Vec4(1.0f / 60.0f, elapsedTime, env.windStrength * hs.windScale, m_hairSimInitialized ? 0.0f : 1.0f);
                    hcb.headSphere         = Vec4(headWorldPos + Vec3{ 0.0f, -0.02f, 0.0f }, 0.145f);
                    hcb.strandConfig       = Vec4(static_cast<f32>(strands), static_cast<f32>(segs), hs.strandLength, hs.damping);
                    hcb.windCenterAndScale = Vec4(m_snowTrailCenterXZ.x, m_snowTrailCenterXZ.y, 1.0f / 160.0f, hs.windScale);
                    const auto hAlloc = m_uploadRing.allocateConstant(frameSlot, hcb);

                    cmd->SetComputeRootSignature(m_hairSimRS.Get());
                    cmd->SetPipelineState(m_hairSimPso.Get());
                    cmd->SetComputeRootConstantBufferView(0, hAlloc.gpuAddress);
                    cmd->SetComputeRootUnorderedAccessView(1, m_hairParticleBuffer->GetGPUVirtualAddress());
                    cmd->SetComputeRootDescriptorTable(2, m_windFieldMap.srv().gpu);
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
        m_cmdCtx.transition(m_hdrColor.native(), m_hdrColor.state(), D3D12_RESOURCE_STATE_RENDER_TARGET);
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
                    cmd->SetGraphicsRootDescriptorTable(10, m_windFieldMap.srv().gpu);
                    if (m_vtPass.resourcesReady() && m_vtPass.feedbackBuffer())
                    {
                        cmd->SetGraphicsRootShaderResourceView(11, vtPageTableGpuAddr);
                        cmd->SetGraphicsRootDescriptorTable(12, m_vtPass.atlasSrv().gpu);
                        cmd->SetGraphicsRootDescriptorTable(13, m_vtPass.feedbackUav().gpu);
                        cmd->SetGraphicsRootConstantBufferView(14, vtOffAlloc.gpuAddress);
                    }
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

        // 6b. GPU-Driven Indirect Culled Interactive Meadow Grass (128K blades culled by frustum + distance + Hi-Z)
        if (env.enableGpuGrass && scene.landscape().active)
        {
            if (m_grassBufferDirty) rebuildGrassBladeBuffer(scene);
            if (m_grassBladeCount > 0 && m_grassBladeBuffer && m_grassCullPso && m_grassVisibleIdxBuf && m_grassIndirectArgsBuf)
            {
                const u32 bladeCap = (std::min)(m_grassBladeCount, 128000u);
                const D3D12_DRAW_ARGUMENTS resetArgs{ 15u, 0u, 0u, 0u };
                const auto argsResetAlloc = m_uploadRing.allocate(frameSlot, sizeof(resetArgs), 16);
                std::memcpy(argsResetAlloc.cpuPtr, &resetArgs, sizeof(resetArgs));

                m_cmdCtx.beginGpuPass("GPUInstancedGrass");
                m_cmdCtx.transition(m_grassIndirectArgsBuf.Get(), m_grassIndirectArgsState, D3D12_RESOURCE_STATE_COPY_DEST);
                m_cmdCtx.flushBarriers();
                cmd->CopyBufferRegion(m_grassIndirectArgsBuf.Get(), 0, m_uploadRing.native(), argsResetAlloc.offset, sizeof(resetArgs));

                m_cmdCtx.transition(m_grassIndirectArgsBuf.Get(), m_grassIndirectArgsState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                m_cmdCtx.transition(m_grassVisibleIdxBuf.Get(),   m_grassVisibleIdxState,   D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                for (u32 mip = 0; mip < 5; ++mip)
                {
                    m_cmdCtx.transition(m_hizMips[mip].native(), m_hizMips[mip].state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                }
                m_cmdCtx.flushBarriers();

                GrassCullCBData gcb{};
                for (u32 p = 0; p < 6; ++p)
                {
                    gcb.frustumPlanes[p] = Vec4(frustum.planes[p].normal, frustum.planes[p].d);
                }
                gcb.hizViewProj      = m_hizHistoryValid ? m_prevUnjitteredViewProj : unjitteredViewProj;
                gcb.camPosAndMaxDist = Vec4(camera.position, m_settings.grassIndirectCullEnabled ? 84.0f : 500.0f);
                gcb.hizMipDims       = Vec4(static_cast<f32>(m_hizMips[0].extent().width),
                                            static_cast<f32>(m_hizMips[0].extent().height),
                                            0.0025f, m_hizHistoryValid ? 1.0f : 0.0f);
                gcb.counts[0]        = bladeCap;
                gcb.counts[1]        = m_settings.grassIndirectCullEnabled ? 1u : 0u;
                gcb.counts[2]        = (m_settings.grassIndirectCullEnabled && m_settings.hizOcclusionEnabled) ? 1u : 0u;
                gcb.counts[3]        = 0u;
                const auto gcbAlloc = m_uploadRing.allocateConstant(frameSlot, gcb);

                cmd->SetComputeRootSignature(m_grassCullRS.Get());
                cmd->SetPipelineState(m_grassCullPso.Get());
                cmd->SetComputeRootConstantBufferView(0, gcbAlloc.gpuAddress);
                cmd->SetComputeRootShaderResourceView(1, m_grassBladeBuffer->GetGPUVirtualAddress());
                for (u32 mip = 0; mip < 5; ++mip)
                {
                    cmd->SetComputeRootDescriptorTable(2 + mip, m_hizMips[mip].srv().gpu);
                }
                cmd->SetComputeRootUnorderedAccessView(7, m_grassVisibleIdxBuf->GetGPUVirtualAddress());
                cmd->SetComputeRootUnorderedAccessView(8, m_grassIndirectArgsBuf->GetGPUVirtualAddress());
                cmd->Dispatch((bladeCap + 63u) / 64u, 1, 1);

                m_cmdCtx.transition(m_grassVisibleIdxBuf.Get(),   m_grassVisibleIdxState,   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.transition(m_grassIndirectArgsBuf.Get(), m_grassIndirectArgsState, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
                m_cmdCtx.flushBarriers();

                cmd->SetGraphicsRootSignature(m_grassRS.Get());
                cmd->SetPipelineState(m_grassPso.Get());
                cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                cmd->SetGraphicsRootConstantBufferView(0, frameCbAlloc.gpuAddress);
                cmd->SetGraphicsRootShaderResourceView(1, m_grassBladeBuffer->GetGPUVirtualAddress());
                cmd->SetGraphicsRootDescriptorTable(2, m_shadowMap.srv().gpu);
                cmd->SetGraphicsRootDescriptorTable(3, m_windFieldMap.srv().gpu);
                cmd->SetGraphicsRootDescriptorTable(4, m_cloudShadowMap.srv().gpu);
                cmd->SetGraphicsRootDescriptorTable(5, m_froxelIntegrated.srv().gpu);
                cmd->SetGraphicsRootShaderResourceView(6, m_grassVisibleIdxBuf->GetGPUVirtualAddress());
                cmd->SetGraphicsRootShaderResourceView(7, lightsAlloc.gpuAddress);
                cmd->ExecuteIndirect(m_drawInstancedSig.Get(), 1, m_grassIndirectArgsBuf.Get(), 0, nullptr, 0);
                ++mainDraws;
                totalTris += bladeCap * 5;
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
            cmd->SetGraphicsRootDescriptorTable(4, m_shadowMap.srv().gpu);
            const u32 hairVerts = activeHair.strandCount * (activeHair.segments - 1u) * 6u;
            cmd->DrawInstanced(hairVerts, 1, 0, 0);
            ++mainDraws;
            totalTris += hairVerts / 3u;
            m_cmdCtx.endGpuPass();
        }

        // 6c. Photorealistic Sky Atmosphere & Dimensional Volumetric Clouds Composite
        m_cmdCtx.beginGpuPass("SkyAndClouds");
        {
            SkyAtmoCBData satCb{
                Vec4(m_settings.physicalAtmosphereEnabled ? 1.0f : 0.0f,
                     m_settings.nightSkyEnabled ? 1.0f : 0.0f,
                     std::clamp(m_settings.auroraStrength, 0.0f, 1.0f),
                     env.sunIntensity),
                Vec4(sunDir, nightWeight),
                Vec4(moonDir, 0.86f)
            };
            const auto satAlloc = m_uploadRing.allocateConstant(frameSlot, satCb);
            cmd->SetGraphicsRootSignature(m_skyRS.Get());
            cmd->SetPipelineState(m_skyPso.Get());
            cmd->SetGraphicsRootConstantBufferView(0, frameCbAlloc.gpuAddress);
            cmd->SetGraphicsRootDescriptorTable(1, dstCloudTex.srv().gpu);
            cmd->SetGraphicsRootDescriptorTable(2, m_atmoSkyViewLut.srv().gpu);
            cmd->SetGraphicsRootDescriptorTable(3, m_atmoTransmittanceLut.srv().gpu);
            cmd->SetGraphicsRootConstantBufferView(4, satAlloc.gpuAddress);
        }
        cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        cmd->DrawInstanced(3, 1, 0, 0);
        m_cmdCtx.endGpuPass();

        // 6d. Spectral Trochoidal Ocean & Beer-Lambert Coastal Water Surface (with GPU Wave/Ripple Sim)
        if (!m_waterItems.empty())
        {
            rhi::GpuTexture& prevRipple = (m_waterRippleWriteIdx == 0u) ? m_waterRippleB : m_waterRippleA;
            rhi::GpuTexture& curRipple  = oceanSimRanAsync
                ? *oceanCurRippleAsync
                : ((m_waterRippleWriteIdx == 0u) ? m_waterRippleA : m_waterRippleB);

            if (!oceanSimRanAsync && m_settings.oceanShaderEnabled && m_oceanPso && m_oceanSimRS && m_oceanSpectrumPso && m_oceanRipplePso)
            {
                m_cmdCtx.beginGpuPass("OceanSim");
                m_cmdCtx.transition(m_oceanDispMap.native(),   m_oceanDispMap.state(),   D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                m_cmdCtx.transition(m_oceanNormalMap.native(), m_oceanNormalMap.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                m_cmdCtx.transition(prevRipple.native(),       prevRipple.state(),       D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.transition(curRipple.native(),        curRipple.state(),        D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                if (m_oceanFftTemp0.isValid())
                    m_cmdCtx.transition(m_oceanFftTemp0.native(), m_oceanFftTemp0.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                if (m_oceanFftTemp1.isValid())
                    m_cmdCtx.transition(m_oceanFftTemp1.native(), m_oceanFftTemp1.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                if (m_oceanDispScratch.isValid())
                    m_cmdCtx.transition(m_oceanDispScratch.native(), m_oceanDispScratch.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                m_cmdCtx.flushBarriers();

                Vec2 windDir = env.windDirectionXZ;
                const f32 windLen = std::sqrt(windDir.x * windDir.x + windDir.y * windDir.y);
                if (windLen > 1e-4f) { windDir.x /= windLen; windDir.y /= windLen; }
                else { windDir = Vec2(0.86f, 0.51f); }

                const Vec2 curCenter(camera.position.x, camera.position.z);
                Vec2 deltaUV(0.0f, 0.0f);
                if (m_waterRippleSeeded)
                {
                    deltaUV = Vec2(
                        (curCenter.x - m_prevWaterRippleCenter.x) / 48.0f,
                        (curCenter.y - m_prevWaterRippleCenter.y) / 48.0f);
                }

                const Vec3 actorPos = (playerWorldPos.y > -500.0f) ? playerWorldPos : camera.position;
                const Vec2 wakeXZ(actorPos.x, actorPos.z);
                f32 wakeStrength = 0.0f;
                if (m_waterRippleSeeded && actorPos.y <= env.waterLevel + 1.5f)
                {
                    const f32 moveSq = (wakeXZ - m_prevWaterRipplePlayerXZ).lengthSq();
                    if (moveSq > 0.0001f)
                        wakeStrength = std::clamp(std::sqrt(moveSq) / 0.14f, 0.18f, 1.0f);
                }

                OceanSimCBData oscb{};
                oscb.simTimeAndWind   = Vec4(elapsedTime, 1.5f + env.windStrength * 2.2f, env.oceanWaveChoppiness, env.oceanWaveAmplitude);
                oscb.windDirAndPatch  = Vec4(windDir.x, windDir.y, 64.0f, 48.0f);
                oscb.rippleCenterMove = Vec4(curCenter.x, curCenter.y, deltaUV.x, deltaUV.y);
                oscb.rippleImpulse    = Vec4(wakeXZ.x, wakeXZ.y, wakeStrength, m_waterRippleSeeded ? 0.0f : 1.0f);
                const auto oscbAlloc  = m_uploadRing.allocateConstant(frameSlot, oscb);

                cmd->SetComputeRootSignature(m_oceanSimRS.Get());
                cmd->SetComputeRootConstantBufferView(0, oscbAlloc.gpuAddress);
                cmd->SetComputeRootDescriptorTable(1, prevRipple.srv().gpu);
                cmd->SetComputeRootDescriptorTable(2, m_oceanDispMap.uav().gpu);
                cmd->SetComputeRootDescriptorTable(3, m_oceanNormalMap.uav().gpu);
                cmd->SetComputeRootDescriptorTable(4, curRipple.uav().gpu);
                cmd->SetComputeRootDescriptorTable(5, prevRipple.srv().gpu);
                cmd->SetComputeRootDescriptorTable(6, prevRipple.srv().gpu);
                cmd->SetComputeRootDescriptorTable(7, prevRipple.srv().gpu);
                if (m_oceanFftTemp0.isValid() && m_oceanFftTemp1.isValid())
                {
                    cmd->SetComputeRootDescriptorTable(8, m_oceanFftTemp0.uav().gpu);
                    cmd->SetComputeRootDescriptorTable(9, m_oceanFftTemp1.uav().gpu);
                }

                const bool runFft = m_settings.oceanFftEnabled && m_oceanFftHPso && m_oceanFftVPso && m_oceanFftNormalPso &&
                                    m_oceanFftTemp0.isValid() && m_oceanFftTemp1.isValid() && m_oceanDispScratch.isValid();
                if (runFft)
                {
                    cmd->SetPipelineState(m_oceanFftHPso.Get());
                    cmd->Dispatch(1u, 256u, 1u);

                    m_cmdCtx.transition(m_oceanFftTemp0.native(), m_oceanFftTemp0.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                    m_cmdCtx.transition(m_oceanFftTemp1.native(), m_oceanFftTemp1.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                    m_cmdCtx.flushBarriers();

                    cmd->SetPipelineState(m_oceanFftVPso.Get());
                    cmd->SetComputeRootDescriptorTable(2, m_oceanDispScratch.uav().gpu);
                    cmd->SetComputeRootDescriptorTable(5, m_oceanFftTemp0.srv().gpu);
                    cmd->SetComputeRootDescriptorTable(6, m_oceanFftTemp1.srv().gpu);
                    cmd->SetComputeRootDescriptorTable(8, m_oceanDispMap.uav().gpu);
                    cmd->SetComputeRootDescriptorTable(9, m_oceanNormalMap.uav().gpu);
                    cmd->Dispatch(256u, 1u, 1u);

                    m_cmdCtx.transition(m_oceanDispScratch.native(), m_oceanDispScratch.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                    m_cmdCtx.transition(m_oceanFftTemp0.native(),    m_oceanFftTemp0.state(),    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                    m_cmdCtx.transition(m_oceanFftTemp1.native(),    m_oceanFftTemp1.state(),    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                    m_cmdCtx.flushBarriers();

                    cmd->SetPipelineState(m_oceanFftNormalPso.Get());
                    cmd->SetComputeRootDescriptorTable(2, m_oceanDispMap.uav().gpu);
                    cmd->SetComputeRootDescriptorTable(5, prevRipple.srv().gpu);
                    cmd->SetComputeRootDescriptorTable(6, prevRipple.srv().gpu);
                    cmd->SetComputeRootDescriptorTable(7, m_oceanDispScratch.srv().gpu);
                    cmd->SetComputeRootDescriptorTable(8, m_oceanFftTemp0.uav().gpu);
                    cmd->SetComputeRootDescriptorTable(9, m_oceanFftTemp1.uav().gpu);
                    cmd->Dispatch(256u / 8u, 256u / 8u, 1u);
                }
                else
                {
                    cmd->SetPipelineState(m_oceanSpectrumPso.Get());
                    cmd->Dispatch(256u / 8u, 256u / 8u, 1u);
                }

                cmd->SetPipelineState(m_oceanRipplePso.Get());
                cmd->Dispatch(256u / 8u, 256u / 8u, 1u);

                m_cmdCtx.transition(m_oceanDispMap.native(), m_oceanDispMap.state(),
                    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.transition(m_oceanNormalMap.native(), m_oceanNormalMap.state(),
                    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.transition(curRipple.native(), curRipple.state(),
                    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.flushBarriers();
                m_cmdCtx.endGpuPass();

                m_prevWaterRippleCenter   = curCenter;
                m_prevWaterRipplePlayerXZ = wakeXZ;
                m_waterRippleSeeded       = true;
                m_waterRippleWriteIdx    ^= 1u;
            }
            else if (m_settings.oceanShaderEnabled && m_oceanPso)
            {
                m_cmdCtx.transition(m_oceanDispMap.native(), m_oceanDispMap.state(),
                    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.transition(m_oceanNormalMap.native(), m_oceanNormalMap.state(),
                    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.transition(curRipple.native(), curRipple.state(),
                    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.flushBarriers();
            }

            m_cmdCtx.beginGpuPass("WaterSurface");
            cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

            if (m_settings.oceanShaderEnabled && m_oceanPso)
            {
                OceanParamsCBData ocb{};
                ocb.waves       = Vec4(env.oceanWaveAmplitude, env.oceanWaveChoppiness, env.oceanFoamStrength, env.waterLevel);
                ocb.screenTime  = Vec4(1.0f / static_cast<f32>(vpExt.width), 1.0f / static_cast<f32>(vpExt.height),
                                       elapsedTime, m_settings.volumetricCloudsEnabled ? env.cloudShadowStrength : 0.0f);
                ocb.cloudCenter = Vec4(camera.position.x, camera.position.z, 1.0f / 240.0f, 0.0f);
                const auto oAlloc = m_uploadRing.allocateConstant(frameSlot, ocb);

                cmd->SetGraphicsRootSignature(m_oceanRS.Get());
                cmd->SetPipelineState(m_oceanPso.Get());
                cmd->SetGraphicsRootConstantBufferView(0, frameCbAlloc.gpuAddress);
                cmd->SetGraphicsRootConstantBufferView(2, oAlloc.gpuAddress);
                cmd->SetGraphicsRootDescriptorTable(3, m_opaqueSceneCopy.srv().gpu);
                cmd->SetGraphicsRootDescriptorTable(4, m_envMap.srv().gpu);
                cmd->SetGraphicsRootDescriptorTable(5, m_cloudShadowMap.srv().gpu);
                cmd->SetGraphicsRootShaderResourceView(6, lightsAlloc.gpuAddress);
                cmd->SetGraphicsRootDescriptorTable(7, m_atmoSkyViewLut.srv().gpu);
                cmd->SetGraphicsRootDescriptorTable(8, m_rtReflB.srv().gpu);
                cmd->SetGraphicsRootDescriptorTable(9, m_froxelIntegrated.srv().gpu);
                cmd->SetGraphicsRootDescriptorTable(10, m_oceanDispMap.srv().gpu);
                cmd->SetGraphicsRootDescriptorTable(11, m_oceanNormalMap.srv().gpu);
                cmd->SetGraphicsRootDescriptorTable(12, curRipple.srv().gpu);

                for (const auto& item : m_waterItems)
                {
                    const auto vbv = item.mesh->vertexBufferView();
                    const auto ibv = item.mesh->indexBufferView();
                    cmd->SetGraphicsRootConstantBufferView(1, item.objCbAddr);
                    cmd->IASetVertexBuffers(0, 1, &vbv);
                    cmd->IASetIndexBuffer(&ibv);
                    cmd->DrawIndexedInstanced(item.indexCount, 1, item.indexStart, 0, 0);
                    ++mainDraws;
                    totalTris += item.indexCount / 3;
                }
            }
            else
            {
                cmd->SetGraphicsRootSignature(m_pbrRS.Get());
                cmd->SetPipelineState(m_pbrWaterPso.Get());
                cmd->SetGraphicsRootConstantBufferView(0, frameCbAlloc.gpuAddress);
                cmd->SetGraphicsRootShaderResourceView(2, lightsAlloc.gpuAddress);
                cmd->SetGraphicsRootDescriptorTable(3, m_shadowMap.srv().gpu);
                cmd->SetGraphicsRootDescriptorTable(4, m_device.srvHeap().handleAt(0).gpu);
                cmd->SetGraphicsRootDescriptorTable(6, m_brdfLut.srv().gpu);
                cmd->SetGraphicsRootDescriptorTable(7, m_envMap.srv().gpu);
                cmd->SetGraphicsRootDescriptorTable(8, m_snowTrailMap.srv().gpu);
                cmd->SetGraphicsRootShaderResourceView(9, instancesGpuAddr);
                cmd->SetGraphicsRootDescriptorTable(10, m_windFieldMap.srv().gpu);
                if (m_vtPass.resourcesReady() && m_vtPass.feedbackBuffer())
                {
                    cmd->SetGraphicsRootShaderResourceView(11, vtPageTableGpuAddr);
                    cmd->SetGraphicsRootDescriptorTable(12, m_vtPass.atlasSrv().gpu);
                    cmd->SetGraphicsRootDescriptorTable(13, m_vtPass.feedbackUav().gpu);
                    cmd->SetGraphicsRootConstantBufferView(14, vtOffAlloc.gpuAddress);
                }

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

        // 6f. Acheron 22.0 — GPU Compute Particle Sim (Curl Turbulence, Wind Advection & Depth Collisions) + Weighted Blended OIT
        u32 gpuSimCount = 0u;
        bool oitActiveThisFrame = false;
        if (m_settings.gpuParticlesEnabled && m_particleSimPso && m_particleSimRS &&
            m_gpuSimParticlesBuf && m_gpuSimInstancesBuf)
        {
            gpuSimCount = (std::min)(m_settings.gpuParticleCount, 4096u);
            if (gpuSimCount > 0u)
            {
                m_cmdCtx.beginGpuPass("GpuParticleSim");
                m_cmdCtx.transition(m_mainDepth.native(), m_mainDepth.state(),
                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.transition(m_windFieldMap.native(), m_windFieldMap.state(),
                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.transition(m_gpuSimParticlesBuf.Get(), m_gpuSimParticlesState,
                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                m_cmdCtx.transition(m_gpuSimInstancesBuf.Get(), m_gpuSimInstancesState,
                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                m_cmdCtx.flushBarriers();

                const bool isSnowy = (env.snowCoverage > 0.25f);
                const Vec3 simTint = isSnowy ? Vec3(0.86f, 0.92f, 1.00f) : Vec3(1.00f, 0.78f, 0.42f);
                const f32  simGrav = isSnowy ? -0.45f : 0.16f;
                const f32  simTurb = isSnowy ? 0.85f  : 0.55f;

                ParticleSimCBData pscb{};
                pscb.viewProj           = viewProj;
                pscb.invViewProj        = frameCB.invViewProj;
                pscb.camPosAndDt        = Vec4(camera.position, 1.0f / 60.0f);
                pscb.timeAndWind        = Vec4(elapsedTime, env.windStrength, m_gpuParticlesSeeded ? 0.0f : 1.0f, static_cast<f32>(gpuSimCount));
                pscb.windCenterAndScale = Vec4(m_snowTrailCenterXZ.x, m_snowTrailCenterXZ.y, 1.0f / 160.0f, simTurb);
                pscb.spawnOriginAndRad  = Vec4(camera.position + camera.forward * 10.0f, 22.0f);
                pscb.baseColorAndMode   = Vec4(simTint, simGrav);
                pscb.screenSizeAndDepth = Vec4(
                    1.0f / static_cast<f32>((std::max)(vpExt.width, 1u)),
                    1.0f / static_cast<f32>((std::max)(vpExt.height, 1u)),
                    0.42f, 1.0f);
                const auto simCbAlloc = m_uploadRing.allocateConstant(frameSlot, pscb);

                cmd->SetComputeRootSignature(m_particleSimRS.Get());
                cmd->SetPipelineState(m_particleSimPso.Get());
                cmd->SetComputeRootConstantBufferView(0, simCbAlloc.gpuAddress);
                cmd->SetComputeRootDescriptorTable(1, m_mainDepth.srv().gpu);
                cmd->SetComputeRootDescriptorTable(2, m_windFieldMap.srv().gpu);
                cmd->SetComputeRootUnorderedAccessView(3, m_gpuSimParticlesBuf->GetGPUVirtualAddress());
                cmd->SetComputeRootUnorderedAccessView(4, m_gpuSimInstancesBuf->GetGPUVirtualAddress());
                cmd->Dispatch((gpuSimCount + 63u) / 64u, 1u, 1u);

                m_cmdCtx.transition(m_mainDepth.native(), m_mainDepth.state(), D3D12_RESOURCE_STATE_DEPTH_WRITE);
                m_cmdCtx.transition(m_gpuSimInstancesBuf.Get(), m_gpuSimInstancesState,
                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.flushBarriers();
                m_gpuParticlesSeeded = true;
                m_cmdCtx.endGpuPass();
            }
        }

        m_addParticles.clear();
        m_alphaParticles.clear();
        EmberVFXSystem::gatherGpuInstances(scene, m_addParticles, m_alphaParticles);
        const u32 totalParticles = static_cast<u32>(m_addParticles.size() + m_alphaParticles.size()) + gpuSimCount;
        if (totalParticles > 0u)
        {
            m_cmdCtx.beginGpuPass("EmberVFX");
            m_cmdCtx.transition(m_opaqueSceneCopy.native(), m_opaqueSceneCopy.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_froxelIntegrated.native(), m_froxelIntegrated.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();

            const Vec3 camRight = Vec3{ camera.view.m._11, camera.view.m._21, camera.view.m._31 }.normalized();
            const Vec3 camUp    = Vec3{ camera.view.m._12, camera.view.m._22, camera.view.m._32 }.normalized();
            const f32  softFade = m_settings.softParticlesEnabled ? m_settings.softParticleFadeDist : 0.0f;
            const auto ptCb = m_uploadRing.allocateConstant(frameSlot, ParticleCBData{
                viewProj,
                Vec4(camRight, 1.0f / static_cast<f32>((std::max)(vpExt.width, 1u))),
                Vec4(camUp,    1.0f / static_cast<f32>((std::max)(vpExt.height, 1u))),
                Vec4(camera.forward, softFade),
                Vec4(camera.position, 140.0f),
                Vec4(sunDir, env.sunIntensity),
                Vec4(env.sunColor, elapsedTime),
                Vec4(env.skyHorizon, (runFroxelFog && m_settings.volumetricFogEnabled) ? 1.0f : 0.0f)
            });

            auto bindParticlePassState = [&]() {
                cmd->SetGraphicsRootSignature(m_particleRS.Get());
                cmd->SetGraphicsRootConstantBufferView(0, ptCb.gpuAddress);
                cmd->SetGraphicsRootDescriptorTable(2, m_opaqueSceneCopy.srv().gpu);
                cmd->SetGraphicsRootDescriptorTable(3, m_froxelIntegrated.srv().gpu);
                cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            };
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

            const bool hasAlphaOrSim = !m_alphaParticles.empty() || (gpuSimCount > 0u);
            const bool useOit = m_settings.oitEnabled && hasAlphaOrSim &&
                                m_oitAccum.isValid() && m_oitReveal.isValid() &&
                                m_particleOitPso && m_oitCompositePso;
            if (useOit)
            {
                m_cmdCtx.transition(m_oitAccum.native(),  m_oitAccum.state(),  D3D12_RESOURCE_STATE_RENDER_TARGET);
                m_cmdCtx.transition(m_oitReveal.native(), m_oitReveal.state(), D3D12_RESOURCE_STATE_RENDER_TARGET);
                m_cmdCtx.flushBarriers();

                const D3D12_CPU_DESCRIPTOR_HANDLE oitRtvs[2] = { m_oitAccum.rtv().cpu, m_oitReveal.rtv().cpu };
                const f32 clrAccum[4]  = { 0.0f, 0.0f, 0.0f, 0.0f };
                const f32 clrReveal[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
                cmd->ClearRenderTargetView(oitRtvs[0], clrAccum,  0, nullptr);
                cmd->ClearRenderTargetView(oitRtvs[1], clrReveal, 0, nullptr);
                cmd->OMSetRenderTargets(2, oitRtvs, FALSE, &mainDsv);
                cmd->RSSetViewports(1, &vp);
                cmd->RSSetScissorRects(1, &scissor);

                bindParticlePassState();
                drawBatch(m_alphaParticles, m_particleOitPso.Get());
                if (gpuSimCount > 0u && m_gpuSimInstancesBuf)
                {
                    cmd->SetPipelineState(m_particleOitPso.Get());
                    cmd->SetGraphicsRootShaderResourceView(1, m_gpuSimInstancesBuf->GetGPUVirtualAddress());
                    cmd->DrawInstanced(6, static_cast<UINT>(gpuSimCount), 0, 0);
                    ++mainDraws;
                }

                m_cmdCtx.transition(m_oitAccum.native(),  m_oitAccum.state(),  D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.transition(m_oitReveal.native(), m_oitReveal.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.flushBarriers();

                cmd->OMSetRenderTargets(1, &hdrRtv, FALSE, nullptr);
                cmd->SetGraphicsRootSignature(m_oitCompositeRS.Get());
                cmd->SetPipelineState(m_oitCompositePso.Get());
                cmd->SetGraphicsRootDescriptorTable(0, m_oitAccum.srv().gpu);
                cmd->SetGraphicsRootDescriptorTable(1, m_oitReveal.srv().gpu);
                cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                cmd->DrawInstanced(3, 1, 0, 0);
                ++mainDraws;

                cmd->OMSetRenderTargets(1, &hdrRtv, FALSE, &mainDsv);
                oitActiveThisFrame = true;
            }
            else if (hasAlphaOrSim)
            {
                cmd->OMSetRenderTargets(1, &hdrRtv, FALSE, &mainDsv);
                bindParticlePassState();
                drawBatch(m_alphaParticles, m_particleAlphaPso.Get());
                if (gpuSimCount > 0u && m_gpuSimInstancesBuf)
                {
                    cmd->SetPipelineState(m_particleAlphaPso.Get());
                    cmd->SetGraphicsRootShaderResourceView(1, m_gpuSimInstancesBuf->GetGPUVirtualAddress());
                    cmd->DrawInstanced(6, static_cast<UINT>(gpuSimCount), 0, 0);
                    ++mainDraws;
                }
            }

            if (!m_addParticles.empty())
            {
                cmd->OMSetRenderTargets(1, &hdrRtv, FALSE, &mainDsv);
                bindParticlePassState();
                drawBatch(m_addParticles, m_particleAdditivePso.Get());
            }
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
        // PASS 8.5A: Physically-Based Circular Bokeh Depth of Field (at internal RenderScale)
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
            dofCb.opticsParams    = Vec4(std::clamp(m_settings.bokehAnamorphic, 1.0f, 2.5f), 0.35f, 0.0f, 0.0f);
            const auto dofAlloc = m_uploadRing.allocateConstant(frameSlot, dofCb);

            cmd->SetComputeRootSignature(m_bokehDofRS.Get());
            cmd->SetPipelineState(m_bokehDofPso.Get());
            cmd->SetComputeRootConstantBufferView(0, dofAlloc.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, m_hdrColor.srv().gpu);
            cmd->SetComputeRootDescriptorTable(2, m_mainDepth.srv().gpu);
            cmd->SetComputeRootDescriptorTable(3, m_sssScratch.uav().gpu);
            cmd->Dispatch((vpExt.width + 7) / 8, (vpExt.height + 7) / 8, 1);

            m_cmdCtx.transition(m_sssScratch.native(), m_sssScratch.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();
        }
        rhi::GpuTexture& hdrForTsr = runBokeh ? m_sssScratch : m_hdrColor;

        // =====================================================================
        // PASS 8.5B: Display-Resolution Temporal Super-Resolution (TSR)
        // =====================================================================
        rhi::GpuTexture& prevTaa = (m_taaWriteIdx == 0u) ? m_taaHistoryB : m_taaHistoryA;
        rhi::GpuTexture& curTaa  = (m_taaWriteIdx == 0u) ? m_taaHistoryA : m_taaHistoryB;
        const Extent2u tsrOutExt = curTaa.extent();
        const bool runTileMotionBlur = m_settings.tileMotionBlurEnabled &&
                                       m_settings.motionBlurStrength > 0.005f &&
                                       m_settings.debugViewMode == DebugViewMode::Lit &&
                                       m_motionBlurRS && m_motionTileMaxPso && m_motionNeighborMaxPso && m_motionBlurGatherPso &&
                                       m_motionTileMax.isValid() && m_motionNeighborMax.isValid() && m_motionBlurOut.isValid();
        {
            m_cmdCtx.beginGpuPass("AcheronTSR");
            m_cmdCtx.transition(prevTaa.native(), prevTaa.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(curTaa.native(),  curTaa.state(),  D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            TaaCBData tcb{};
            tcb.invViewProj      = unjitteredViewProj.inverse();
            tcb.prevViewProj     = m_taaHistoryValid ? m_prevUnjitteredViewProj : unjitteredViewProj;
            tcb.screenSizeAndInv = Vec4(static_cast<f32>(tsrOutExt.width), static_cast<f32>(tsrOutExt.height),
                                        1.0f / static_cast<f32>(tsrOutExt.width), 1.0f / static_cast<f32>(tsrOutExt.height));
            tcb.taaParams        = Vec4(0.10f,
                                        m_taaHistoryValid ? 0.0f : 1.0f,
                                        runTileMotionBlur ? 0.0f : m_settings.motionBlurStrength,
                                        m_settings.taaEnabled ? 1.0f : 0.0f);
            tcb.inputSizeAndInv  = Vec4(static_cast<f32>(vpExt.width), static_cast<f32>(vpExt.height),
                                        1.0f / static_cast<f32>(vpExt.width), 1.0f / static_cast<f32>(vpExt.height));
            tcb.jitterAndTsr     = Vec4(jitterPxX, jitterPxY,
                                        m_settings.tsrUpscaleEnabled ? 1.0f : 0.0f,
                                        m_settings.tsrSharpness);
            const auto tAlloc = m_uploadRing.allocateConstant(frameSlot, tcb);

            cmd->SetComputeRootSignature(m_taaRS.Get());
            cmd->SetPipelineState(m_taaPso.Get());
            cmd->SetComputeRootConstantBufferView(0, tAlloc.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, hdrForTsr.srv().gpu);
            cmd->SetComputeRootDescriptorTable(2, prevTaa.srv().gpu);
            cmd->SetComputeRootDescriptorTable(3, m_mainDepth.srv().gpu);
            cmd->SetComputeRootDescriptorTable(4, m_gbufVelocity.srv().gpu);
            cmd->SetComputeRootDescriptorTable(5, curTaa.uav().gpu);
            cmd->Dispatch((tsrOutExt.width + 7) / 8, (tsrOutExt.height + 7) / 8, 1);

            m_cmdCtx.transition(curTaa.native(), curTaa.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();

            m_prevUnjitteredViewProj = unjitteredViewProj;
            m_prevCameraPos        = camera.position;
            m_prevCameraForward    = camera.forward;
            m_hasPrevCamera        = true;
            m_taaHistoryValid      = true;
            m_taaWriteIdx ^= 1u;
        }

        // =====================================================================
        // PASS 8.6: Tile-Based Per-Object + Camera Motion Blur (TileMax -> NeighborMax -> Gather)
        // =====================================================================
        if (runTileMotionBlur)
        {
            const Extent2u mbTileExt = m_motionTileMax.extent();
            m_cmdCtx.beginGpuPass("TileMotionBlur");
            m_cmdCtx.transition(m_gbufVelocity.native(),      m_gbufVelocity.state(),      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_motionTileMax.native(),     m_motionTileMax.state(),     D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.transition(m_motionNeighborMax.native(), m_motionNeighborMax.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_motionBlurOut.native(),     m_motionBlurOut.state(),     D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            MotionBlurCBData mbcb{};
            mbcb.screenAndInv      = Vec4(static_cast<f32>(tsrOutExt.width), static_cast<f32>(tsrOutExt.height),
                                          1.0f / static_cast<f32>(tsrOutExt.width), 1.0f / static_cast<f32>(tsrOutExt.height));
            mbcb.tileDimsAndParams = Vec4(static_cast<f32>(mbTileExt.width), static_cast<f32>(mbTileExt.height),
                                          m_settings.motionBlurStrength, (std::max)(4.0f, m_settings.motionBlurMaxRadiusPx));
            mbcb.depthAndFrame     = Vec4(camera.proj.m._33, camera.proj.m._43, static_cast<f32>(m_frameIndex), 1.0f);
            const auto mbAlloc = m_uploadRing.allocateConstant(frameSlot, mbcb);

            cmd->SetComputeRootSignature(m_motionBlurRS.Get());
            cmd->SetComputeRootConstantBufferView(0, mbAlloc.gpuAddress);
            cmd->SetComputeRootDescriptorTable(1, curTaa.srv().gpu);
            cmd->SetComputeRootDescriptorTable(2, m_gbufVelocity.srv().gpu);
            cmd->SetComputeRootDescriptorTable(3, m_mainDepth.srv().gpu);
            cmd->SetComputeRootDescriptorTable(4, m_motionNeighborMax.srv().gpu);
            cmd->SetComputeRootDescriptorTable(5, m_motionTileMax.uav().gpu);
            cmd->SetComputeRootDescriptorTable(6, m_motionBlurOut.uav().gpu);

            cmd->SetPipelineState(m_motionTileMaxPso.Get());
            cmd->Dispatch((mbTileExt.width + 7u) / 8u, (mbTileExt.height + 7u) / 8u, 1u);

            m_cmdCtx.transition(m_motionTileMax.native(),     m_motionTileMax.state(),     D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_motionNeighborMax.native(), m_motionNeighborMax.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            cmd->SetPipelineState(m_motionNeighborMaxPso.Get());
            cmd->SetComputeRootDescriptorTable(4, m_motionTileMax.srv().gpu);
            cmd->SetComputeRootDescriptorTable(5, m_motionNeighborMax.uav().gpu);
            cmd->Dispatch((mbTileExt.width + 7u) / 8u, (mbTileExt.height + 7u) / 8u, 1u);

            m_cmdCtx.transition(m_motionNeighborMax.native(), m_motionNeighborMax.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.transition(m_motionTileMax.native(),     m_motionTileMax.state(),     D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            m_cmdCtx.flushBarriers();

            cmd->SetPipelineState(m_motionBlurGatherPso.Get());
            cmd->SetComputeRootDescriptorTable(4, m_motionNeighborMax.srv().gpu);
            cmd->SetComputeRootDescriptorTable(5, m_motionTileMax.uav().gpu);
            cmd->SetComputeRootDescriptorTable(6, m_motionBlurOut.uav().gpu);
            cmd->Dispatch((tsrOutExt.width + 7u) / 8u, (tsrOutExt.height + 7u) / 8u, 1u);

            m_cmdCtx.transition(m_motionBlurOut.native(), m_motionBlurOut.state(),
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();
        }
        rhi::GpuTexture& finalHdr = runTileMotionBlur ? m_motionBlurOut : curTaa;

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
                cmd->SetComputeRootDescriptorTable(1, hdrForTsr.srv().gpu);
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
        // PASS 9: 5-Mip Progressive Karis Bloom Pyramid (Reads TAA / Bokeh HDR)
        // =====================================================================
        if (m_settings.bloomEnabled && m_settings.bloomIntensity > 1e-4f && m_bloomDownPso && m_bloomUpPso)
        {
            m_cmdCtx.beginGpuPass("ComputeBloom");
            cmd->SetComputeRootSignature(m_bloomRS.Get());
            cmd->SetPipelineState(m_bloomDownPso.Get());

            // 5 Progressive Downsample Mips (Mip 0 applies soft threshold + Karis firefly suppression)
            for (u32 mip = 0; mip < 5u; ++mip)
            {
                rhi::GpuTexture& srcTex = (mip == 0u) ? finalHdr : m_bloomDown[mip - 1u];
                rhi::GpuTexture& dstTex = m_bloomDown[mip];
                if (mip > 0u)
                {
                    m_cmdCtx.transition(srcTex.native(), srcTex.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                }
                m_cmdCtx.transition(dstTex.native(), dstTex.state(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                m_cmdCtx.flushBarriers();

                const Extent2u dstExt = dstTex.extent();
                BloomConstants bc{
                    1.0f / static_cast<f32>(dstExt.width),
                    1.0f / static_cast<f32>(dstExt.height),
                    m_settings.bloomThreshold,
                    m_settings.bloomSoftKnee,
                    (mip == 0u) ? 1.0f : 0.0f,
                    m_settings.bloomRadius,
                    0.82f,
                    0.0f
                };
                cmd->SetComputeRoot32BitConstants(0, 8, &bc, 0);
                cmd->SetComputeRootDescriptorTable(1, srcTex.srv().gpu);
                cmd->SetComputeRootDescriptorTable(2, srcTex.srv().gpu); // bound cleanly for D3D12 GBV
                cmd->SetComputeRootDescriptorTable(3, dstTex.uav().gpu);
                cmd->Dispatch((dstExt.width + 7u) / 8u, (dstExt.height + 7u) / 8u, 1u);
            }

            m_cmdCtx.transition(m_bloomDown[4].native(), m_bloomDown[4].state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();

            // 4 Additive Tent-Filter Upsample Mips (m_bloomDown[4] -> m_bloomUp[3] -> ... -> m_bloomUp[0])
            cmd->SetPipelineState(m_bloomUpPso.Get());
            for (int mip = 3; mip >= 0; --mip)
            {
                rhi::GpuTexture& smallSrc = (mip == 3) ? m_bloomDown[4] : m_bloomUp[mip + 1];
                rhi::GpuTexture& addCur   = m_bloomDown[mip];
                rhi::GpuTexture& dstUp    = m_bloomUp[mip];

                m_cmdCtx.transition(smallSrc.native(), smallSrc.state(), D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.transition(addCur.native(),   addCur.state(),   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_cmdCtx.transition(dstUp.native(),    dstUp.state(),    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                m_cmdCtx.flushBarriers();

                const Extent2u dstExt = dstUp.extent();
                BloomConstants bc{
                    1.0f / static_cast<f32>(dstExt.width),
                    1.0f / static_cast<f32>(dstExt.height),
                    m_settings.bloomThreshold,
                    m_settings.bloomSoftKnee,
                    0.0f,
                    (std::max)(1.0f, m_settings.bloomRadius),
                    0.55f,
                    0.0f
                };
                cmd->SetComputeRoot32BitConstants(0, 8, &bc, 0);
                cmd->SetComputeRootDescriptorTable(1, smallSrc.srv().gpu);
                cmd->SetComputeRootDescriptorTable(2, addCur.srv().gpu);
                cmd->SetComputeRootDescriptorTable(3, dstUp.uav().gpu);
                cmd->Dispatch((dstExt.width + 7u) / 8u, (dstExt.height + 7u) / 8u, 1u);
            }

            m_cmdCtx.transition(m_bloomUp[0].native(), m_bloomUp[0].state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
            m_cmdCtx.endGpuPass();
        }
        else
        {
            m_cmdCtx.transition(m_bloomUp[0].native(), m_bloomUp[0].state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_cmdCtx.flushBarriers();
        }

        // =====================================================================
        // PASS 10: Cinematic Post-Process into Studio Viewport Rect
        // =====================================================================
        m_cmdCtx.beginGpuPass("PostProcess");
        ID3D12Resource* backBuffer = m_swapChain.currentBackBuffer();
        m_cmdCtx.transition(backBuffer, m_swapChain.currentState(), D3D12_RESOURCE_STATE_RENDER_TARGET);
        if (m_colorLut3D.native())
            m_cmdCtx.transition(m_colorLut3D.native(), m_colorLut3D.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        if (m_colorLut3DTarget.native())
            m_cmdCtx.transition(m_colorLut3DTarget.native(), m_colorLut3DTarget.state(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        if (dstCloudTex.native())
            m_cmdCtx.transition(dstCloudTex.native(), dstCloudTex.state(),
                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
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
        pp.invScreenX          = 1.0f / static_cast<f32>(tsrOutExt.width);
        pp.invScreenY          = 1.0f / static_cast<f32>(tsrOutExt.height);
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
        pp.ssrStrength         = m_settings.ssrEnabled ? m_settings.ssrStrength : 0.0f;
        pp.contactShadowStr    = m_settings.contactShadowStrength;
        pp.weatherWetness      = env.weatherWetness;
        pp.terrorPulse         = scene.terrorPulse();
        pp.autoExposureEnable  = (m_settings.autoExposureEnabled && m_settings.debugViewMode == DebugViewMode::Lit) ? 1.0f : 0.0f;
        pp.underwaterWeight    = (camera.position.y < env.waterLevel - 0.06f) ? 1.0f : 0.0f;
        pp.elapsedTime         = elapsedTime;
        pp.lensGlareStrength   = m_settings.lensGlareStrength;
        pp.colorLutStrength    = (m_settings.debugViewMode == DebugViewMode::Lit) ? m_settings.colorGradingIntensity : 0.0f;
        pp.colorLutBlend       = (m_settings.debugViewMode == DebugViewMode::Lit) ? std::clamp(m_settings.colorGradingBlend, 0.0f, 1.0f) : 0.0f;
        pp.lensGhostStrength   = (m_settings.debugViewMode == DebugViewMode::Lit) ? m_settings.lensGhostStrength : 0.0f;
        pp.filmGrainStrength   = (m_settings.debugViewMode == DebugViewMode::Lit) ? m_settings.filmGrainStrength : 0.0f;
        pp.localExposureStrength = (m_settings.debugViewMode == DebugViewMode::Lit) ? m_settings.localExposureStrength : 0.0f;
        pp.purkinjeStrength      = (m_settings.debugViewMode == DebugViewMode::Lit) ? m_settings.purkinjeStrength : 0.0f;
        pp.lensDirtStrength      = (m_settings.debugViewMode == DebugViewMode::Lit) ? m_settings.lensDirtStrength : 0.0f;
        const f32 sunOptActive   = (m_settings.debugViewMode == DebugViewMode::Lit) ? sunOpticsWeight : 0.0f;
        pp.sunColorR             = celestialColor.x;
        pp.sunColorG             = celestialColor.y;
        pp.sunColorB             = celestialColor.z;
        pp.sunOpticsWeight       = sunOptActive;
        const bool hdr10Active   = (m_swapChain.isHdr10Active() && m_settings.hdr10OutputEnabled);
        pp.hdr10Params           = Vec4(hdr10Active ? 1.0f : 0.0f, m_settings.hdr10PeakNits, m_settings.hdr10PaperWhiteNits,
                                        (m_settings.debugViewMode == DebugViewMode::Lit) ? nightWeight : 0.0f);
        const auto ppAlloc = m_uploadRing.allocateConstant(frameSlot, pp);

        cmd->SetGraphicsRootSignature(m_postProcessRS.Get());
        cmd->SetPipelineState(m_postProcessPso.Get());
        cmd->SetGraphicsRootConstantBufferView(0, ppAlloc.gpuAddress);
        cmd->SetGraphicsRootDescriptorTable(1, finalHdr.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(2, m_bloomUp[0].srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(3, m_ssaoRaw.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(4, m_mainDepth.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(5, m_rtGiA.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(6, m_volFogB.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(7, m_rtReflB.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(8, m_ssrTex.srv().gpu);
        cmd->SetGraphicsRootShaderResourceView(9, m_autoExpValueBuffer->GetGPUVirtualAddress());
        cmd->SetGraphicsRootDescriptorTable(10, m_colorLut3D.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(11, dstCloudTex.srv().gpu);
        cmd->SetGraphicsRootDescriptorTable(12, m_colorLut3DTarget.srv().gpu);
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

        // Return cross-queue Async Compute shared resources to D3D12_RESOURCE_STATE_COMMON before submit
        if (useAsyncCompute)
        {
            m_cmdCtx.transition(m_atmoTransmittanceLut.native(), m_atmoTransmittanceLut.state(), D3D12_RESOURCE_STATE_COMMON);
            m_cmdCtx.transition(m_atmoSkyViewLut.native(),       m_atmoSkyViewLut.state(),       D3D12_RESOURCE_STATE_COMMON);
            if (m_atmoAerialLut.isValid())
                m_cmdCtx.transition(m_atmoAerialLut.native(), m_atmoAerialLut.state(), D3D12_RESOURCE_STATE_COMMON);
            if (m_clusterGridBuf)
                m_cmdCtx.transition(m_clusterGridBuf.Get(),    m_clusterGridState,    D3D12_RESOURCE_STATE_COMMON);
            if (m_clusterIndicesBuf)
                m_cmdCtx.transition(m_clusterIndicesBuf.Get(), m_clusterIndicesState, D3D12_RESOURCE_STATE_COMMON);
            if (m_oceanDispMap.isValid())
                m_cmdCtx.transition(m_oceanDispMap.native(),   m_oceanDispMap.state(),   D3D12_RESOURCE_STATE_COMMON);
            if (m_oceanNormalMap.isValid())
                m_cmdCtx.transition(m_oceanNormalMap.native(), m_oceanNormalMap.state(), D3D12_RESOURCE_STATE_COMMON);
            if (m_waterRippleA.isValid())
                m_cmdCtx.transition(m_waterRippleA.native(),   m_waterRippleA.state(),   D3D12_RESOURCE_STATE_COMMON);
            if (m_waterRippleB.isValid())
                m_cmdCtx.transition(m_waterRippleB.native(),   m_waterRippleB.state(),   D3D12_RESOURCE_STATE_COMMON);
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

        m_stats.drawCalls              = mainDraws;
        m_stats.shadowDrawCalls        = shadowDraws;
        m_stats.triangles              = totalTris;
        m_stats.culledObjects          = culledCount + readbackGpuFrustumCulled + readbackGpuHiZOccluded;
        m_stats.gpuVisibleBatches      = readbackGpuVisible;
        m_stats.gpuFrustumCulledBatches = readbackGpuFrustumCulled;
        m_stats.gpuHiZOccludedBatches  = readbackGpuHiZOccluded;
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
        m_stats.meshShadersSupported  = m_device.adapterInfo().supportsMeshShaders;
        m_stats.meshletPipelineActive = meshletPipelineActive;
        m_stats.meshletDraws          = meshletDrawCount;
        m_stats.meshletsTotal         = rbMeshletsTotal;
        m_stats.meshletsVisible       = rbMeshletsVisible;
        m_stats.meshletsLodCulled     = rbMeshletsLodCull;
        m_stats.meshletsFrustumCulled = rbMeshletsFrustCull;
        m_stats.meshletsConeCulled    = rbMeshletsConeCull;
        m_stats.meshletsHiZCulled     = rbMeshletsHiZCull;
        m_stats.meshletTrianglesEmitted = rbMeshletTris;
        m_stats.triangles             += rbMeshletTris;
        m_stats.vrsSupported          = m_device.adapterInfo().supportsVrsTier2;
        m_stats.vrsActive             = useVrs;
        m_stats.vrsTileSize           = m_device.adapterInfo().vrsTileSize;
        m_stats.gpuSimulatedParticles = gpuSimCount;
        m_stats.oitActive             = oitActiveThisFrame;
        m_stats.hdrDisplaySupported   = m_swapChain.supportsHdrDisplay();
        m_stats.hdr10Active           = (m_swapChain.isHdr10Active() && m_settings.hdr10OutputEnabled);
        m_stats.hdrPeakNits           = m_swapChain.hdrPeakNits();
        m_stats.dynamicBlasCount      = m_rtScene.dynamicBlasCount();
        m_stats.ddgiFarCascadeActive  = ddgiFarEnabledThisFrame;
        m_stats.activeReflectionProbes = m_activeReflProbeCount;
        m_stats.asyncComputeSupported  = m_device.adapterInfo().supportsAsyncCompute;
        m_stats.asyncComputeActive     = useAsyncCompute && (asyncPasses > 0u);
        m_stats.asyncComputePasses     = asyncPasses;
        m_stats.asyncComputeGpuMs      = useAsyncCompute ? m_cmdCtx.lastAsyncGpuMs() : 0.0f;
        m_stats.gpuTerrainCdlodActive  = terrainCdlodActive;
        m_stats.terrainCdlodNodesTotal      = terrainCdlodActive ? m_terrainNodeCount : 0u;
        m_stats.terrainCdlodVisiblePatches  = terrainCdlodActive ? rbTerrainVisible : 0u;
        m_stats.terrainCdlodShadowPatches   = terrainCdlodActive ? rbTerrainShadow : 0u;
        m_stats.terrainCdlodCulledPatches   = terrainCdlodActive ? (rbTerrainFrustCull + rbTerrainHizCull) : 0u;
        if (terrainCdlodActive) m_stats.triangles += rbTerrainVisible * 512u;
        m_stats.vsmActive             = vsmActiveThisFrame;
        m_stats.vsmClipmaps           = vsmActiveThisFrame ? kVsmClipmaps : 0u;
        m_stats.vsmResidentPages      = vsmResidentCount;
        m_stats.vsmDirtyPagesRendered = vsmDirtyRendered;
        m_stats.vsmCachedPageHits     = vsmCachedHits;
        m_stats.vtActive              = vtActiveThisFrame;
        m_stats.vtMipLevels           = vtActiveThisFrame ? kVtMipLevels : 0u;
        m_stats.vtResidentPages       = vtResidentCount;
        m_stats.vtPagesBakedThisFrame = vtBakedThisFrame;
        m_stats.vtFeedbackMisses      = vtMissesThisFrame;
        m_stats.visBufferActive       = visBufferActiveThisFrame;
        m_stats.visTotalClusters      = visBufferActiveThisFrame ? rbVisTotalClusters : 0u;
        m_stats.visSwClusters         = visBufferActiveThisFrame ? rbVisSwClusters    : 0u;
        m_stats.visHwClusters         = visBufferActiveThisFrame ? rbVisHwClusters    : 0u;
        m_stats.visSwTriangles        = visBufferActiveThisFrame ? rbVisSwTris        : 0u;
        m_stats.visHwTriangles        = visBufferActiveThisFrame ? rbVisHwTris        : 0u;
        m_stats.visShadedTiles        = visBufferActiveThisFrame ? rbVisShadedTiles   : 0u;
        m_stats.visSwPixelsWritten    = visBufferActiveThisFrame ? rbVisSwPx          : 0u;
        if (visBufferActiveThisFrame) m_stats.triangles += rbVisSwTris + rbVisHwTris;

        for (u32 i = 0; i < m_gpuTimestamps.passCount(); ++i) m_gpuTimestamps.endPass(i);
    }
}
