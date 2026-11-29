#pragma once

#include <Acheron/Assets/AssetManager.h>
#include <Acheron/Core/Types.h>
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
        DxrtReflections = 12
    };

    struct RenderSettings
    {
        f32 exposure{ 1.06f };
        f32 bloomThreshold{ 1.15f };
        f32 bloomSoftKnee{ 0.55f };
        f32 bloomIntensity{ 0.34f };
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
        f32  renderScale{ 1.0f }; // 1.0 = Native, 0.85 = Ultra Quality, 0.75 = Quality, 0.67 = Balanced

        // Compute GTAO (Screen-Space Ambient Occlusion)
        bool ssaoEnabled{ true };
        f32 ssaoRadius{ 1.35f };
        f32 ssaoIntensity{ 0.62f };
        f32 ssaoBias{ 0.08f };

        // Volumetric Sun Shafts, Bokeh DoF & Contrast-Adaptive Sharpening (CAS)
        bool godRaysEnabled{ true };
        f32 godRayIntensity{ 0.42f };
        f32 dofStrength{ 0.0f };
        f32 dofFocusDepth{ 0.96f };
        f32 colorTemperature{ 0.08f };
        f32 casSharpening{ 0.40f };

        TonemapMode tonemapMode{ TonemapMode::ACES };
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
        }
        void invalidateGrassField() noexcept { m_grassBufferDirty = true; }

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

    private:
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
            f32  cameraDistSq{ 0.0f };   // Front-to-back Early-Z depth sorting key!
        };

        struct alignas(16) GpuInstanceData
        {
            Mat4 world;
            Mat4 normalMatrix;
            Vec4 colorTint;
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
            f32  minCamDistSq{ 0.0f };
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

        void createRootSignatures();
        bool compilePipelines();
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
        rhi::ComPtr<ID3D12RootSignature> m_hairSimRS;
        rhi::ComPtr<ID3D12RootSignature> m_hairRenderRS;
        rhi::ComPtr<ID3D12RootSignature> m_autoExpRS;
        rhi::ComPtr<ID3D12RootSignature> m_bokehDofRS;
        rhi::ComPtr<ID3D12RootSignature> m_refractiveRS;
        rhi::ComPtr<ID3D12RootSignature> m_outlineRS;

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
        rhi::ComPtr<ID3D12PipelineState> m_postProcessPso;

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
        rhi::GpuTexture m_mainDepth;
        rhi::GpuTexture m_rtGiA;
        rhi::GpuTexture m_rtGiB;
        rhi::GpuTexture m_rtReflA;
        rhi::GpuTexture m_rtReflB;
        rhi::GpuTexture m_volFogA;
        rhi::GpuTexture m_volFogB;
        rhi::GpuTexture m_taaHistoryA;
        rhi::GpuTexture m_taaHistoryB;
        rhi::GpuTexture m_ssaoRaw;
        rhi::GpuTexture m_ssaoBlur;
        rhi::GpuTexture m_bloomA;
        rhi::GpuTexture m_bloomB;

        // GPU Instanced Meadow Grass & Acheron 9.0 GPU Hair / Auto-Exposure Buffers
        rhi::ComPtr<ID3D12Resource> m_grassBladeBuffer;
        rhi::ComPtr<ID3D12Resource> m_hairParticleBuffer;
        rhi::ComPtr<ID3D12Resource> m_autoExpHistogramBuffer;
        rhi::ComPtr<ID3D12Resource> m_autoExpValueBuffer;
        D3D12_RESOURCE_STATES m_hairBufferState{ D3D12_RESOURCE_STATE_COMMON };
        D3D12_RESOURCE_STATES m_autoExpHistState{ D3D12_RESOURCE_STATE_COMMON };
        D3D12_RESOURCE_STATES m_autoExpValState{ D3D12_RESOURCE_STATE_COMMON };
        bool m_hairSimInitialized{ false };
        bool m_autoExpSeeded{ false };
        u32 m_grassBladeCount{ 0 };
        bool m_grassBufferDirty{ true };
        bool m_snowTrailClearPending{ true };
        Vec2 m_snowTrailCenterXZ{ 0.0f, 0.0f };

        // TAA Temporal Reprojection State
        Mat4 m_prevUnjitteredViewProj{ Mat4::identity() };
        bool m_taaHistoryValid{ false };
        u32  m_taaWriteIdx{ 0 };

        // Persistent zero-allocation per-frame scratch buffers
        std::vector<DrawItem> m_opaqueItems;
        std::vector<DrawItem> m_waterItems;
        std::vector<DrawItem> m_refractiveItems;
        std::vector<GpuInstanceData> m_gpuInstances;
        std::vector<InstancedBatch> m_instancedBatches;
        std::vector<rhi::RtInstanceInput> m_rtInstances;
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
