#pragma once
// Internal to the world renderer: physical atmosphere (Hillaire 2020 LUTs), sky capture +
// SH sky light, aerial perspective, froxel volumetric fog, GTAO and the volumetric cloud
// layer (Phase 5).
#include "WorldViewConstants.h"
#include <Acheron/Gfx/RenderGraph.h>
#include <Acheron/World/Components.h>
#include <array>
#include <memory>
#include <unordered_map>

namespace acheron::render::detail
{
    // Render-graph handles of this frame's atmosphere resources (latest versions).
    struct AtmosphereFrame
    {
        gfx::RGTexture transmittance{}, multiScatter{}, skyEnv{}, skyEnvPrev{}, skyView{}, aerial{};
        gfx::RGBuffer skySh{}, skyShPrev{};
        // cloud layer (this frame; shared by every view): noise volumes, weather and the sun shadow map
        gfx::RGTexture cloudShape{}, cloudDetail{}, cloudWeather{}, cloudShadow{}, cloudShadowFar{};
        gfx::RGTexture cirrus{};  // T7.3: 2D cirrus noise (generated once)

        // Declares the reads every pass that calls SkyColor / SkyIrradiance / DiffuseAmbient or
        // shades the sun (CloudShadow) needs.
        void readSky(gfx::RGBuilder& b) const
        {
            if (skyEnv.isValid()) b.read(skyEnv);
            if (skySh.isValid()) b.read(skySh);
            if (skyEnvPrev.isValid()) b.read(skyEnvPrev);
            if (skyShPrev.isValid()) b.read(skyShPrev);
            if (cloudShadow.isValid()) b.read(cloudShadow);
            if (cloudShadowFar.isValid()) b.read(cloudShadowFar);
            if (cirrus.isValid()) b.read(cirrus);
        }
        // Reads of passes that march the cloud layer.
        void readClouds(gfx::RGBuilder& b) const
        {
            if (cloudShape.isValid()) b.read(cloudShape);
            if (cloudDetail.isValid()) b.read(cloudDetail);
            if (cloudWeather.isValid()) b.read(cloudWeather);
        }
    };

    // What the fog injection pass samples (any may be invalid).
    struct FogInputs
    {
        gfx::RGTexture atlas{}, vsmPool{}, ddgiIrr{}, ddgiVis{};
        gfx::RGBuffer clusterGrid{}, clusterList{}, vsmTable{}, vsmTags{}, ddgiProbe{};
        gfx::RGBuffer particleFog{};      // T14.1: 80x45x32 x 32 B fixed-point particle froxel buffer
        gfx::RGBuffer smokeBounds{};      // T14.1: live GPU AABBs of smoke shadow casters
        u32 smokeShadowCount{ 0 };        // T14.1: number of smoke shadow casters in smokeBounds[0..N)
    };

    // The cloud layer as the apply pass composites it (half resolution; invalid when off).
    struct CloudOutput
    {
        gfx::RGTexture color{}, depth{};
    };

    struct AtmosphereStats
    {
        bool physicalSky{ false };
        bool volumetricFog{ false };
        bool aerialPerspective{ false };
        bool clouds{ false };
        bool cirrus{ false };
        u32 fogDims[3]{};
        u32 cloudDims[2]{};
        u64 lutBuilds{ 0 }, skyCaptures{ 0 };
    };

