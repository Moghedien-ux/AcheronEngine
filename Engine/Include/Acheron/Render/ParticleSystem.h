#pragma once
// =====================================================================================
// ParticleSystem — 100% GPU compute simulation (emission, bursts, gravity, drag, 3D
// tiled divergence-free curl noise & vortex forces, previous-frame depth-buffer
// collisions, GPU event append queues, alive-list compaction, live GPU AABB bounds),
// GPU top-N particle light selection (no readback, rank-faded), order-independent
// froxel volumetric fog splatting (T14.1), and ExecuteIndirect lit/soft-depth
// billboard, flipbook (motion-vector blended), ribbon/trail, and mesh rendering
// into HDR SceneColor (T14.1 + T14.2).
// =====================================================================================

#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Gfx/RenderGraph.h>
#include <Acheron/World/Scene.h>
#include <array>
#include <deque>
#include <string>
#include <unordered_map>
#include <vector>

namespace acheron::content { class AssetDatabase; }
namespace acheron::vfx { struct Program; }

namespace acheron::render
{
    namespace detail { struct WorldViewCB; }

    struct ParticleStats
    {
        u32 emitters{ 0 };
        u32 maxParticles{ 0 };
        bool litActive{ false };
        bool fogCouplingActive{ false };
        bool featuresActive{ false };
        u32 ribbonEmitters{ 0 };
        u32 meshEmitters{ 0 };
        u32 lightSlots{ 0 };
        u32 effectLayers{ 0 };  // T25.5
    };

    // Lighting & scene resources read by the lit particle / ribbon / mesh render passes.
    struct ParticleLightingInputs
    {
        gfx::RGTexture shadowAtlas{};
        gfx::RGTexture vsmPool{};
        gfx::RGBuffer  vsmTable{};
        gfx::RGBuffer  vsmTags{};
        gfx::RGTexture ddgiIrr{};
        gfx::RGTexture ddgiVis{};
        gfx::RGBuffer  ddgiProbe{};
        gfx::RGBuffer  clusterGrid{};
        gfx::RGBuffer  clusterList{};
        gfx::RGTexture fogVolume{};
        gfx::RGTexture aerial{};
        gfx::RGTexture skyEnv{};
        gfx::RGBuffer  skySh{};
        gfx::RGTexture skyEnvPrev{};
        gfx::RGBuffer  skyShPrev{};
        gfx::RGTexture cloudShadow{};
        gfx::RGTexture cloudShadowFar{};
        gfx::RGTexture wetMask{};  // T12.4 underwater wet-pixel mask
        gfx::RGBuffer  vertices{}; // T14.2 mesh particles
        gfx::RGBuffer  indices{};  // T14.2 mesh particles
    };

    // Inputs for Stage 1 simulation (runs before LightGrid, Light Clusters, and FogMedia).
    struct ParticleSimInputs
    {
        content::AssetDatabase* assets{ nullptr };
        gfx::RGTexture prevDepth{};      // previous frame's reversed-Z render-res depth (invalid if none)
        u32 prevDepthWidth{ 0 };
        u32 prevDepthHeight{ 0 };
        Mat4 prevInvViewProj{};          // maps last-frame (ndc.xy, depth, 1) -> current-origin world space
        u32 srcLightSrv{ kInvalidIndex };// CPU-uploaded scene lights + emissive triangles SRV
        u32 sceneLocalLightCount{ 0 };   // scene local lights [0 .. sceneLocalLightCount)
        u32 particleLightSlots{ 0 };     // reserved GPU particle light slots [sceneLocal .. +slots)
        u32 totalLightCount{ 0 };        // scene local + particle slots + emissive triangles
        bool simulate{ true };
        bool deterministic{ false };
        bool rivers{ false };
        bool litParticles{ true };
        bool particleFog{ true };
        bool fogEnabled{ false };
        bool particleFeatures{ true };
    };

