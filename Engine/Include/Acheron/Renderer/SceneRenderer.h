#pragma once

#include <Acheron/Assets/AssetManager.h>
#include <Acheron/Core/Types.h>
#include <Acheron/Core/PerformanceGovernor.h>
#include <Acheron/Core/MemoryBudget.h>
#include <Acheron/Core/FrameProfiler.h>
#include <Acheron/Core/GpuTimestampProfiler.h>
#include <Acheron/Renderer/BindlessResourceTable.h>
#include <Acheron/Content/TextureStreaming.h>
#include <Acheron/Content/VirtualTextureFeedback.h>
#include <Acheron/Renderer/VirtualShadowMap.h>
#include <Acheron/RHI/GpuVirtualTexturingPass.h>
#include <Acheron/RHI/GpuVsmPass.h>
#include <Acheron/ECS/Entity.h>
#include <Acheron/Math/Math.h>
#include <Acheron/RHI/D3D12Buffer.h>
#include <Acheron/RHI/D3D12CommandContext.h>
#include <Acheron/RHI/D3D12Device.h>
#include <Acheron/RHI/D3D12PipelineState.h>
#include <Acheron/RHI/D3D12Raytracing.h>
#include <Acheron/RHI/D3D12ShaderCompiler.h>
#include <Acheron/RHI/D3D12SwapChain.h>
#include <Acheron/RHI/D3D12Texture.h>
#include <Acheron/Renderer/DebugRenderer.h>
#include <Acheron/Renderer/RenderCamera.h>
#include <Acheron/Scene/Scene.h>
#include <Acheron/VFX/EmberVFX.h>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace acheron
{
    enum class TonemapMode : u32
    {
        ACES     = 0,
        AgX      = 1,
        Reinhard = 2,
        Raw      = 3
    };

    enum class ColorGradingPreset : u32
    {
        Neutral      = 0,
        FilmicWarm   = 1,
        AlpineCrisp  = 2,
        CavernMoody  = 3,
        NoirContrast = 4,
        CustomCube   = 5
    };

    enum class DebugViewMode : u32
    {
        Lit             = 0,
        Albedo          = 1,
        Normals         = 2,
        Roughness       = 3,
        Metallic        = 4,
        Shadows         = 5,
        ShadowCascades  = 6,
        SSAO            = 7,
        DxrtShadows     = 8,
        DxrtAO          = 9,
        DxrtSkyBounce   = 10,
        VolumetricFog   = 11,
        DxrtReflections = 12,
        MeshletClusters = 13,
        MeshletLOD      = 14
    };

    struct RenderSettings
    {
        f32 exposure{ 1.06f };
        f32 bloomThreshold{ 1.30f };
        f32 bloomSoftKnee{ 0.55f };
        f32 bloomIntensity{ 0.26f };
        f32 bloomRadius{ 1.25f };
        bool bloomEnabled{ true };

        // Hardware DirectX Raytracing (DXR 1.1 Inline RayQuery)
        bool raytracingEnabled{ true };
        bool rtSoftShadows{ true };
        bool rtAmbientOcclusion{ true };
        bool rtReflectionsEnabled{ true };
        f32  rtShadowSoftness{ 0.032f };
        f32  rtShadowStrength{ 0.65f };
        f32  rtAoRadius{ 4.2f };
        f32  rtAoStrength{ 0.78f };
        f32  rtBounceStrength{ 0.30f };
        f32  rtReflectionStrength{ 0.62f };

        // Acheron 7.0 / 8.0 Deferred PBR, Temporal AA, Motion Blur, 3D Volumetric Fog & Contact Shadows
        bool deferredRendering{ true };
        bool taaEnabled{ true };
        f32  motionBlurStrength{ 0.22f };
        bool volumetricFogEnabled{ true };
        f32  volumetricFogStrength{ 0.85f };
        f32  contactShadowStrength{ 0.55f };

        // Acheron 9.0 Photorealism, Dark Interiors, GPU Strand Hair, Film Optics & Efficiency
        bool localShadowsEnabled{ true };
        f32  localShadowStrength{ 0.92f };
        f32  interiorSkyOcclusion{ 0.92f };
        f32  localBounceStrength{ 0.88f };
        bool sssEnabled{ true };
        f32  sssStrength{ 0.88f };
        f32  sssWorldRadius{ 0.024f };
        bool hairSimulationEnabled{ true };
        bool autoExposureEnabled{ true };
        f32  autoExposureKey{ 0.16f };
        f32  autoExposureMin{ 0.50f };
        f32  autoExposureMax{ 1.48f };
        bool bokehDofEnabled{ false };
        f32  bokehFocusDistance{ 6.8f };
        f32  bokehAperture{ 0.75f };
        f32  bokehFocusRange{ 2.4f };
        bool refractivePassEnabled{ true };
        bool earlyZFrontToBackSort{ true };

        // Acheron 10.0 Multi-Style Rendering, Hardware GPU Instancing & Dynamic RenderScale
        bool hardwareInstancingEnabled{ true };
        bool stylizedOutlinesEnabled{ true };
        f32  renderScale{ 1.0f };
        bool dynamicResolution{ false }; // let the PerformanceGovernor drive renderScale // 1.0 = Native, 0.85 = Ultra Quality, 0.75 = Quality, 0.67 = Balanced

        // Acheron 11.0 GPU-Driven Rendering, Volumetric Clouds, Ocean & Wind
        bool gpuDrivenCullingEnabled{ true };
        bool hizOcclusionEnabled{ true };
        bool volumetricCloudsEnabled{ true };
        bool oceanShaderEnabled{ true };
        f32  aerialPerspectiveStrength{ 0.85f };

        // Acheron 12.0 / 26.0 — Multi-Mip Streaming Virtual Texturing & Multi-Clipmap VSM
        bool virtualTexturingEnabled{ true };
        bool virtualShadowMapsEnabled{ true };

        // Acheron 12.5 — Hardware Mesh-Shader Pipeline & Physical Multi-Scattering Atmosphere
        bool meshletPipelineEnabled{ true };
        bool meshletConeCullingEnabled{ true };
        f32  meshletLodErrorPx{ 0.8f };
        f32  meshletLodCrossfadeWidthPx{ 1.2f }; // screen-space pixel width for alpha-dithered LOD crossfade (zero = hard cut)
        bool physicalAtmosphereEnabled{ true };
        f32  atmosphereRayleighScale{ 1.0f };
        f32  atmosphereMieScale{ 1.0f };

        // Acheron 14.0 — Froxel Volumetrics, Clustered Lights, DDGI Probes & Indirect Grass
        bool froxelFogEnabled{ true };
        bool clusteredLightingEnabled{ true };
        bool ddgiEnabled{ true };
        f32  ddgiStrength{ 1.0f };
        bool grassIndirectCullEnabled{ true };

        // Acheron 15.0 — Temporal Super-Resolution, Multi-Bounce SSGI & Optical Glare
        bool tsrUpscaleEnabled{ true };
        f32  tsrSharpness{ 0.14f };
        bool ssgiEnabled{ true };
        f32  ssgiStrength{ 0.72f };
        f32  lensGlareStrength{ 0.34f };

        // Acheron 16.0 — Screen-Space Reflections (SSR) & 3D LUT Color Grading
        bool ssrEnabled{ true };
        f32  ssrStrength{ 0.85f };
        f32  ssrMaxTraceDist{ 60.0f };
        f32  ssrStepSize{ 0.25f };
        f32  ssrRoughnessMin{ 0.25f };
        f32  ssrRoughnessMax{ 0.95f };
        ColorGradingPreset colorGradingPreset{ ColorGradingPreset::Neutral };
        f32  colorGradingIntensity{ 0.35f };

        // Acheron 17.0 — Tile Motion Blur, Distant Horizon Shadows, 2-Pass Hi-Z, Dual LUT Blend, Optical Ghosts & GPU Scatter
        bool tileMotionBlurEnabled{ true };
        f32  motionBlurMaxRadiusPx{ 24.0f };
        bool distantHorizonShadowsEnabled{ true };
        bool twoPassHiZEnabled{ true };
        ColorGradingPreset colorGradingTargetPreset{ ColorGradingPreset::Neutral };
        f32  colorGradingBlend{ 0.0f };
        f32  lensGhostStrength{ 0.24f };
        bool worldScatterEnabled{ true };

        // Acheron 18.0 — SVGF Temporal DXR Denoiser, Soft Volumetric Particles, Hi-Z Roughness SSR & Cinema Optics
        bool svgfTemporalEnabled{ true };
        f32  svgfTemporalAlpha{ 0.14f };
        bool softParticlesEnabled{ true };
        f32  softParticleFadeDist{ 0.85f };
        f32  filmGrainStrength{ 0.012f };
        f32  bokehAnamorphic{ 1.0f };

        // Acheron 19.0 — Specular AA, Local PCSS, Submerged Caustics, Astronomical Night Sky & Lit Grass
        f32  specularAaStrength{ 0.35f };
        bool underwaterCausticsEnabled{ true };
        bool nightSkyEnabled{ true };
        f32  auroraStrength{ 0.0f };

        // Acheron 20.0 — Hardware VRS Tier 2, GTAO Bent Normals, 2D GPU FFT Ocean, 3D Aerial LUT & LTC Area Lights
        bool vrsEnabled{ true };
        f32  vrsVarianceThreshold{ 0.08f };
        bool bentNormalsEnabled{ true };
        bool oceanFftEnabled{ true };
        bool aerialPerspectiveLutEnabled{ true };

        // Acheron 21.0 — DDGI Local-Light Bounce & Probe Relocation, Off-Screen DXR Shading, Moonlit Clouds, Local-Lit Ocean & Local Exposure Optics
        bool ddgiProbeRelocationEnabled{ true };
        bool ddgiLocalLightBounceEnabled{ true };
        f32  localExposureStrength{ 0.26f };
        f32  purkinjeStrength{ 0.22f };
        f32  lensDirtStrength{ 0.16f };

        // Acheron 22.0 — GPU Compute Particles w/ Depth Collisions, Weighted Blended OIT & Native HDR10 Display Output
        bool gpuParticlesEnabled{ true };
        u32  gpuParticleCount{ 1024 };
        bool oitEnabled{ true };
        bool hdr10OutputEnabled{ false };
        f32  hdr10PeakNits{ 1000.0f };
        f32  hdr10PaperWhiteNits{ 200.0f };

        // Acheron 23.0 — Skinned DXR BLAS Refit, Dual-Cascade Far DDGI & Parallax-Corrected Local Reflection Probes
        bool dxrSkinnedBlasRefitEnabled{ true };
        bool ddgiFarCascadeEnabled{ true };
        bool localReflectionProbesEnabled{ true };

        // Acheron 24.0 — Dedicated Hardware Async Compute Queue
        bool asyncComputeEnabled{ true };

        // Acheron 25.0 — Large-World GPU CDLOD Quadtree Terrain
        bool gpuTerrainCdlodEnabled{ true };

        // Acheron 27.0 — Visibility Buffer, Tile Compute Shading & SW Micro-Triangle Rasterizer
        bool visibilityBufferEnabled{ true };
        bool swMicroTriRasterEnabled{ true };
        f32  swRasterTriThresholdPx{ 6.0f };

        // Compute GTAO (Screen-Space Ambient Occlusion)
        bool ssaoEnabled{ true };
        f32 ssaoRadius{ 1.35f };
        f32 ssaoIntensity{ 0.62f };
        f32 ssaoBias{ 0.08f };

        // Volumetric Sun Shafts, Bokeh DoF & Contrast-Adaptive Sharpening (CAS)
        bool godRaysEnabled{ true };
        f32 godRayIntensity{ 0.52f };
        f32 dofStrength{ 0.0f };
        f32 dofFocusDepth{ 0.96f };
        f32 colorTemperature{ 0.08f };
        f32 casSharpening{ 0.40f };

        TonemapMode tonemapMode{ TonemapMode::AgX };
        DebugViewMode debugViewMode{ DebugViewMode::Lit };
        f32 vignetteStrength{ 0.20f };
        f32 chromaticAberration{ 0.0f };
        f32 contrast{ 1.05f };
        f32 saturation{ 1.10f };
        f32 gamma{ 2.2f };

        bool wireframeMode{ false };
        bool fxaaEnabled{ true };
        bool showGrid{ false };
        bool showColliders{ false };
        bool showLightGizmos{ true };
        bool showSelectionBounds{ true };
        bool frustumCulling{ true };
    };

    struct RenderStats
    {
        u32 drawCalls{ 0 };
        u32 shadowDrawCalls{ 0 };
        u32 triangles{ 0 };
        u32 culledObjects{ 0 };
        u32 activeLights{ 0 };
        u32 activeParticles{ 0 };
        u32 debugLines{ 0 };
        u32 blasCount{ 0 };
        u32 tlasInstances{ 0 };
        u32 localShadowTilesUsed{ 0 };
        u32 hairStrandCount{ 0 };
        u32 instancedBatches{ 0 };
        u32 totalInstancedObjects{ 0 };
        u32 internalWidth{ 0 };
        u32 internalHeight{ 0 };
        bool dxrSupported{ false };
        bool dxrActive{ false };
        bool earlyZSorted{ true };
        u64 uploadRingUsedBytes{ 0 };
        u32 gpuVisibleBatches{ 0 };
        u32 gpuFrustumCulledBatches{ 0 };
        u32 gpuHiZOccludedBatches{ 0 };

        // Acheron 12.5 — Hardware Mesh-Shader Cluster Telemetry
        bool meshShadersSupported{ false };
        bool meshletPipelineActive{ false };
        u32  meshletDraws{ 0 };
        u32  meshletsTotal{ 0 };
        u32  meshletsVisible{ 0 };
        u32  meshletsLodCulled{ 0 };
        u32  meshletsFrustumCulled{ 0 };
        u32  meshletsConeCulled{ 0 };
        u32  meshletsHiZCulled{ 0 };
        u32  meshletTrianglesEmitted{ 0 };

        // Acheron 20.0 — Hardware Variable Rate Shading (VRS Tier 2)
        bool vrsSupported{ false };
        bool vrsActive{ false };
        u32  vrsTileSize{ 16 };

        // Acheron 22.0 — GPU Particles, WBOIT & HDR10 Display Output
        u32  gpuSimulatedParticles{ 0 };
        bool oitActive{ false };
        bool hdrDisplaySupported{ false };
        bool hdr10Active{ false };
        f32  hdrPeakNits{ 1000.0f };

        // Acheron 23.0 — Skinned DXR BLAS Refit, Far DDGI Cascade & Parallax Reflection Probes
        u32  dynamicBlasCount{ 0 };
        bool ddgiFarCascadeActive{ false };
        u32  activeReflectionProbes{ 0 };

        // Acheron 24.0 — Dedicated Hardware Async Compute Queue
        bool asyncComputeSupported{ false };
        bool asyncComputeActive{ false };
        u32  asyncComputePasses{ 0 };
        f32  asyncComputeGpuMs{ 0.0f };

        // Acheron 25.0 — Large-World GPU CDLOD Quadtree Terrain
        bool gpuTerrainCdlodActive{ false };
        u32  terrainCdlodNodesTotal{ 0 };
        u32  terrainCdlodVisiblePatches{ 0 };
        u32  terrainCdlodShadowPatches{ 0 };
        u32  terrainCdlodCulledPatches{ 0 };

        // Acheron 26.0 — Multi-Clipmap Virtual Shadow Maps & Streaming Virtual Texturing
        bool vsmActive{ false };
        u32  vsmClipmaps{ 0 };
        u32  vsmResidentPages{ 0 };
        u32  vsmDirtyPagesRendered{ 0 };
        u32  vsmCachedPageHits{ 0 };
        bool vtActive{ false };
        u32  vtMipLevels{ 0 };
        u32  vtResidentPages{ 0 };
        u32  vtPagesBakedThisFrame{ 0 };
        u32  vtFeedbackMisses{ 0 };

        // Acheron 27.0 — Visibility Buffer, Tile Compute Shading & SW Micro-Triangle Rasterizer
        bool visBufferActive{ false };
        u32  visTotalClusters{ 0 };
        u32  visSwClusters{ 0 };
        u32  visHwClusters{ 0 };
        u32  visSwTriangles{ 0 };
        u32  visHwTriangles{ 0 };
        u32  visShadedTiles{ 0 };
        u32  visSwPixelsWritten{ 0 };
    };

    class SceneRenderer final : NonCopyable
    {
    public:
        static constexpr u32 kShadowMapSize       = 2048; // 2x2 Atlas -> 4 x 1024x1024 Sun Cascades
        static constexpr u32 kLocalShadowAtlasW   = 4096; // 8x4 Atlas -> 32 x 512x512 Local Point/Spot Shadow Tiles!
        static constexpr u32 kLocalShadowAtlasH   = 2048;
        static constexpr u32 kLocalShadowTileSize = 512;
        static constexpr u32 kMaxLocalShadowTiles = 32;
        static constexpr u32 kMaxHairStrands      = 512;
        static constexpr u32 kHairSegments        = 8;
        static constexpr u32 kMaxGpuCullBatches   = 512;

        SceneRenderer(rhi::D3D12Device& device, rhi::D3D12SwapChain& swapChain);
        ~SceneRenderer();

        void onResize(u32 width, u32 height);
        bool reloadShaders();
        void invalidateEnvironmentIbl() noexcept { m_envMapDirty = true; }
        void resetTemporalAndWorldCaches() noexcept
        {
            m_taaHistoryValid = false;
            m_snowTrailClearPending = true;
            m_grassBufferDirty = true;
            m_hairSimInitialized = false;
            m_hizHistoryValid = false;
            m_cloudHistoryValid = false;
            m_rtHistoryValid = false;
            m_ddgiHistoryValid = false;
            m_ddgiFarHistoryValid = false;
            m_reflProbesDirty = true;
            m_gpuParticlesSeeded = false;
            m_vsmCacheValid = false;
            m_vtCacheValid = false;
        }
        void invalidateGrassField() noexcept { m_grassBufferDirty = true; }

        // Acheron 16.0 — Runtime 3D .cube Color Grading LUT Loading (resamples any LUT_3D_SIZE to 32^3)
        bool loadColorGradingLut(const std::string& cubeFilePath);
        static bool parseCubeLutFile(const std::string& cubeFilePath, std::vector<u8>& outRgba32Cube);

        // Live runtime Prism Shader Graph compilation -> custom DX12 PBR PSO
        Result<void> compileCustomMaterialShader(const std::string& shaderName, const std::string& hlslPixelShaderSource);
        [[nodiscard]] bool hasCustomMaterialShader(const std::string& shaderName) const;

        void renderFrame(
            const Scene& scene,
            const AssetManager& assets,
            const RenderCameraData& camera,
            f32 elapsedTime,
            ecs::EntityId selectedEntity,
            DebugRenderer& debugRenderer,
            const std::function<void(ID3D12GraphicsCommandList*, u32)>& uiPassCallback,
            const std::string& screenshotOutPath = {},
            const ViewportRect& targetViewport = {});

        [[nodiscard]] bool isDxrSupported() const noexcept { return m_rtScene.isSupported(); }
        [[nodiscard]] RenderSettings& settings() noexcept { return m_settings; }
        [[nodiscard]] const RenderSettings& settings() const noexcept { return m_settings; }
        [[nodiscard]] const RenderStats& stats() const noexcept { return m_stats; }
        [[nodiscard]] rhi::D3D12CommandContext& commandContext() noexcept { return m_cmdCtx; }
        [[nodiscard]] rhi::D3D12ShaderCompiler& shaderCompiler() noexcept { return m_shaderCompiler; }

        // Dynamic-resolution / frame-pacing governor (updated every frame).
        [[nodiscard]] const PerformanceGovernor& governor() const noexcept { return m_governor; }
        [[nodiscard]] f32 dynamicResolutionScale() const noexcept { return m_governor.resolutionScale(); }

        // GPU memory budget (streaming pool, RT targets, cluster buffers).
        [[nodiscard]] MemoryBudget& memoryBudget() noexcept { return m_memoryBudget; }
        [[nodiscard]] const MemoryBudget& memoryBudget() const noexcept { return m_memoryBudget; }

        // GPU timestamp profiler (per-pass begin/end resolved each frame).
        [[nodiscard]] GpuTimestampProfiler& gpuTimestamps() noexcept { return m_gpuTimestamps; }
        [[nodiscard]] const GpuTimestampProfiler& gpuTimestamps() const noexcept { return m_gpuTimestamps; }
        [[nodiscard]] const std::vector<u32>& passOrder() const noexcept { return m_passOrder; }

        // Bindless resource table (render targets / buffers indexed by shaders).
        [[nodiscard]] BindlessResourceTable& bindless() noexcept { return m_bindless; }
        [[nodiscard]] const BindlessResourceTable& bindless() const noexcept { return m_bindless; }

        // Virtual-texture page table + feedback bridge (render targets as VT pages).
        [[nodiscard]] VirtualTexturePageTable& vtPages() noexcept { return m_vtPages; }
        [[nodiscard]] VirtualTextureFeedback& vtFeedback() noexcept { return m_vtFeedback; }

        // Virtual shadow map page allocator (light-space shadow pages).
        [[nodiscard]] VirtualShadowMap& vsm() noexcept { return m_vsm; }
        [[nodiscard]] const VirtualShadowMap& vsm() const noexcept { return m_vsm; }

        // GPU shader passes (VT sampling, VSM request/raster).
        [[nodiscard]] GpuVirtualTexturingPass& vtPass() noexcept { return m_vtPass; }
        [[nodiscard]] GpuVsmPass& vsmPass() noexcept { return m_vsmPass; }

    private:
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
            Mat4 prevWorld;
            Vec4 heroBrdfParams; // x: sheenStrength, y: anisotropy, z: iridescence, w: unused
        };

        struct DrawItem
        {
            ID3D12PipelineState* pso{ nullptr };
            const Mesh* mesh{ nullptr };
            const Material* material{ nullptr };
            u32 indexStart{ 0 };
            u32 indexCount{ 0 };
            D3D12_GPU_VIRTUAL_ADDRESS objCbAddr{ 0 };
            D3D12_GPU_VIRTUAL_ADDRESS bonePaletteAddr{ 0 };
            AABB worldAabb{};
            bool castShadows{ true };
            bool wireframe{ false };
            bool doubleSided{ false };
            bool isWater{ false };
            bool isRefractive{ false };
            bool alphaTestShadow{ false };
            bool isForwardOnly{ false }; // Custom Prism shaders, wireframe, translucent water, refractive crystal
            bool hasOutline{ false };    // Per-material inverted-hull stylized outline pass
            bool isSkinned{ false };
            bool isTerrainSplat{ false };
            bool handledByVisBuffer{ false };
            f32  cameraDistSq{ 0.0f };   // Front-to-back Early-Z depth sorting key!
            u32  gpuCullIndex{ UINT32_MAX };
            u32  submeshIndex{ 0 };
            f32  maxWorldScale{ 1.0f };
            ObjectCBData objData{};
        };

        struct alignas(16) GpuInstanceData
        {
            Mat4 world;
            Mat4 normalMatrix;
            Mat4 prevWorld;
            Vec4 colorTint;
        };

        struct alignas(16) GpuRtMaterialData
        {
            Vec4 albedoAndRough;
            Vec4 emissiveAndMetal;
        };

        struct InstancedBatch
        {
            ID3D12PipelineState* pso{ nullptr };
            const Mesh* mesh{ nullptr };
            const Material* material{ nullptr };
            u32 indexStart{ 0 };
            u32 indexCount{ 0 };
            D3D12_GPU_VIRTUAL_ADDRESS objCbAddr{ 0 };
            u32 instanceBase{ 0 };
            u32 instanceCount{ 0 };
            AABB combinedAabb{};
            bool castShadows{ true };
            bool doubleSided{ false };
            bool alphaTestShadow{ false };
            bool hasOutline{ false };
            bool isTerrainSplat{ false };
            bool handledByVisBuffer{ false };
            f32  minCamDistSq{ 0.0f };
            u32  gpuCullIndex{ UINT32_MAX };
            u32  submeshIndex{ 0 };
            ObjectCBData objData{};
        };

        struct alignas(16) LocalShadowTileData
        {
            Mat4 viewProj;
            Vec4 uvBounds; // uOffset, vOffset, uScale, vScale
        };

        struct alignas(16) GpuLightData
        {
            Vec4 positionAndType;
            Vec4 directionAndRange;
            Vec4 colorAndIntensity;
            Vec4 spotParams;
        };

        struct alignas(16) VtCBData
        {
            Vec4 params;      // x: enable, y: virtualResolution (8192), z: maxMip (3), w: atlasPagesPerAxis (16)
            Vec4 worldBounds; // xy: minXZ, z: invWidth, w: invDepth
            u32  frameMeta[4]; // x: frameIndex, y: totalVirtualTiles (5440), z: unused, w: unused
        };

        struct alignas(16) VsmCBData
        {
            std::array<Mat4, 4> clipmapViewProj;
            Vec4 params;            // x: enable, y: pagesPerAxis (16), z: atlasPagesPerAxis (16), w: pageTexels (128)
            Vec4 clipmapTexelWorld; // world texel size per clipmap 0..3
            i32  toroidalOrigin[4][4]; // per clipmap: originPageX, originPageY, screenW, screenH
        };

        void createRootSignatures();
        bool compilePipelines();
        void bakeColorGradingPreset(ColorGradingPreset preset, bool isTargetLut = false);
        void uploadColorGradingLut3D(const std::vector<u8>& rgba32Cube, rhi::GpuTexture& dstTex);
        void syncTerrainHeightfield(const Scene& scene);
        void createRenderTargets(u32 width, u32 height);
        void rebuildGrassBladeBuffer(const Scene& scene);

        void drawDebugVisualization(
            const Scene& scene,
            const AssetManager& assets,
            ecs::EntityId selectedEntity,
            DebugRenderer& debugRenderer);

        rhi::D3D12Device& m_device;
        rhi::D3D12SwapChain& m_swapChain;
        rhi::D3D12CommandContext m_cmdCtx;
        rhi::UploadRingBuffer m_uploadRing;
        rhi::D3D12ShaderCompiler m_shaderCompiler;
        rhi::RaytracingScene m_rtScene;
        mutable PerformanceGovernor m_governor;
        MemoryBudget m_memoryBudget{ 2ull * 1024ull * 1024ull * 1024ull }; // 2 GiB default VRAM budget
        FrameGraph m_frameGraph;
        GpuTimestampProfiler m_gpuTimestamps;
        std::vector<u32> m_passOrder;
        BindlessResourceTable m_bindless;
        VirtualTexturePageTable m_vtPages{ 256ull * 1024ull * 1024ull };
        VirtualTextureFeedback m_vtFeedback{ m_vtPages };
        VirtualShadowMap m_vsm;
        GpuVirtualTexturingPass m_vtPass;
        GpuVsmPass m_vsmPass;
        D3D12_RESOURCE_STATES m_vtFeedbackState{ D3D12_RESOURCE_STATE_COMMON };
        std::vector<u32> m_vtPageTableCpu;   // CPU mirror of the GPU page table (tileCount*4)
        bool m_vtPageTableDirty{ false };
        std::array<rhi::ComPtr<ID3D12Resource>, kFramesInFlight> m_vtReadback;
        std::array<bool, kFramesInFlight> m_hasVtReadback{};

        // Cached PBR vertex shader bytecode (reused when compiling custom Prism pixel shaders)
        rhi::ShaderBytecode m_cachedPbrVs;

        // Root Signatures
        rhi::ComPtr<ID3D12RootSignature> m_shadowRS;
        rhi::ComPtr<ID3D12RootSignature> m_pbrRS;
        rhi::ComPtr<ID3D12RootSignature> m_skyRS;
        rhi::ComPtr<ID3D12RootSignature> m_particleRS;
        rhi::ComPtr<ID3D12RootSignature> m_debugLineRS;
        rhi::ComPtr<ID3D12RootSignature> m_iblRS;
        rhi::ComPtr<ID3D12RootSignature> m_rtGiRS;
        rhi::ComPtr<ID3D12RootSignature> m_rtDenoiseRS;
        rhi::ComPtr<ID3D12RootSignature> m_snowTrailRS;
        rhi::ComPtr<ID3D12RootSignature> m_decalRS;
        rhi::ComPtr<ID3D12RootSignature> m_deferredLightingRS;
        rhi::ComPtr<ID3D12RootSignature> m_stormWallRS;
        rhi::ComPtr<ID3D12RootSignature> m_grassRS;
        rhi::ComPtr<ID3D12RootSignature> m_volFogRS;
        rhi::ComPtr<ID3D12RootSignature> m_taaRS;
        rhi::ComPtr<ID3D12RootSignature> m_ssaoRS;
        rhi::ComPtr<ID3D12RootSignature> m_bloomRS;
        rhi::ComPtr<ID3D12RootSignature> m_postProcessRS;
        rhi::ComPtr<ID3D12RootSignature> m_sssRS;
        rhi::ComPtr<ID3D12RootSignature> m_ssrRS;
        rhi::ComPtr<ID3D12RootSignature> m_hairSimRS;
        rhi::ComPtr<ID3D12RootSignature> m_hairRenderRS;
        rhi::ComPtr<ID3D12RootSignature> m_autoExpRS;
        rhi::ComPtr<ID3D12RootSignature> m_bokehDofRS;
        rhi::ComPtr<ID3D12RootSignature> m_refractiveRS;
        rhi::ComPtr<ID3D12RootSignature> m_outlineRS;
        rhi::ComPtr<ID3D12RootSignature> m_hizRS;
        rhi::ComPtr<ID3D12RootSignature> m_gpuCullRS;
        rhi::ComPtr<ID3D12RootSignature> m_cloudNoiseRS;
        rhi::ComPtr<ID3D12RootSignature> m_cloudRS;
        rhi::ComPtr<ID3D12RootSignature> m_windFieldRS;
        rhi::ComPtr<ID3D12RootSignature> m_oceanSimRS;
        rhi::ComPtr<ID3D12RootSignature> m_oceanRS;
        rhi::ComPtr<ID3D12RootSignature> m_vsmReqRS;
        rhi::ComPtr<ID3D12RootSignature> m_vsmPageMarkRS;
        rhi::ComPtr<ID3D12RootSignature> m_vtTileBakeRS;
        rhi::ComPtr<ID3D12RootSignature> m_meshletGBufRS;
        rhi::ComPtr<ID3D12RootSignature> m_atmoLutRS;
        rhi::ComPtr<ID3D12RootSignature> m_froxelRS;
        rhi::ComPtr<ID3D12RootSignature> m_clusterCullRS;
        rhi::ComPtr<ID3D12RootSignature> m_ddgiTraceRS;
        rhi::ComPtr<ID3D12RootSignature> m_ddgiUpdateRS;
        rhi::ComPtr<ID3D12RootSignature> m_grassCullRS;
        rhi::ComPtr<ID3D12RootSignature> m_motionBlurRS;
        rhi::ComPtr<ID3D12RootSignature> m_worldScatterRS;
        rhi::ComPtr<ID3D12RootSignature> m_vrsGenRS;
        rhi::ComPtr<ID3D12RootSignature> m_particleSimRS;
        rhi::ComPtr<ID3D12RootSignature> m_oitCompositeRS;
        rhi::ComPtr<ID3D12RootSignature> m_skinComputeRS;
        rhi::ComPtr<ID3D12RootSignature> m_reflProbeBakeRS;
        rhi::ComPtr<ID3D12RootSignature> m_terrainCdlodCullRS;
        rhi::ComPtr<ID3D12RootSignature> m_terrainCdlodRS;
        rhi::ComPtr<ID3D12RootSignature> m_visClearCullRS;
        rhi::ComPtr<ID3D12RootSignature> m_visRasterRS;
        rhi::ComPtr<ID3D12RootSignature> m_visTileClassifyRS;
        rhi::ComPtr<ID3D12RootSignature> m_visTileShadeRS;
        rhi::ComPtr<ID3D12RootSignature> m_visDepthWriteRS;
        rhi::ComPtr<ID3D12CommandSignature> m_drawIndexedSig;
        rhi::ComPtr<ID3D12CommandSignature> m_drawInstancedSig;
        rhi::ComPtr<ID3D12CommandSignature> m_dispatchSig;

        // Pipeline State Objects
        rhi::ComPtr<ID3D12PipelineState> m_shadowPso;
        rhi::ComPtr<ID3D12PipelineState> m_shadowAlphaTestPso;
        rhi::ComPtr<ID3D12PipelineState> m_pbrSolidPso;
        rhi::ComPtr<ID3D12PipelineState> m_pbrDoubleSidedPso;
        rhi::ComPtr<ID3D12PipelineState> m_gbufSolidPso;
        rhi::ComPtr<ID3D12PipelineState> m_gbufDoubleSidedPso;
        rhi::ComPtr<ID3D12PipelineState> m_outlinePso;
        rhi::ComPtr<ID3D12PipelineState> m_deferredLightingPso;
        rhi::ComPtr<ID3D12PipelineState> m_stormWallPso;
        rhi::ComPtr<ID3D12PipelineState> m_sssHorizPso;
        rhi::ComPtr<ID3D12PipelineState> m_sssVertPso;
        rhi::ComPtr<ID3D12PipelineState> m_hairSimPso;
        rhi::ComPtr<ID3D12PipelineState> m_hairRenderPso;
        rhi::ComPtr<ID3D12PipelineState> m_autoExpHistPso;
        rhi::ComPtr<ID3D12PipelineState> m_autoExpAdaptPso;
        rhi::ComPtr<ID3D12PipelineState> m_bokehDofPso;
        rhi::ComPtr<ID3D12PipelineState> m_refractivePso;
        rhi::ComPtr<ID3D12PipelineState> m_pbrWaterPso;
        rhi::ComPtr<ID3D12PipelineState> m_pbrWireframePso;
        rhi::ComPtr<ID3D12PipelineState> m_skyPso;
        rhi::ComPtr<ID3D12PipelineState> m_particleAdditivePso;
        rhi::ComPtr<ID3D12PipelineState> m_particleAlphaPso;
        rhi::ComPtr<ID3D12PipelineState> m_debugLineDepthPso;
        rhi::ComPtr<ID3D12PipelineState> m_debugLineOverlayPso;
        rhi::ComPtr<ID3D12PipelineState> m_iblBrdfLutPso;
        rhi::ComPtr<ID3D12PipelineState> m_iblEnvMapPso;
        rhi::ComPtr<ID3D12PipelineState> m_rtGiPso;
        rhi::ComPtr<ID3D12PipelineState> m_rtTemporalPso;
        rhi::ComPtr<ID3D12PipelineState> m_rtDenoisePso;
        rhi::ComPtr<ID3D12PipelineState> m_snowTrailPso;
        rhi::ComPtr<ID3D12PipelineState> m_decalPso;
        rhi::ComPtr<ID3D12PipelineState> m_grassPso;
        rhi::ComPtr<ID3D12PipelineState> m_volFogGenPso;
        rhi::ComPtr<ID3D12PipelineState> m_volFogBlurPso;
        rhi::ComPtr<ID3D12PipelineState> m_taaPso;
        rhi::ComPtr<ID3D12PipelineState> m_ssaoGenPso;
        rhi::ComPtr<ID3D12PipelineState> m_ssaoBlurPso;
        rhi::ComPtr<ID3D12PipelineState> m_bloomPrefilterPso;
        rhi::ComPtr<ID3D12PipelineState> m_bloomBlurPso;
        rhi::ComPtr<ID3D12PipelineState> m_bloomDownPso;
        rhi::ComPtr<ID3D12PipelineState> m_bloomUpPso;
        rhi::ComPtr<ID3D12PipelineState> m_postProcessPso;
        rhi::ComPtr<ID3D12PipelineState> m_ssrPso;
        rhi::ComPtr<ID3D12PipelineState> m_hizMip0Pso;
        rhi::ComPtr<ID3D12PipelineState> m_hizDownsamplePso;
        rhi::ComPtr<ID3D12PipelineState> m_gpuCullPso;
        rhi::ComPtr<ID3D12PipelineState> m_gpuCullPass2Pso;
        rhi::ComPtr<ID3D12PipelineState> m_motionTileMaxPso;
        rhi::ComPtr<ID3D12PipelineState> m_motionNeighborMaxPso;
        rhi::ComPtr<ID3D12PipelineState> m_motionBlurGatherPso;
        rhi::ComPtr<ID3D12PipelineState> m_worldScatterPso;
        rhi::ComPtr<ID3D12PipelineState> m_cloudNoiseShapePso;
        rhi::ComPtr<ID3D12PipelineState> m_cloudNoiseDetailPso;
        rhi::ComPtr<ID3D12PipelineState> m_cloudRenderPso;
        rhi::ComPtr<ID3D12PipelineState> m_cloudShadowPso;
        rhi::ComPtr<ID3D12PipelineState> m_windFieldPso;
        rhi::ComPtr<ID3D12PipelineState> m_oceanSpectrumPso;
        rhi::ComPtr<ID3D12PipelineState> m_oceanRipplePso;
        rhi::ComPtr<ID3D12PipelineState> m_oceanFftHPso;
        rhi::ComPtr<ID3D12PipelineState> m_oceanFftVPso;
        rhi::ComPtr<ID3D12PipelineState> m_oceanFftNormalPso;
        rhi::ComPtr<ID3D12PipelineState> m_oceanPso;
        rhi::ComPtr<ID3D12PipelineState> m_meshletGBufSolidPso;
        rhi::ComPtr<ID3D12PipelineState> m_meshletGBufDoubleSidedPso;
        rhi::ComPtr<ID3D12PipelineState> m_atmoTransmittancePso;
        rhi::ComPtr<ID3D12PipelineState> m_atmoSkyViewPso;
        rhi::ComPtr<ID3D12PipelineState> m_atmoAerialPso;
        rhi::ComPtr<ID3D12PipelineState> m_vrsGenPso;
        rhi::ComPtr<ID3D12PipelineState> m_froxelInjectPso;
        rhi::ComPtr<ID3D12PipelineState> m_froxelAccumPso;
        rhi::ComPtr<ID3D12PipelineState> m_clusterCullPso;
        rhi::ComPtr<ID3D12PipelineState> m_ddgiTracePso;
        rhi::ComPtr<ID3D12PipelineState> m_ddgiIrradiancePso;
        rhi::ComPtr<ID3D12PipelineState> m_ddgiDepthPso;
        rhi::ComPtr<ID3D12PipelineState> m_ddgiRelocatePso;
        rhi::ComPtr<ID3D12PipelineState> m_grassCullPso;
        rhi::ComPtr<ID3D12PipelineState> m_particleSimPso;
        rhi::ComPtr<ID3D12PipelineState> m_particleOitPso;
        rhi::ComPtr<ID3D12PipelineState> m_oitCompositePso;
        rhi::ComPtr<ID3D12PipelineState> m_skinComputePso;
        rhi::ComPtr<ID3D12PipelineState> m_reflProbeBakePso;
        rhi::ComPtr<ID3D12PipelineState> m_terrainCdlodResetPso;
        rhi::ComPtr<ID3D12PipelineState> m_terrainCdlodCullPso;
        rhi::ComPtr<ID3D12PipelineState> m_terrainCdlodGbufPso;
        rhi::ComPtr<ID3D12PipelineState> m_terrainCdlodShadowPso;
        rhi::ComPtr<ID3D12PipelineState> m_vsmMarkClearPso;
        rhi::ComPtr<ID3D12PipelineState> m_vsmPageMarkPso;
        rhi::ComPtr<ID3D12PipelineState> m_vtFeedbackClearPso;
        rhi::ComPtr<ID3D12PipelineState> m_vtTileBakePso;
        rhi::ComPtr<ID3D12PipelineState> m_visClearPso;
        rhi::ComPtr<ID3D12PipelineState> m_visClusterCullPso;
        rhi::ComPtr<ID3D12PipelineState> m_visSwRasterPso;
        rhi::ComPtr<ID3D12PipelineState> m_visHwRasterPso;
        rhi::ComPtr<ID3D12PipelineState> m_visTileClassifyPso;
        rhi::ComPtr<ID3D12PipelineState> m_visTileShadePso;
        rhi::ComPtr<ID3D12PipelineState> m_visDepthWritePso;

        // Live-compiled Prism Shader Graph custom PSOs (shaderName -> PSO)
        std::unordered_map<std::string, rhi::ComPtr<ID3D12PipelineState>> m_customMaterialPsos;

        // Pre-Integrated IBL & Render Targets
        rhi::GpuTexture m_brdfLut;
        rhi::GpuTexture m_envMap;
        rhi::GpuTexture m_snowTrailMap;
        rhi::GpuTexture m_shadowMap;
        rhi::GpuTexture m_localShadowAtlas;
        rhi::GpuTexture m_hdrColor;
        rhi::GpuTexture m_opaqueSceneCopy;
        rhi::GpuTexture m_sssScratch;
        rhi::GpuTexture m_gbufAlbedoMetal;
        rhi::GpuTexture m_gbufNormalRough;
        rhi::GpuTexture m_gbufEmissiveAo;
        rhi::GpuTexture m_gbufSurfaceMeta;
        rhi::GpuTexture m_gbufVelocity;
        rhi::GpuTexture m_mainDepth;
        rhi::GpuTexture m_rtGiA;
        rhi::GpuTexture m_rtGiB;
        rhi::GpuTexture m_rtGiHistory;
        rhi::GpuTexture m_rtReflA;
        rhi::GpuTexture m_rtReflB;
        rhi::GpuTexture m_rtReflHistory;
        rhi::GpuTexture m_rtBounceA;
        rhi::GpuTexture m_rtBounceB;
        rhi::GpuTexture m_rtBounceHistory;
        rhi::GpuTexture m_atmoTransmittanceLut;
        rhi::GpuTexture m_atmoSkyViewLut;
        rhi::GpuTexture m_atmoAerialLut;
        rhi::GpuTexture m_vrsImage;
        rhi::GpuTexture m_volFogA;
        rhi::GpuTexture m_volFogB;
        rhi::GpuTexture m_taaHistoryA;
        rhi::GpuTexture m_taaHistoryB;
        rhi::GpuTexture m_ssaoRaw;
        rhi::GpuTexture m_ssaoBlur;
        rhi::GpuTexture m_ssgiRaw;
        rhi::GpuTexture m_ssgiBlur;
        rhi::GpuTexture m_bloomA;
        rhi::GpuTexture m_bloomB;
        rhi::GpuTexture m_ssrTex;
        std::array<rhi::GpuTexture, 5> m_bloomDown;
        std::array<rhi::GpuTexture, 4> m_bloomUp;
        std::array<rhi::GpuTexture, 5> m_hizMips;
        rhi::GpuTexture m_cloudShape3D;
        rhi::GpuTexture m_cloudDetail3D;
        rhi::GpuTexture m_cloudA;
        rhi::GpuTexture m_cloudB;
        rhi::GpuTexture m_cloudShadowMap;
        rhi::GpuTexture m_windFieldMap;
        rhi::GpuTexture m_oceanDispMap;
        rhi::GpuTexture m_oceanNormalMap;
        rhi::GpuTexture m_oceanFftTemp0;
        rhi::GpuTexture m_oceanFftTemp1;
        rhi::GpuTexture m_oceanDispScratch;
        rhi::GpuTexture m_waterRippleA;
        rhi::GpuTexture m_waterRippleB;
        rhi::GpuTexture m_colorLut3D;
        rhi::GpuTexture m_colorLut3DTarget;
        rhi::GpuTexture m_terrainHeightMap;
        rhi::GpuTexture m_motionTileMax;
        rhi::GpuTexture m_motionNeighborMax;
        rhi::GpuTexture m_motionBlurOut;
        rhi::GpuTexture m_froxelRawA;
        rhi::GpuTexture m_froxelRawB;
        rhi::GpuTexture m_froxelIntegrated;
        rhi::GpuTexture m_ddgiRayData;
        std::array<rhi::GpuTexture, 2> m_ddgiIrradiance;
        std::array<rhi::GpuTexture, 2> m_ddgiDepth;
        std::array<rhi::GpuTexture, 2> m_ddgiFarIrradiance;
        std::array<rhi::GpuTexture, 2> m_ddgiFarDepth;
        rhi::GpuTexture m_localReflProbeAtlas;
        rhi::GpuTexture m_oitAccum;
        rhi::GpuTexture m_oitReveal;

        // GPU Instanced Meadow Grass, GPU-Driven Indirect Culling & Hair / Auto-Exposure Buffers
        rhi::ComPtr<ID3D12Resource> m_grassBladeBuffer;
        rhi::ComPtr<ID3D12Resource> m_grassVisibleIdxBuf;
        rhi::ComPtr<ID3D12Resource> m_grassIndirectArgsBuf;
        rhi::ComPtr<ID3D12Resource> m_clusterGridBuf;
        rhi::ComPtr<ID3D12Resource> m_clusterIndicesBuf;
        rhi::ComPtr<ID3D12Resource> m_ddgiProbeOffsetsBuf;
        rhi::ComPtr<ID3D12Resource> m_ddgiFarProbeOffsetsBuf;
        rhi::ComPtr<ID3D12Resource> m_gpuSimParticlesBuf;
        rhi::ComPtr<ID3D12Resource> m_gpuSimInstancesBuf;
        rhi::ComPtr<ID3D12Resource> m_hairParticleBuffer;
        rhi::ComPtr<ID3D12Resource> m_autoExpHistogramBuffer;
        rhi::ComPtr<ID3D12Resource> m_autoExpValueBuffer;
        rhi::ComPtr<ID3D12Resource> m_indirectArgsBuf;
        rhi::ComPtr<ID3D12Resource> m_indirectArgsPass2Buf;
        rhi::ComPtr<ID3D12Resource> m_occludedFlagsBuf;
        rhi::ComPtr<ID3D12Resource> m_scatterInstancesBuf;
        rhi::ComPtr<ID3D12Resource> m_scatterIndirectArgsBuf;
        rhi::ComPtr<ID3D12Resource> m_cullCountersBuf;
        std::array<rhi::ComPtr<ID3D12Resource>, kFramesInFlight> m_cullCountersReadback;
        rhi::ComPtr<ID3D12Resource> m_meshletStatsBuf;
        std::array<rhi::ComPtr<ID3D12Resource>, kFramesInFlight> m_meshletStatsReadback;
        D3D12_RESOURCE_STATES m_meshletStatsState{ D3D12_RESOURCE_STATE_COMMON };
        std::array<bool, kFramesInFlight> m_hasMeshletStatsReadback{};
        bool m_atmoTransmittanceDirty{ true };
        f32  m_lastRayleighScale{ 1.0f };
        f32  m_lastMieScale{ 1.0f };
        D3D12_RESOURCE_STATES m_hairBufferState{ D3D12_RESOURCE_STATE_COMMON };
        D3D12_RESOURCE_STATES m_autoExpHistState{ D3D12_RESOURCE_STATE_COMMON };
        D3D12_RESOURCE_STATES m_autoExpValState{ D3D12_RESOURCE_STATE_COMMON };
        D3D12_RESOURCE_STATES m_indirectArgsState{ D3D12_RESOURCE_STATE_COMMON };
        D3D12_RESOURCE_STATES m_cullCountersState{ D3D12_RESOURCE_STATE_COMMON };
        bool m_hizHistoryValid{ false };
        bool m_cloudNoiseBaked{ false };
        bool m_cloudHistoryValid{ false };
        u32  m_cloudWriteIdx{ 0 };
        Mat4 m_prevCloudViewProj{ Mat4::identity() };
        std::array<bool, kFramesInFlight> m_hasCullReadback{};
        bool m_hairSimInitialized{ false };
        bool m_autoExpSeeded{ false };
        u32 m_grassBladeCount{ 0 };
        bool m_grassBufferDirty{ true };
        bool m_snowTrailClearPending{ true };
        Vec2 m_snowTrailCenterXZ{ 0.0f, 0.0f };

        // TAA & Acheron 14.0 Temporal Reprojection / Volume State
        Mat4 m_prevUnjitteredViewProj{ Mat4::identity() };
        Vec3 m_prevCameraPos{ 0.0f, 0.0f, 0.0f };
        Vec3 m_prevCameraForward{ 0.0f, 0.0f, 1.0f };
        bool m_hasPrevCamera{ false };
        bool m_taaHistoryValid{ false };
        bool m_rtHistoryValid{ false };
        u32  m_taaWriteIdx{ 0 };
        u32  m_froxelWriteIdx{ 0 };
        bool m_froxelHistoryValid{ false };
        u32  m_ddgiWriteIdx{ 0 };
        bool m_ddgiHistoryValid{ false };
        Vec3 m_ddgiGridOrigin{ 0.0f, 0.0f, 0.0f };
        int  m_ddgiScrollX{ 0 };
        int  m_ddgiScrollY{ 0 };
        int  m_ddgiScrollZ{ 0 };

        // Acheron 23.0 — Far DDGI Cascade, Local Reflection Probes & Skinned DXR Position Cache
        u32  m_ddgiFarWriteIdx{ 0 };
        bool m_ddgiFarHistoryValid{ false };
        Vec3 m_ddgiFarGridOrigin{ 0.0f, 0.0f, 0.0f };
        int  m_ddgiFarScrollX{ 0 };
        int  m_ddgiFarScrollY{ 0 };
        int  m_ddgiFarScrollZ{ 0 };
        D3D12_RESOURCE_STATES m_ddgiFarProbeOffsetsState{ D3D12_RESOURCE_STATE_COMMON };
        bool m_reflProbesDirty{ true };
        f32  m_lastReflProbeBakeTime{ -10.0f };
        u32  m_activeReflProbeCount{ 0 };

        struct SkinnedPosSlot
        {
            rhi::ComPtr<ID3D12Resource> buffer;
            u32 vertexCapacity{ 0 };
            D3D12_RESOURCE_STATES state{ D3D12_RESOURCE_STATE_COMMON };
        };
        std::unordered_map<u64, std::array<SkinnedPosSlot, kFramesInFlight>> m_skinnedPosCache;
        ColorGradingPreset m_appliedLutPreset{ ColorGradingPreset::CustomCube };
        ColorGradingPreset m_appliedTargetLutPreset{ ColorGradingPreset::CustomCube };
        u64  m_terrainHeightHash{ 0 };
        Vec4 m_terrainHeightBounds{ 0.0f, 0.0f, 0.0f, 0.0f };

        // Acheron 25.0 — Large-World GPU CDLOD Quadtree Terrain Resources
        rhi::GpuTexture m_terrainSplatMap;
        rhi::ComPtr<ID3D12Resource> m_terrainPatchIB;
        D3D12_INDEX_BUFFER_VIEW     m_terrainPatchIbv{};
        rhi::ComPtr<ID3D12Resource> m_terrainNodesBuf;
        rhi::ComPtr<ID3D12Resource> m_terrainVisiblePatchesBuf;
        rhi::ComPtr<ID3D12Resource> m_terrainShadowPatchesBuf;
        rhi::ComPtr<ID3D12Resource> m_terrainIndirectArgsBuf;
        rhi::ComPtr<ID3D12Resource> m_terrainStatsBuf;
        std::array<rhi::ComPtr<ID3D12Resource>, kFramesInFlight> m_terrainStatsReadback;
        std::array<bool, kFramesInFlight> m_hasTerrainStatsReadback{};
        D3D12_RESOURCE_STATES m_terrainNodesState{ D3D12_RESOURCE_STATE_COMMON };
        D3D12_RESOURCE_STATES m_terrainVisiblePatchesState{ D3D12_RESOURCE_STATE_COMMON };
        D3D12_RESOURCE_STATES m_terrainShadowPatchesState{ D3D12_RESOURCE_STATE_COMMON };
        D3D12_RESOURCE_STATES m_terrainIndirectArgsState{ D3D12_RESOURCE_STATE_COMMON };
        D3D12_RESOURCE_STATES m_terrainStatsState{ D3D12_RESOURCE_STATE_COMMON };
        u32 m_terrainNodeCount{ 0 };
        f32 m_terrainWorldWidth{ 0.0f };
        f32 m_terrainWorldDepth{ 0.0f };

        // Acheron 26.0 — 4-Clipmap Toroidal VSM & 4-Mip Streaming VT Pool State
        static constexpr u32 kVsmClipmaps           = 4u;
        static constexpr u32 kVsmPagesPerAxis       = 16u;
        static constexpr u32 kVsmVirtualPagesPerClip = kVsmPagesPerAxis * kVsmPagesPerAxis; // 256
        static constexpr u32 kVsmTotalVirtualPages  = kVsmClipmaps * kVsmVirtualPagesPerClip; // 1024
        static constexpr u32 kVsmAtlasPagesPerAxis  = 16u;
        static constexpr u32 kVsmPhysicalPoolSize   = kVsmAtlasPagesPerAxis * kVsmAtlasPagesPerAxis; // 256
        static constexpr u32 kVsmPageTexels         = 128u;

        struct VsmVirtualPage
        {
            i32  physSlot{ -1 };
            i32  worldX{ 0 };
            i32  worldY{ 0 };
            bool valid{ false };
            bool dirty{ true };
        };
        struct VsmPhysicalPage
        {
            i32 ownerVirtualIdx{ -1 };
            u64 lastUseTick{ 0 };
        };
        std::array<VsmVirtualPage, kVsmTotalVirtualPages> m_vsmVirtualPages{};
        std::array<VsmPhysicalPage, kVsmPhysicalPoolSize> m_vsmPhysicalPool{};
        std::array<i32, 4> m_vsmPrevOriginX{};
        std::array<i32, 4> m_vsmPrevOriginY{};
        std::array<f32, 4> m_vsmPrevZAnchor{};
        Vec3 m_vsmPrevSunDir{ 0.0f, 0.0f, 0.0f };
        bool m_vsmCacheValid{ false };
        u64  m_vsmTick{ 0 };
        rhi::ComPtr<ID3D12Resource> m_vsmMarkBuf;
        rhi::DescriptorHandle       m_vsmMarkUav{};
        D3D12_RESOURCE_STATES       m_vsmMarkState{ D3D12_RESOURCE_STATE_COMMON };
        std::array<rhi::ComPtr<ID3D12Resource>, kFramesInFlight> m_vsmMarkReadback;
        std::array<bool, kFramesInFlight>                        m_hasVsmMarkReadback{};

        static constexpr u32 kVtMipLevels         = 4u;
        static constexpr u32 kVtTotalVirtualTiles = 5440u; // 64^2 + 32^2 + 16^2 + 8^2
        static constexpr u32 kVtAtlasPagesPerAxis = 16u;
        static constexpr u32 kVtPhysicalPoolSize  = kVtAtlasPagesPerAxis * kVtAtlasPagesPerAxis; // 256
        static constexpr u32 kVtPinnedMip3Count   = 64u; // 8x8 mip-3 root fallback tiles pinned forever

        struct VtVirtualTile
        {
            i32  physSlot{ -1 };
            bool resident{ false };
        };
        struct VtPhysicalSlot
        {
            i32  ownerTileIdx{ -1 };
            u64  lastUseTick{ 0 };
            bool pinned{ false };
        };
        std::vector<VtVirtualTile> m_vtVirtualTiles;
        std::array<VtPhysicalSlot, kVtPhysicalPoolSize> m_vtPhysicalPool{};
        u64  m_vtTick{ 0 };
        bool m_vtCacheValid{ false };
        f32  m_vtBakedSnow{ -1.0f };
        f32  m_vtBakedWaterLevel{ -9999.0f };
        u32  m_vtBakedMatFlags{ 0xFFFFFFFFu };

        // Acheron 27.0 — Visibility Buffer, Tile Compute Shading & SW Micro-Triangle Rasterizer
        static constexpr u32 kMaxVisVisibleClusters = 65536u;
        struct VisMeshSlice
        {
            u32 firstMeshlet{ 0 };
            u32 meshletCount{ 0 };
            u32 vertexBase{ 0 };
        };
        void syncVisGeometryPool(const std::vector<const Mesh*>& meshesNeeded);
        std::unordered_map<const Mesh*, VisMeshSlice> m_visMeshMap;
        std::vector<const Mesh*> m_visMeshOrder;
        rhi::GpuBuffer m_visVertexPool;
        rhi::GpuBuffer m_visMeshletPool;
        rhi::GpuBuffer m_visMeshletCullPool;
        rhi::GpuBuffer m_visMeshletVertPool;
        rhi::GpuBuffer m_visMeshletTriPool;
        rhi::ComPtr<ID3D12Resource> m_visBuffer;
        rhi::ComPtr<ID3D12Resource> m_visActiveTilesBuf;
        rhi::ComPtr<ID3D12Resource> m_visVisibleClustersBuf;
        rhi::ComPtr<ID3D12Resource> m_visSwClusterListBuf;
        rhi::ComPtr<ID3D12Resource> m_visHwClusterListBuf;
        rhi::ComPtr<ID3D12Resource> m_visIndirectArgsBuf;
        rhi::ComPtr<ID3D12Resource> m_visStatsBuf;
        std::array<rhi::ComPtr<ID3D12Resource>, kFramesInFlight> m_visStatsReadback;
        std::array<bool, kFramesInFlight>                        m_hasVisStatsReadback{};
        D3D12_RESOURCE_STATES m_visBufferState{ D3D12_RESOURCE_STATE_COMMON };
        D3D12_RESOURCE_STATES m_visActiveTilesState{ D3D12_RESOURCE_STATE_COMMON };
        D3D12_RESOURCE_STATES m_visVisibleClustersState{ D3D12_RESOURCE_STATE_COMMON };
        D3D12_RESOURCE_STATES m_visSwClusterListState{ D3D12_RESOURCE_STATE_COMMON };
        D3D12_RESOURCE_STATES m_visHwClusterListState{ D3D12_RESOURCE_STATE_COMMON };
        D3D12_RESOURCE_STATES m_visIndirectArgsState{ D3D12_RESOURCE_STATE_COMMON };
        D3D12_RESOURCE_STATES m_visStatsState{ D3D12_RESOURCE_STATE_COMMON };
        u32  m_waterRippleWriteIdx{ 0 };
        bool m_waterRippleSeeded{ false };
        Vec2 m_prevWaterRippleCenter{ 0.0f, 0.0f };
        Vec2 m_prevWaterRipplePlayerXZ{ 0.0f, 0.0f };
        D3D12_RESOURCE_STATES m_clusterGridState{ D3D12_RESOURCE_STATE_COMMON };
        D3D12_RESOURCE_STATES m_clusterIndicesState{ D3D12_RESOURCE_STATE_COMMON };
        D3D12_RESOURCE_STATES m_ddgiProbeOffsetsState{ D3D12_RESOURCE_STATE_COMMON };
        D3D12_RESOURCE_STATES m_gpuSimParticlesState{ D3D12_RESOURCE_STATE_COMMON };
        D3D12_RESOURCE_STATES m_gpuSimInstancesState{ D3D12_RESOURCE_STATE_COMMON };
        bool m_gpuParticlesSeeded{ false };
        D3D12_RESOURCE_STATES m_grassVisibleIdxState{ D3D12_RESOURCE_STATE_COMMON };
        D3D12_RESOURCE_STATES m_grassIndirectArgsState{ D3D12_RESOURCE_STATE_COMMON };
        D3D12_RESOURCE_STATES m_indirectArgsPass2State{ D3D12_RESOURCE_STATE_COMMON };
        D3D12_RESOURCE_STATES m_occludedFlagsState{ D3D12_RESOURCE_STATE_COMMON };
        D3D12_RESOURCE_STATES m_scatterInstancesState{ D3D12_RESOURCE_STATE_COMMON };
        D3D12_RESOURCE_STATES m_scatterIndirectArgsState{ D3D12_RESOURCE_STATE_COMMON };
        std::unordered_map<u64, Mat4> m_prevEntityWorlds;
        std::unordered_map<u64, Mat4> m_curEntityWorlds;

        // Persistent zero-allocation per-frame scratch buffers
        std::vector<DrawItem> m_opaqueItems;
        std::vector<DrawItem> m_waterItems;
        std::vector<DrawItem> m_refractiveItems;
        std::vector<GpuInstanceData> m_gpuInstances;
        std::vector<InstancedBatch> m_instancedBatches;
        std::vector<rhi::RtInstanceInput> m_rtInstances;
        std::vector<GpuRtMaterialData> m_rtMaterials;
        std::vector<GpuLightData> m_gpuLights;
        std::vector<LocalShadowTileData> m_localShadowTiles;
        std::vector<GpuParticleInstance> m_addParticles;
        std::vector<GpuParticleInstance> m_alphaParticles;

        // IBL & RenderScale dirty tracking
        f32  m_appliedRenderScale{ 1.0f };
        bool m_brdfLutDirty{ true };
        bool m_envMapDirty{ true };
        f32  m_lastEnvUpdateTime{ -10.0f };
        Vec3 m_lastSunDir{ 0.0f, 0.0f, 0.0f };
        f32  m_lastCloudCov{ -1.0f };

        RenderSettings m_settings{};
        RenderStats m_stats{};
        u32 m_frameIndex{ 0 };
    };
}