    class AtmosphereRenderer : NonCopyable
    {
    public:
        static constexpr u32 kFogGrids[5][3] = { { 96, 54, 48 }, { 128, 72, 64 }, { 160, 90, 64 }, { 192, 108, 96 }, { 240, 136, 128 } };
        // T15.3: RenderSettings::fogQuality; the history starts over when it changes.
        void setFogQuality(u32 quality) noexcept { m_fogGrid = kFogGrids[quality < 5 ? quality : 4]; }
        static constexpr u32 kSkyEnvSize = 128, kSkyEnvMips = 6;
        static constexpr f32 kSkyBlendSeconds = 0.5f; // T7.1: old->new sky capture crossfade
        static constexpr u32 kCloudShapeSize = 128, kCloudDetailSize = 32, kCloudWeatherSize = 256, kCloudShadowSize = 256;
        static constexpr f32 kCloudWeatherTile = 40000.0f;  // metres; the shape (5 km) and detail (625 m) tiles divide it
        static constexpr f32 kCloudShadowExtent = 16000.0f; // metres covered by the cloud shadow map
        static constexpr f32 kCloudShadowFarExtent = 64000.0f; // T7.4: metres covered by the far cascade (same 256^2)
        static constexpr u32 kCloudShadowFarInterval = 8;      // T7.4: far map re-traced every N frames
        static constexpr f32 kCloudMaxDistance = 50000.0f;  // metres: clouds fade out towards this distance
        static constexpr u32 kFogNoiseSize = 64;             // T7.9 fog density noise (R8, tiling, 36 m per tile)
        static constexpr u32 kCirrusSize = 1024, kCirrusMips = 8;             // T7.3 cirrus noise texture (RGBA8, tiling)
        static constexpr f32 kCirrusTileKm = 48.0f;          // km of cirrus layer covered by one texture tile
        static constexpr f32 kCirrusAltitudeKm = 9.0f;       // layer height above the ground

        explicit AtmosphereRenderer(gfx::GfxDevice& device);
        ~AtmosphereRenderer();

        // Fills the atmosphere / fog fields of the view constants. Returns the sun colour as it
        // reaches the camera (top-of-atmosphere illuminance x transmittance) when the physical
        // sky is on, else `sunIlluminance` unchanged.
        // The first view of a frame with clouds on places the cloud shadow map (around its camera);
        // later views use the same map.
        Vec3 setupView(WorldViewCB& cb, const world::EnvironmentComponent& env, bool atmosphere, bool fog, bool clouds, bool cirrus, bool hasSun,
                       const Vec3& sunDir, const Vec3& sunIlluminance, const Vec3& cameraPos, const DVec3& renderOrigin, f32 cameraTime, u32 viewportId,
                       bool perspective, bool cameraCut, bool hasParticleFog = false);

        // LUTs (when parameters change), cloud noise (once) and the cloud shadow map (once per
        // frame), sky capture + SH (primary view, when the sun, the atmosphere or the clouds
        // change), sky-view LUT (graphics queue) and the aerial perspective volume (per view,
        // async compute).
        AtmosphereFrame addSkyPasses(gfx::RenderGraph& graph, const WorldViewCB& cb, bool isPrimary, u32 viewportId);

        // Volumetric fog in two steps:
        //  1. media: density, local lights and ambient (needs clusters + DDGI only). Graphics queue:
        //     on async it starves the small dependent GPU-culling dispatches it overlaps.
        //  2. inject + integrate: adds the shadowed sun, temporal reprojection, front-to-back
        //     integration. Async compute queue; declare it once the shadow maps exist so it
        //     overlaps GTAO, reflections and the material resolve.
        // Both return invalid handles when fog is off this frame.
        gfx::RGTexture addFogMediaPass(gfx::RenderGraph& graph, const WorldViewCB& cb, const AtmosphereFrame& frame, const FogInputs& in,
                                       u32 viewportId);
        gfx::RGTexture addFogPasses(gfx::RenderGraph& graph, const WorldViewCB& cb, gfx::RGTexture media, const FogInputs& in, u32 viewportId);

        // Cloud layer for one view at half render resolution: ray march + temporal reprojection,
        // async compute. Needs the scene depth (blocks hidden by near geometry skip the march).
        CloudOutput addCloudPasses(gfx::RenderGraph& graph, const WorldViewCB& cb, const AtmosphereFrame& frame, gfx::RGTexture depth,
                                   u32 viewportId);

        // Sky background, aerial perspective, clouds and fog on the render-resolution scene colour.
        // Returns the new colour handle.
        gfx::RGTexture addApplyPasses(gfx::RenderGraph& graph, const WorldViewCB& cb, const AtmosphereFrame& frame, gfx::RGTexture color,
                                      gfx::RGTexture depth, gfx::RGTexture fog, const CloudOutput& clouds = {}, gfx::RGTexture wet = {},
                                      const FogInputs* smokeIn = nullptr);

