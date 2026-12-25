#pragma once
// =====================================================================================
// T7.7 — Weather System: overcast, rain, wetness, puddles, splashes & rain on camera.
//
// Owns:
//   * Smooth state blending between Clear, Cloudy, Overcast, Rain and Storm without
//     mutating authored EnvironmentComponent values on the scene.
//   * Wetness accumulation during rain and slower drying afterwards, plus puddle level.
//   * 512^2 top-down texel-snapped rain occlusion depth map (dirty-updated only when
//     the camera moves a texel row or a caster moves).
//   * Camera-local wrapping GPU rain particle box with shutter-length motion-blur streaks,
//     per-drop EvaluateParticleLighting, occlusion-driven splashes, and optional camera lens
//     drops (off by default).
// =====================================================================================

#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Gfx/RenderGraph.h>
#include <Acheron/World/Components.h>
#include <Acheron/World/WeatherKind.h>
#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace acheron::render
{
    struct RenderSettings;

    namespace detail { struct WorldViewCB; }

    struct WeatherValues
    {
        bool active{ false };          // true when weather overrides environment or wetness/rain > 0
        bool transitioning{ false };   // true while blending between states or demo running
        f32  stateValue{ 0.0f };       // continuous 0 (Clear) .. 4 (Storm)
        f32  cloudCoverage{ 0.45f };
        f32  cloudType{ 0.50f };
        f32  cloudDensity{ 0.03f };
        f32  cirrusCoverage{ 0.40f };
        f32  heightFogDensity{ 0.0035f };
        f32  fogDensity{ 0.0025f };
        f32  fogNoise{ 0.45f };
        Vec3 fogAlbedo{ 0.90f, 0.92f, 0.95f };
        f32  sunIntensityScale{ 1.0f };
        f32  windSpeed{ 12.0f };       // m/s
        f32  rainIntensity{ 0.0f };    // 0..1
        f32  wetness{ 0.0f };          // 0..1 (rises during rain, dries slowly after)
        f32  puddleLevel{ 0.0f };      // 0..1 (lags wetness slightly, drives puddle height threshold)
        f32  weatherClock{ 0.0f };     // seconds (advances smoothly for ripples/drops/demo)
        // ---- T26.1: only kinds made in data have these ----
        bool own{ false };             // a kind of the project takes part
        f32  share{ 1.0f };            // how far it has got
        u64  kind{ 0 }, kindBefore{ 0 };
        Vec3 sunTint{ 1.0f, 1.0f, 1.0f };
        f32  fogHeight{ 0.0f };        // m, half as thick there
        f32  brightness{ 0.0f };       // EV
        f32  greyLight{ 0.0f };
        f32  flakes{ 0.0f }, flakeSize{ 7.0f }, flakeFall{ 1.3f }, flakeDrift{ 0.6f }, flakeGlow{ 0.0f };
        Vec3 flakeColor{ 0.95f, 0.97f, 1.0f };
        f32  snowCover{ 0.0f }, dustCover{ 0.0f };  // now: they come and go in minutes
        Vec3 dustColor{ 0.42f, 0.36f, 0.28f };
        f32  lightning{ 0.0f }, lightningNearest{ 700.0f }, lightningFarthest{ 5000.0f }, lightningBolts{ 0.5f };
        Vec3 lightningColor{ 0.76f, 0.85f, 1.0f };
        f32  aurora{ 0.0f };
        Vec3 auroraColor{ 0.16f, 1.0f, 0.48f }, auroraTop{ 0.62f, 0.18f, 0.85f };
    };

    // T26.1: what the Environment, a cycle or the command line asks for instead of one of the five states.
    struct WeatherGoal
    {
        const world::WeatherKind* kind{ nullptr };  // null = none
        u64 id{ 0 };
        bool atOnce{ false };                       // in the editor, while nothing is played: no going over
    };
    [[nodiscard]] std::string checkWeatherKinds(content::AssetDatabase& assets);  // self-test (WeatherTest.cpp): empty = fine
    [[nodiscard]] WeatherValues valuesOf(const world::WeatherKind& k, const world::EnvironmentComponent& env) noexcept;
    [[nodiscard]] WeatherValues between(const WeatherValues& a, const WeatherValues& b, f32 t) noexcept;
    // What sounds, scripts and the game get to know of it.
    void tellWeather(world::WeatherNow& now, const WeatherValues& w, const world::EnvironmentComponent& env, const content::AssetDatabase& assets);

    inline constexpr u32 kWeatherStateCount = 5;
    inline constexpr std::array<const char*, kWeatherStateCount> kWeatherStateNames{
        "Clear", "Cloudy", "Overcast", "Rain", "Storm"
    };

    // Parse "clear"|"cloudy"|"overcast"|"rain"|"storm" (case-insensitive) or "0".."4".
    [[nodiscard]] std::optional<world::WeatherState> parseWeatherState(std::string_view name);

    // Pure CPU state blender — testable standalone in --selftest without a GPU device.
    class WeatherBlender
    {
    public:
        static constexpr f32 kDemoCycleSeconds = 60.0f;

        void reset() noexcept;

        // Evaluates the blended weather values for this frame.
        // Does NOT mutate `env`. When `weatherSwitch` is false, or when neither `env.weatherEnabled`
        // nor `weatherOverride >= 0` nor `weatherDemo` is set, returns `active = false` (zero cost).
        WeatherValues step(const world::EnvironmentComponent& env, bool weatherSwitch, i32 weatherOverride,
                           bool weatherDemo, f32 dt, bool deterministic, bool cameraCut, const WeatherGoal& goal = {});

        [[nodiscard]] const WeatherValues& current() const noexcept { return m_current; }

        // Preset table for a continuous state value in [0, 4] (piecewise smooth interpolation).
        static WeatherValues samplePreset(f32 stateValue) noexcept;

    private:
        bool          m_initialized{ false };
        bool          m_wasDemo{ false };
        i32           m_lastOverride{ -1 };
        f32           m_currentState{ 0.0f };   // 0..4
        f32           m_wetness{ 0.0f };        // 0..1
        f32           m_puddle{ 0.0f };         // 0..1
        f32           m_demoTime{ 0.0f };       // 0..60 s
        f32           m_weatherClock{ 0.0f };   // monotonic seconds for ripples/drops
        WeatherValues m_current{};
        // T26.1: from what was there to what is wanted; 0 = one of the five states
        u64           m_goal{ 0 }, m_goalBefore{ 0 };
        WeatherValues m_from{}, m_shown{};
        f32           m_fade{ 1.0f };
        f32           m_snow{ 0.0f }, m_dust{ 0.0f };
    };

    // Top-down orthographic rain occlusion projection helper (tested in --selftest).
    struct RainOcclusionView
    {
        static constexpr u32 kResolution = 512;
        static constexpr f32 kExtent     = 64.0f;   // metres covered around camera XZ (0.125 m texels)
        static constexpr f32 kTopOffset  = 80.0f;   // metres above camera Y
        static constexpr f32 kDepthRange = 200.0f;  // metres of downward reach (reversed-Z: 1=top, 0=bottom)

        DVec3 snappedCenter{};   // world-space snapped XZ (exact multiple of texelSize) + snapped topY in .y
        Vec4  boundsRel{};       // xy: min corner XZ relative to renderOrigin, z: extent, w: topY relative to renderOrigin
        Mat4  viewProj{};        // reversed-Z top-down orthographic matrix in renderOrigin-relative coordinates
    };

    [[nodiscard]] RainOcclusionView buildRainOcclusionView(const DVec3& cameraWorld, const DVec3& renderOrigin, f64 snappedTopY) noexcept;

    // Self-tests for T7.7 weather blending, wetness rise/dry, parsing and occlusion projection.
    // Returns empty string on success, or an error description on failure.
    [[nodiscard]] std::string checkWeatherSystem();

    namespace detail
    {
        struct RainOcclusionInputs
        {
            gfx::PipelineHandle clearCountsPso{};
            gfx::PipelineHandle cullPso{};
            gfx::PipelineHandle shadowPso{};
            gfx::RGBuffer       vertices{};
            gfx::RGBuffer       indices{};
            gfx::BufferHandle   indexBufferHandle{};
            u32                 instanceCount{ 0 };
            u64                 visibilityLayout{ 0 };
            bool                castersMoved{ false };
            bool                stays{ false };  // T26.1: only what stays where it is: no plants, nobody who moves. For snow and dust.
            DVec3               cameraWorld{};
            DVec3               renderOrigin{};
            gfx::RGBuffer       terrainList{};
            gfx::RGBuffer       terrainArgs{};
            void (*drawTerrain)(void* user, gfx::RGContext& ctx){ nullptr };
            void*               terrainUser{ nullptr };
        };

        struct RainOcclusionFrame
        {
            gfx::RGTexture depthTex{};
            u32            srv{ kInvalidIndex };
            Vec4           boundsRel{ 0.0f, 0.0f, 1.0f, 0.0f };
            f32            depthRange{ RainOcclusionView::kDepthRange };
            bool           updatedThisFrame{ false };
        };

        struct RainRenderInputs
        {
            gfx::RGTexture sceneColor{};
            gfx::RGTexture sceneDepth{};
            gfx::RGTexture rainOccl{};
            gfx::RGTexture roofs{};  // T26.1: the map of what stays, for flakes
            gfx::RGTexture shadowAtlas{};
            gfx::RGTexture vsmPool{};
            gfx::RGBuffer  vsmTable{};
            gfx::RGBuffer  vsmTags{};
            gfx::RGTexture ddgiIrr{};
            gfx::RGTexture ddgiVis{};
            gfx::RGBuffer  ddgiProbe{};
            gfx::RGBuffer  clusterGrid{};
            gfx::RGBuffer  clusterList{};
            gfx::RGTexture skyEnv{};
            gfx::RGBuffer  skySh{};
            gfx::RGTexture skyEnvPrev{};
            gfx::RGBuffer  skyShPrev{};
            gfx::RGTexture cloudShadow{};
            gfx::RGTexture cloudShadowFar{};
            DVec3          cameraWorld{};
            DVec3          renderOrigin{};
            u32            width{ 0 };
            u32            height{ 0 };
            f32            dt{ 0.0f };
            bool           cameraCut{ false };
            bool           deterministic{ false };
            u32            maxDrops{ 65536 };
            bool           splashesOn{ true };
        };

        class WeatherSystem : NonCopyable
        {
        public:
            static constexpr u32 kMaxRainDrops = 131072;
            static constexpr u32 kMaxSplashes  = 2048;

            explicit WeatherSystem(gfx::GfxDevice& device);
            ~WeatherSystem();

            // Advance the weather state once per primary frame (before AtmosphereRenderer::setupView).
            WeatherValues update(const world::EnvironmentComponent& env, const RenderSettings& settings,
                                 f32 dt, bool cameraCut, const WeatherGoal& goal = {});

            // T26.1: snow, ash and dust in the air, and the bolts of the strikes. Returns the number of flakes.
            u32 addAirPasses(gfx::RenderGraph& graph, const WorldViewCB& cb, const WeatherValues& w, const RainRenderInputs& in, std::span<const world::WeatherStrike> strikes,
                             const Vec3& boltLight, gfx::RGTexture& sceneColor, gfx::RGTexture& reactiveMask);

            // What the last update returned: the other viewports show the same weather.
            [[nodiscard]] const WeatherValues& values() const noexcept { return m_values; }

            // The maps of what lies open to the sky: everything (rain, wetness), and what stays (flakes, snow, dust).
            [[nodiscard]] static bool needsRoofs(const WeatherValues& w, bool stays) noexcept;

            // Apply blended weather values onto a local copy of EnvironmentComponent and sunColor.
            // Never mutates the scene's authored component.
            static void applyToEnvironment(const WeatherValues& w, world::EnvironmentComponent& effectiveEnv,
                                           Vec3& sunColor) noexcept;

            // Fill WorldViewCB weather fields (uniform zero when clear/dry -> single branch in shaders).
            static void fillViewConstants(WorldViewCB& cb, const WeatherValues& w, const RenderSettings& settings,
                                          u32 rainOcclSrv, u32 roofsSrv, const Vec4& rainOcclBounds, f32 rainOcclDepthRange) noexcept;

            [[nodiscard]] static Vec4 greyLight(const WeatherValues& w) noexcept;  // T26.1: rgb what grey light looks like, w how grey it is

            // T7.7 Slice 3: 512^2 top-down snapped rain occlusion depth map (dirty-updated only when
            // camera moves >= 1 texel row, layout changes, or shadow casters moved). Zero passes when clear/dry.
            RainOcclusionFrame addOcclusionPass(gfx::RenderGraph& graph, const WorldViewCB& cb,
                                                const WeatherValues& w, const RainOcclusionInputs& in);

            // T7.7 Slices 4 & 5: GPU wrapping-box rain simulation, motion-blurred streaks, distant rain veil,
            // and occlusion-driven splash crown flipbook. Returns active drop count (0 when not raining).
            // Main viewport only: there is one set of drops, around its camera.
            u32 addRainPasses(gfx::RenderGraph& graph, const WorldViewCB& cb, const WeatherValues& w,
                              const RainRenderInputs& in, gfx::RGTexture& sceneColor, gfx::RGTexture& reactiveMask);

            // T7.7 Slice 6: Optional refracting raindrops on the camera lens (off by default, zero passes when off).
            gfx::RGTexture addLensPass(gfx::RenderGraph& graph, const WorldViewCB& cb, const WeatherValues& w,
                                       gfx::RGTexture srcColor, gfx::RGTexture skyEnv, gfx::RGTexture skyEnvPrev,
                                       u32 outWidth, u32 outHeight);

        private:
            struct RoofMap
            {
                gfx::TextureHandle texture{};
                bool               valid{ false };
                DVec3              center{};
                u64                layout{ 0 };
            };
            void ensureOcclusionTexture(RoofMap& map, const char* name);
            void ensureRainBuffers();
            void ensurePipelines();

            gfx::GfxDevice&     m_device;
            WeatherBlender      m_blender;
            WeatherValues m_values{};
            RoofMap             m_roofs[2];           // everything, what stays (T26.1)
            f64                 m_roofTop{ 0.0 };     // of both
            bool                m_roofTopSet{ false };

            // Slices 4..6 GPU pipelines and persistent particle buffers (created lazily on first rain).
            bool                m_pipelinesCreated{ false };
            gfx::PipelineHandle m_rainClearArgs{}, m_rainSim{}, m_rainSplashSim{}, m_rainLens{};
            gfx::PipelineHandle m_rainDistant{}, m_rainStreak{}, m_rainSplash{};
            gfx::PipelineHandle m_flakeClear{}, m_flakeSim{}, m_flakeDraw{}, m_boltDraw{};  // T26.1
            DVec3               m_flakeWay[2]{};      // how far they have come, in sizes of each box (mod 16)
            DVec3               m_flakeCamera{};
            bool                m_flakesSeen{ false };
            std::vector<world::BoltPiece> m_bolt;

            gfx::BufferHandle   m_dropsBuf{};
            gfx::BufferHandle   m_splashesBuf{};
            gfx::BufferHandle   m_splashCursorBuf{};
            bool                m_rainInitialized{ false };
            DVec3               m_prevCamWorld{};
            DVec3               m_prevRenderOrigin{};
            u32                 m_rainFrameSeed{ 1 };
        };
    }
}
