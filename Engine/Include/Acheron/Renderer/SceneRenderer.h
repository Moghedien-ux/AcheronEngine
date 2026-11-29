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
        Lit            = 0,
        Albedo         = 1,
        Normals        = 2,
        Roughness      = 3,
        Metallic       = 4,
        Shadows        = 5,
        ShadowCascades = 6,
        SSAO           = 7,
        DxrtShadows    = 8,
        DxrtAO         = 9,
        DxrtSkyBounce  = 10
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
        f32  rtShadowSoftness{ 0.032f };
        f32  rtShadowStrength{ 0.65f };
        f32  rtAoRadius{ 4.2f };
        f32  rtAoStrength{ 0.78f };
        f32  rtBounceStrength{ 0.30f };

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
        bool dxrSupported{ false };
        bool dxrActive{ false };
        u64 uploadRingUsedBytes{ 0 };
    };

    class SceneRenderer final : NonCopyable
    {
    public:
        static constexpr u32 kShadowMapSize = 2048; // 2x2 Atlas -> 4 x 1024x1024 Cascades

        SceneRenderer(rhi::D3D12Device& device, rhi::D3D12SwapChain& swapChain);
        ~SceneRenderer();

        void onResize(u32 width, u32 height);
        bool reloadShaders();
        void invalidateEnvironmentIbl() noexcept { m_envMapDirty = true; }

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
        rhi::ComPtr<ID3D12RootSignature> m_ssaoRS;
        rhi::ComPtr<ID3D12RootSignature> m_bloomRS;
        rhi::ComPtr<ID3D12RootSignature> m_postProcessRS;

        // Pipeline State Objects
        rhi::ComPtr<ID3D12PipelineState> m_shadowPso;
        rhi::ComPtr<ID3D12PipelineState> m_pbrSolidPso;
        rhi::ComPtr<ID3D12PipelineState> m_pbrDoubleSidedPso;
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
        rhi::GpuTexture m_shadowMap;
        rhi::GpuTexture m_hdrColor;
        rhi::GpuTexture m_mainDepth;
        rhi::GpuTexture m_rtGiA;
        rhi::GpuTexture m_rtGiB;
        rhi::GpuTexture m_ssaoRaw;
        rhi::GpuTexture m_ssaoBlur;
        rhi::GpuTexture m_bloomA;
        rhi::GpuTexture m_bloomB;

        // Persistent zero-allocation per-frame scratch buffers
        std::vector<DrawItem> m_opaqueItems;
        std::vector<DrawItem> m_waterItems;
        std::vector<rhi::RtInstanceInput> m_rtInstances;
        std::vector<GpuLightData> m_gpuLights;
        std::vector<GpuParticleInstance> m_addParticles;
        std::vector<GpuParticleInstance> m_alphaParticles;

        // IBL dirty tracking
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