        // T20.1: shafts of sunlight between shadows (GodRays.hlsl), added to the scene colour after the fog. Returns the new colour handle.
        gfx::RGTexture addGodRayPasses(gfx::RenderGraph& graph, const WorldViewCB& cb, gfx::RGTexture color, gfx::RGTexture depth, gfx::RGTexture fog,
                                       gfx::RGTexture wet, const FogInputs& in, u32 viewportId, f32 density, f32 range, bool cameraCut);

        // GTAO (depth-only) -> R8 texture at render resolution. Graphics queue: the resolve needs it
        // right away, and an early cross-queue join costs more than the overlap gains. Invalid if
        // the pipeline is missing.
        gfx::RGTexture addGtaoPasses(gfx::RenderGraph& graph, const WorldViewCB& cb, gfx::RGTexture depth, u32 width, u32 height, bool bentNormals);
        // T9.2 screen-space sun contact shadow (depth-only) -> R8 at half render resolution (1 = lit),
        // bilinearly upsampled in the resolve. Invalid if no pipeline.
        gfx::RGTexture addContactShadowPass(gfx::RenderGraph& graph, const WorldViewCB& cb, gfx::RGTexture depth, u32 width, u32 height);

        // T7.4 RenderSettings::cloudShadowFar: the 64 km far cloud shadow cascade (call before setupView)
        void setCloudShadowFar(bool on) noexcept { m_cloudShadowFarOn = on; }
        // T7.5: queue of all async atmosphere passes (aerial, fog, clouds); false = graphics, for
        // mostly-sky views where the cross-queue join costs more than the overlap gains
        void setAsync(bool on) noexcept { m_async = on; }
        // T17.4: update half the froxel fog per frame (alternating slices), the rest from the
        // reprojected history. Off = every froxel every frame.
        void setFogAmortize(bool on) noexcept { m_fogAmortize = on; }
        // T7.9: bindless SRV of the 64^3 R8 tiling fog noise (generated by the first media pass), or kInvalidIndex
        [[nodiscard]] u32 fogNoiseSrv() const;
        [[nodiscard]] const AtmosphereStats& stats() const noexcept { return m_stats; }
        void beginFrame()
        {
            m_stats = { .lutBuilds = m_stats.lutBuilds, .skyCaptures = m_stats.skyCaptures };
            m_frameClouds = {};
            m_frameCirrus = {};
            m_frameFogNoise = {};
            m_cloudShadowPlaced = false;
        }

    private:
        const u32* m_fogGrid{ kFogGrids[2] };
        [[nodiscard]] u32 fogLocal(u32 axis) const noexcept { return (m_fogGrid[axis] + 1) / 2; }  // T9.1: grid of FogLocalShadowCS
        struct ViewState
        {
            gfx::TextureHandle skyView{}, aerial{};
            std::array<gfx::TextureHandle, 2> fog{};
            u32 fogIndex{ 0 };
            bool fogValid{ false };
            u32 fogGridX{ 0 };
            u32 frame{ 0 };
            f32 fogJitter{ 0.0f };  // this frame's slice jitter (media and inject passes agree)
            u64 skyViewHash{ 0 };
            bool fogThisFrame{ false };
            // clouds: half-resolution history (colour + depth), ping-pong
            std::array<gfx::TextureHandle, 2> cloudColor{}, cloudDepth{};
            u32 cloudW{ 0 }, cloudH{ 0 }, cloudIndex{ 0 };
            bool cloudValid{ false }, cloudsThisFrame{ false };
            // T20.1 god rays: half-resolution history, ping-pong
            std::array<gfx::TextureHandle, 2> rays{};
            u32 raysW{ 0 }, raysH{ 0 }, raysIndex{ 0 }, raysFrame{ 0 };
        };
        ViewState& view(u32 viewportId);
        bool ready(gfx::PipelineHandle h) const;