    // Per-view output of addSimPasses(), consumed by LightGrid / LightClusters (particle lights),
    // AtmosphereRenderer (fog + smoke shadows), and ParticleSystem::addRenderPasses().
    struct ParticleFrame
    {
        struct JobRef
        {
            gfx::RGBuffer particles{}, aliveList{}, drawArgs{};
            gfx::RGBuffer trailBuf{};        // T14.2: ParticleTrail ring samples
            gfx::RGBuffer look{};            // T25.5: how each particle of an effect is drawn
            u32 cbData[116]{};               // opaque copy of ParticleCB (464 B)
            bool needInit{ false };
            bool additive{ true };
            bool fogCoupled{ false };
            bool isTrail{ false };
            bool isMesh{ false };
            bool emitLights{ false };
        };

        struct RibbonJobRef
        {
            u32 sampleSrv{ kInvalidIndex };
            u32 sampleCount{ 0 };
            u32 cbData[116]{};               // opaque copy of ParticleCB (464 B)
            bool additive{ true };
            bool fogCoupled{ false };
        };

        std::vector<JobRef> jobs;
        std::vector<RibbonJobRef> ribbonJobs;
        gfx::RGBuffer fogGrid{};             // 80x45x32 x 32 B fixed-point particle froxel accumulation buffer
        gfx::RGBuffer emitterBounds{};       // 64 x 32 B live GPU bounds per emitter (indices 0..smokeShadowCount-1 = smoke casters)
        gfx::RGBuffer combinedLights{};      // T14.2: scene lights + GPU-selected top-N particle lights (valid when lightSlots > 0)
        u32 smokeShadowCount{ 0 };
        u32 particleLightSlots{ 0 };
        bool litParticles{ false };
        bool particleFog{ false };
        bool particleFeatures{ false };
    };

    class ParticleSystem : NonCopyable
    {
    public:
        static constexpr u32 kPartFogX = 80, kPartFogY = 45, kPartFogZ = 32;
        static constexpr u32 kMaxBoundsEmitters = 64;
        static constexpr u32 kMaxSmokeShadowCasters = 8;
        static constexpr u32 kMaxParticleLights = 64;
        static constexpr u32 kMaxEventsPerEmitter = 1024;
        static constexpr u32 kTrailSamples = 16;
        static constexpr u32 kCurlNoiseDim = 32;
        static constexpr u32 kFlipbookGrid = 8;
        static constexpr u32 kFlipbookTilePx = 64;

        explicit ParticleSystem(gfx::GfxDevice& device);
        ~ParticleSystem();

        // Query helpers so WorldRenderer allocates/schedules zero extra work when unused.
        [[nodiscard]] bool hasFogInjectingEmitters(world::Scene& scene, bool rivers) const;
        [[nodiscard]] bool hasCollidingEmitters(world::Scene& scene) const;
        [[nodiscard]] bool hasLightEmittingEmitters(world::Scene& scene) const;

        // Reserves/returns this frame slot's persistent combined light buffer (scene + GPU particle lights)
        // so WorldRenderer can bind its SRV in WorldViewCB before declaring any render-graph passes.
        struct CombinedLightBuffer { gfx::BufferHandle handle{}; u32 srv{ kInvalidIndex }; };
        CombinedLightBuffer prepareCombinedLightBuffer(u32 totalLightCount);

        // Stage 1 (early in frame, before LightGrid, Light Clusters, and Volumetric Fog Media):
        // simulates all emitters on GPU (collisions, 3D curl/vortex, events, trails, bounds),
        // selects top-N particle lights into combinedLights, and splats fog-coupled particles.
        ParticleFrame addSimPasses(gfx::RenderGraph& graph, world::Scene& scene, const DVec3& renderOrigin, f32 dt,
                                   const detail::WorldViewCB& viewCb, const ParticleSimInputs& in);

        // Stage 2 (after Atmosphere + Fog Apply & Translucent Forward, before TAA): draws lit or
        // unlit billboards/flipbooks, sword/particle ribbons, and GPU-indirect mesh particles with
        // soft depth fade, reactive mask, optional WBOIT, and underwater discard.
        void addRenderPasses(gfx::RenderGraph& graph, const ParticleFrame& frame, const detail::WorldViewCB& viewCb,
                             const ParticleLightingInputs& lighting, u32 width, u32 height,
                             gfx::RGTexture sceneColor, gfx::RGTexture sceneDepth, bool oit = false,
                             gfx::RGTexture* reactiveMask = nullptr);