        gfx::GfxDevice& m_device;
        gfx::PipelineHandle m_transmittance, m_multiScatter, m_skyView, m_aerial, m_skyEnv, m_skyEnvDown, m_skySh;
        gfx::PipelineHandle m_fogMedia, m_fogInject, m_fogLocalShadow, m_fogIntegrate, m_apply, m_rayMarch, m_rayFilter, m_rayApply, m_gtao, m_gtaoFarDepth, m_gtaoDenoise, m_contactShadow;  // m_fogLocalShadow: T9.1, m_contactShadow: T9.2
        gfx::PipelineHandle m_cloudShapeNoise, m_cloudDetailNoise, m_cloudWeather, m_cloudShadowPso, m_cloudTrace, m_cloudTemporal;
        gfx::TextureHandle m_cloudShapeTex{}, m_cloudDetailTex{}, m_cloudWeatherTex{}, m_cloudShadowTex{};
        bool m_cloudNoiseValid{ false };
        gfx::PipelineHandle m_cirrusNoise{};
        gfx::TextureHandle m_cirrusTex{};
        bool m_cirrusValid{ false };
        gfx::RGTexture m_frameCirrus{};  // this frame's import (once per frame, shared by every view)
        gfx::PipelineHandle m_fogNoise{};   // T7.9: 64^3 tiling fog noise, generated once
        gfx::TextureHandle m_fogNoiseTex{};
        bool m_fogNoiseValid{ false };
        gfx::RGTexture m_frameFogNoise{};
        struct FrameClouds { gfx::RGTexture shape, detail, weather, shadow, shadowFar; bool built{ false }; };
        FrameClouds m_frameClouds{};
        bool m_cloudShadowPlaced{ false };
        DVec3 m_cloudShadowOrigin{};     // T10.1: absolute world xz (x, z), uploaded relative to the render origin
        DVec3 m_cloudShadowFarOrigin{};
        gfx::TextureHandle m_cloudShadowFarTex{};  // T7.4 far cascade
        bool m_cloudShadowFarOn{ true };
        bool m_async{ true };
        bool m_fogAmortize{ true };  // T17.4: half the fog froxels per frame
        [[nodiscard]] gfx::RGQueue asyncQueue() const noexcept { return m_async ? gfx::RGQueue::AsyncCompute : gfx::RGQueue::Graphics; }
        bool m_cloudShadowFarUpdate{ false };      // re-trace the far map this frame
        u32 m_cloudShadowFarAge{ kCloudShadowFarInterval };  // frames since the last far re-trace
        void addCloudFramePasses(gfx::RenderGraph& graph, const WorldViewCB& cb);
        gfx::TextureHandle m_transmittanceLut{}, m_multiScatterLut{};
        // T7.1: double-buffered sky capture. [m_envFront] is the newest finished capture; the other
        // slot is the previous one while blending (m_skyBlend < 1) and the tiled build target after.
        gfx::TextureHandle m_skyEnvTex[2]{};
        gfx::BufferHandle m_skyShBuffer[2]{};
        u32 m_envFront{ 0 }, m_envTile{ 0 };   // m_envTile: next quadrant of a running tiled build (0 = idle)
        f32 m_skyBlend{ 1.0f }, m_blendTime{ -1.0f };
        // T7.7: smoothly integrated cloud/cirrus wind offset so changing wind speed never jumps/smears clouds.
        f64 m_cloudWindX{ 0.0 }, m_cloudWindZ{ 0.0 }, m_cirrusWindX{ 0.0 }, m_cirrusWindZ{ 0.0 };
        f32 m_windTime{ -1.0f };
        u64 m_envPendingHash{ 0 };
        WorldViewCB m_buildCb{};               // constants frozen at the start of a tiled build (seamless tiles)
        u64 m_lutHash{ 0 }, m_envHash{ 0 };
        bool m_lutValid{ false }, m_envValid{ false };
        u64 m_frameParamHash{ 0 }, m_frameEnvHash{ 0 };
        std::unordered_map<u32, std::unique_ptr<ViewState>> m_views;
        AtmosphereStats m_stats{};
    };
}