        [[nodiscard]] const ParticleStats& stats() const noexcept { return m_stats; }

        // T25.5: what is wrong with the shader of an effect layer, if it does not compile (its own code). Compiles again: for the editor.
        [[nodiscard]] std::string effectError(const vfx::Program& program);
        [[nodiscard]] std::string compileNow(const vfx::Program& program);  // waits; the error, or nothing
        [[nodiscard]] bool effectReady(const vfx::Program& program);

        // CPU self-tests for --selftest: ribbon order & arc-length subdivision, 3D curl noise
        // zero divergence, and flipbook atlas frame math.
        static bool runSelfTests(std::string& report);

    private:
        struct EmitterGpu
        {
            gfx::BufferHandle particles{};
            gfx::BufferHandle aliveList{};
            gfx::BufferHandle drawArgs{};
            gfx::BufferHandle trailBuf{};
            gfx::BufferHandle look{};
            std::array<gfx::BufferHandle, 2> eventQueue{};
            u32 eventPing{ 0 };
            u32 capacity{ 0 };
            bool hasTrail{ false };
            bool hasEvents{ false };
            bool initialized{ false };
            u64 lastFrame{ 0 };
            DVec3 origin{};  // T10.1: render origin the stored positions are relative to
        };

        struct RibbonSampleCpu
        {
            DVec3 pos;       // world-space midpoint (or emitter pos)
            Vec3  sideVec;   // half-blade vector (fixed mode) or smoothed tangent (camera-facing)
            f32   age{ 0.0f };
            f32   arcLen{ 0.0f };
        };

        struct RibbonState
        {
            std::deque<RibbonSampleCpu> samples;
            DVec3 prevPos{};
            Vec3  prevUp{ 0, 1, 0 };
            Vec3  prevVel{};
            f32   totalArcLen{ 0.0f };
            bool  hasPrev{ false };
            u64   lastFrame{ 0 };
        };

        EmitterGpu& ensureEmitter(u64 key, u32 capacity, bool needTrail, bool needEvents, bool needLook = false);
        gfx::PipelineHandle programOf(const vfx::Program& program);
        void prepareEffects(const content::AssetDatabase& assets);
        void createProceduralResources();

        gfx::GfxDevice& m_device;
        gfx::PipelineHandle m_initPso, m_clearArgsPso, m_simPso, m_deadCountPso;
        gfx::PipelineHandle m_eventClearPso;
        gfx::PipelineHandle m_lightClearPso, m_lightGatherPso, m_lightCopyPso, m_lightSelectPso;
        gfx::PipelineHandle m_fogClearPso, m_fogSplatPso, m_ribbonFogSplatPso;
        gfx::PipelineHandle m_renderAdditive, m_renderAlpha, m_renderOit, m_oitResolve;
        gfx::PipelineHandle m_ribbonAdditive, m_ribbonAlpha;
        gfx::PipelineHandle m_meshOpaque, m_meshAdditive, m_meshAlpha;
        gfx::BufferHandle m_deadCounts{};
        std::array<gfx::BufferHandle, gfx::kMaxFramesInFlight> m_combinedLights{};
        std::array<u32, gfx::kMaxFramesInFlight> m_combinedLightCaps{};
        gfx::TextureHandle m_curlNoiseTex{};
        gfx::TextureHandle m_flipbookSmokeTex{};
        gfx::TextureHandle m_flipbookSmokeMvTex{};
        std::unordered_map<u64, EmitterGpu> m_emitters;
        std::unordered_map<u64, RibbonState> m_ribbons;
        std::unordered_map<u64, gfx::PipelineHandle> m_programs;  // T25.5: by the hash of their code
        u64 m_preparedEffects{ 0 };
        std::vector<Vec4> m_values;  // kept: no allocation per frame
        ParticleStats m_stats{};
    };
}
