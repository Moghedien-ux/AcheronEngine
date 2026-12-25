#include <Acheron/Render/WeatherSystem.h>
#include <Acheron/Render/WorldRenderer.h>
#include <Acheron/Gfx/PipelineCache.h>
#include "WorldViewConstants.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>

namespace acheron::render
{
    namespace
    {
        struct PresetRow
        {
            f32 cloudCoverage;
            f32 cloudType;
            f32 cloudDensity;
            f32 cirrusCoverage;
            f32 heightFogDensity;
            f32 fogDensity;
            f32 fogNoise;
            Vec3 fogAlbedo;
            f32 sunScale;
            f32 windSpeed;
            f32 rainIntensity;
        };

        // 5 discrete weather states: Clear (0), Cloudy (1), Overcast (2), Rain (3), Storm (4).
        constexpr std::array<PresetRow, kWeatherStateCount> kPresets = {{
            // Clear: crisp blue sky, sparse fair-weather cumulus, gentle breeze, dry
            { 0.20f, 0.40f, 0.025f, 0.35f, 0.0020f, 0.0015f, 0.35f, { 0.92f, 0.94f, 0.97f }, 1.00f,  6.0f, 0.00f },
            // Cloudy: broken cumulus deck, light haze, moderate breeze
            { 0.54f, 0.52f, 0.036f, 0.45f, 0.0040f, 0.0030f, 0.45f, { 0.87f, 0.90f, 0.94f }, 0.78f, 10.5f, 0.00f },
            // Overcast: heavy stratus lid, muted sun, denser misty air
            { 0.84f, 0.28f, 0.052f, 0.12f, 0.0080f, 0.0062f, 0.58f, { 0.78f, 0.82f, 0.87f }, 0.44f, 15.0f, 0.00f },
            // Rain: near-full cloud deck, steady rainfall, cool misty fog, brisk wind
            { 0.93f, 0.48f, 0.065f, 0.04f, 0.0140f, 0.0105f, 0.68f, { 0.70f, 0.75f, 0.82f }, 0.26f, 21.0f, 0.62f },
            // Storm: towering dark storm clouds, heavy downpour, dense distant rain mist, strong wind
            { 0.99f, 0.88f, 0.085f, 0.00f, 0.0220f, 0.0160f, 0.80f, { 0.62f, 0.68f, 0.76f }, 0.14f, 32.0f, 1.00f },
        }};

        f32 lerpf(f32 a, f32 b, f32 t) noexcept { return a + (b - a) * t; }
        Vec3 lerp3(const Vec3& a, const Vec3& b, f32 t) noexcept { return a + (b - a) * t; }
        constexpr f32 kLn2 = 0.69314718f;
        f32 smoothstep01(f32 x) noexcept
        {
            const f32 t = std::clamp(x, 0.0f, 1.0f);
            return t * t * (3.0f - 2.0f * t);
        }
    }

    // ---- T26.1: kinds made in data ----
    WeatherValues valuesOf(const world::WeatherKind& k, const world::EnvironmentComponent& env) noexcept
    {
        WeatherValues w{};
        w.own               = true;
        w.stateValue        = -1.0f;
        w.cloudCoverage     = k.clouds;
        w.cloudType         = k.cloudType;
        w.cloudDensity      = k.cloudDensity;
        w.cirrusCoverage    = k.cirrus;
        w.heightFogDensity  = k.fog;
        w.fogDensity        = k.fog * 0.75f;
        w.fogNoise          = k.fogNoise;
        w.fogAlbedo         = k.fogColor;
        w.fogHeight         = k.fogHeight > 0.0f ? k.fogHeight : kLn2 / (std::max)(env.heightFogFalloff, 1e-4f);
        w.sunIntensityScale = k.sun;
        w.sunTint           = k.sunTint;
        w.brightness        = k.brightness;
        w.greyLight         = k.greyLight;
        w.windSpeed         = k.wind;
        w.rainIntensity     = std::clamp(k.rain, 0.0f, 1.0f);
        w.flakes            = std::clamp(k.flakes, 0.0f, 1.0f);
        w.flakeColor        = k.flakeColor;
        w.flakeSize         = k.flakeSize;
        w.flakeFall         = k.flakeFall;
        w.flakeDrift        = k.flakeDrift;
        w.flakeGlow         = k.flakeGlow;
        w.snowCover         = std::clamp(k.snowCover, 0.0f, 1.0f);
        w.dustCover         = std::clamp(k.dustCover, 0.0f, 1.0f);
        w.dustColor         = k.dustColor;
        w.lightning         = k.lightning;
        w.lightningNearest  = k.lightningNearest;
        w.lightningFarthest = k.lightningFarthest;
        w.lightningBolts    = k.lightningBolts;
        w.lightningColor    = k.lightningColor;
        w.aurora            = k.aurora;
        w.auroraColor       = k.auroraColor;
        w.auroraTop         = k.auroraTop;
        return w;
    }

    WeatherValues between(const WeatherValues& a, const WeatherValues& b, f32 t) noexcept
    {
        if (t >= 1.0f) return b;
        if (t <= 0.0f) return a;
        WeatherValues w = b;
        const auto mix = [t, &a, &b, &w](auto WeatherValues::* m) { w.*m = a.*m + (b.*m - a.*m) * t; };
        for (const auto m : { &WeatherValues::cloudCoverage, &WeatherValues::cloudType, &WeatherValues::cloudDensity, &WeatherValues::cirrusCoverage, &WeatherValues::heightFogDensity, &WeatherValues::fogDensity,
                              &WeatherValues::fogNoise, &WeatherValues::sunIntensityScale, &WeatherValues::windSpeed, &WeatherValues::rainIntensity, &WeatherValues::flakes, &WeatherValues::snowCover,
                              &WeatherValues::dustCover, &WeatherValues::lightning, &WeatherValues::aurora, &WeatherValues::brightness, &WeatherValues::greyLight }) mix(m);
        mix(&WeatherValues::fogAlbedo);
        mix(&WeatherValues::sunTint);
        // How flakes, dust, strikes and northern lights look: from the side that has them, not from the defaults of one that has none.
        const auto part = [t](f32 x, f32 y) { const f32 p = x * (1.0f - t), q = y * t; return p + q > 1e-6f ? q / (p + q) : 1.0f; };
        const auto by = [&a, &b, &w](f32 k, auto WeatherValues::* m) { w.*m = a.*m + (b.*m - a.*m) * k; };
        const f32 f = part(a.flakes, b.flakes), d = part(a.dustCover, b.dustCover), l = part(a.lightning, b.lightning), n = part(a.aurora, b.aurora);
        for (const auto m : { &WeatherValues::flakeSize, &WeatherValues::flakeFall, &WeatherValues::flakeDrift, &WeatherValues::flakeGlow }) by(f, m);
        by(f, &WeatherValues::flakeColor);
        by(d, &WeatherValues::dustColor);
        for (const auto m : { &WeatherValues::lightningNearest, &WeatherValues::lightningFarthest, &WeatherValues::lightningBolts }) by(l, m);
        by(l, &WeatherValues::lightningColor);
        by(n, &WeatherValues::auroraColor);
        by(n, &WeatherValues::auroraTop);
        w.own = a.own || b.own;
        // Fog heights span from metres to hundreds of them: by their ratio. 0 = it is not known, then the other one's.
        w.fogHeight = a.fogHeight > 0.0f && b.fogHeight > 0.0f ? a.fogHeight * std::pow(b.fogHeight / a.fogHeight, t) : (std::max)(a.fogHeight, b.fogHeight);
        return w;
    }

    void tellWeather(world::WeatherNow& now, const WeatherValues& w, const world::EnvironmentComponent& env, const content::AssetDatabase& assets)
    {
        now.active = w.active;
        now.volume = env.weatherVolume;
        if (!w.active) { now.kind = 0; now.thunder = 0; now.loops = {}; return; }
        now.share     = w.share;
        now.state     = std::clamp(static_cast<i32>(env.weatherState), 0, 4);
        now.rain      = w.rainIntensity;
        now.flakes    = w.flakes;
        now.wind      = w.windSpeed;
        now.fog       = w.heightFogDensity;
        now.clouds    = w.cloudCoverage;
        now.wetness   = w.wetness;
        now.snowCover = w.snowCover;
        now.dustCover = w.dustCover;
        now.aurora    = w.aurora;
        // The loop of the kind before goes as the new one comes; the same one just changes its volume.
        const content::WeatherAsset *a = assets.weather(w.kind), *b = assets.weather(w.kindBefore);
        const f32 t = smoothstep01(w.share);
        const auto loopOf = [](const content::WeatherAsset* k, f32 share) { return k && k->kind && k->kind->sound.isValid() ? world::WeatherNow::Loop{ k->kind->sound.id, k->kind->soundVolume * share } : world::WeatherNow::Loop{}; };
        world::WeatherNow::Loop here = loopOf(a, t), gone = t < 1.0f ? loopOf(b, 1.0f - t) : world::WeatherNow::Loop{};
        if (here.sound != 0 && here.sound == gone.sound) { here.volume += gone.volume; gone = {}; }
        // Each keeps its place in the list while it is heard, so that it need not begin again.
        const usize place = here.sound != 0 && now.loops[1].sound == here.sound ? 1 : gone.sound != 0 && now.loops[0].sound == gone.sound ? 1 : 0;
        now.loops[place]     = here;
        now.loops[1 - place] = gone;
        now.kind    = w.kind;
        now.thunder = a && a->kind ? a->kind->thunder.id : 0;
    }

    std::optional<world::WeatherState> parseWeatherState(std::string_view name)
    {
        if (name.empty()) return std::nullopt;
        if (name.size() == 1 && name[0] >= '0' && name[0] <= '4')
            return static_cast<world::WeatherState>(name[0] - '0');
        for (u32 i = 0; i < kWeatherStateCount; ++i)
        {
            const std::string_view ref = kWeatherStateNames[i];
            if (ref.size() == name.size() &&
                std::equal(ref.begin(), ref.end(), name.begin(), [](unsigned char a, unsigned char b) {
                    return std::tolower(a) == std::tolower(b);
                }))
                return static_cast<world::WeatherState>(i);
        }
        return std::nullopt;
    }

    void WeatherBlender::reset() noexcept
    {
        m_initialized  = false;
        m_wasDemo      = false;
        m_lastOverride = -1;
        m_currentState = 0.0f;
        m_wetness      = 0.0f;
        m_puddle       = 0.0f;
        m_demoTime     = 0.0f;
        m_weatherClock = 0.0f;
        m_current      = {};
        m_goal = m_goalBefore = 0;
        m_from = m_shown = {};
        m_fade         = 1.0f;
        m_snow = m_dust = 0.0f;
    }

    WeatherValues WeatherBlender::samplePreset(f32 stateValue) noexcept
    {
        const f32 s = std::clamp(stateValue, 0.0f, static_cast<f32>(kWeatherStateCount - 1));
        const u32 i0 = (std::min)(static_cast<u32>(std::floor(s)), kWeatherStateCount - 1);
        const u32 i1 = (std::min)(i0 + 1, kWeatherStateCount - 1);
        const f32 f  = smoothstep01(s - static_cast<f32>(i0));

        const PresetRow& a = kPresets[i0];
        const PresetRow& b = kPresets[i1];

        WeatherValues w{};
        w.stateValue       = s;
        w.cloudCoverage    = lerpf(a.cloudCoverage, b.cloudCoverage, f);
        w.cloudType        = lerpf(a.cloudType, b.cloudType, f);
        w.cloudDensity     = lerpf(a.cloudDensity, b.cloudDensity, f);
        w.cirrusCoverage   = lerpf(a.cirrusCoverage, b.cirrusCoverage, f);
        w.heightFogDensity = lerpf(a.heightFogDensity, b.heightFogDensity, f);
        w.fogDensity       = lerpf(a.fogDensity, b.fogDensity, f);
        w.fogNoise         = lerpf(a.fogNoise, b.fogNoise, f);
        w.fogAlbedo        = lerp3(a.fogAlbedo, b.fogAlbedo, f);
        w.sunIntensityScale = lerpf(a.sunScale, b.sunScale, f);
        w.windSpeed        = lerpf(a.windSpeed, b.windSpeed, f);
        w.rainIntensity    = lerpf(a.rainIntensity, b.rainIntensity, f);
        return w;
    }

    WeatherValues WeatherBlender::step(const world::EnvironmentComponent& env, bool weatherSwitch, i32 weatherOverride,
                                       bool weatherDemo, f32 dt, bool deterministic, bool cameraCut, const WeatherGoal& goal)
    {
        const bool own     = goal.kind && weatherOverride < 0 && !weatherDemo;
        const bool enabled = weatherSwitch && (env.weatherEnabled || weatherOverride >= 0 || weatherDemo || own);
        if (!enabled)
        {
            reset();
            return {};
        }

        const f32 stepDt = std::clamp(dt, 0.0f, 0.25f);
        const bool modeChanged = (weatherDemo != m_wasDemo) || (weatherOverride != m_lastOverride);

        const u64 wanted = own ? goal.id : 0;
        const WeatherValues ours = own ? valuesOf(*goal.kind, env) : WeatherValues{};
        if (goal.atOnce && wanted != m_goal) m_initialized = false;
        const bool begins = !m_initialized || modeChanged || goal.atOnce;
        if (begins)
        {
            m_goalBefore = 0;
            m_goal = wanted;
            m_fade = 1.0f;
            m_snow = ours.snowCover;
            m_dust = ours.dustCover;
        }
        else if (wanted != m_goal)
        {
            // From what is there now, also in the middle of another change.
            m_from = m_shown;
            m_from.fogHeight = m_from.fogHeight > 0.0f ? m_from.fogHeight : kLn2 / (std::max)(env.heightFogFalloff, 1e-4f);
            m_fade = 0.0f;
            if (m_goal != 0 && wanted == 0) m_currentState = std::clamp(static_cast<f32>(static_cast<i32>(env.weatherState)), 0.0f, 4.0f);
            m_goalBefore = m_goal;
            m_goal = wanted;
        }

        if (!m_initialized || modeChanged)
        {
            m_initialized  = true;
            m_wasDemo      = weatherDemo;
            m_lastOverride = weatherOverride;
            if (weatherDemo)
            {
                m_demoTime     = 0.0f;
                m_currentState = 0.0f;
                m_wetness      = 0.0f;
                m_puddle       = 0.0f;
                m_weatherClock = 0.0f;
            }
            else
            {
                const f32 initialState = weatherOverride >= 0
                    ? std::clamp(static_cast<f32>(weatherOverride), 0.0f, 4.0f)
                    : std::clamp(static_cast<f32>(static_cast<i32>(env.weatherState)), 0.0f, 4.0f);
                m_currentState = initialState;
                // When starting directly in Rain or Storm (e.g. --weather rain|storm or saved scene),
                // seed wetness/puddles to steady state so single-frame captures show wet ground immediately.
                const f32 initRain = own ? ours.rainIntensity : samplePreset(initialState).rainIntensity;
                m_wetness = initRain > 0.0f ? std::clamp(0.55f + 0.45f * initRain, 0.0f, 1.0f) : 0.0f;
                m_puddle  = initRain > 0.0f ? std::clamp(0.45f + 0.55f * initRain, 0.0f, 1.0f) : 0.0f;
                m_weatherClock = 0.0f;
            }
        }
        else if (!cameraCut || weatherDemo)
        {
            m_weatherClock += stepDt;
            if (m_fade < 1.0f) m_fade = (std::min)(m_fade + stepDt / (std::max)(env.weatherTransitionSeconds, 0.25f), 1.0f);
            if (weatherDemo)
            {
                // Scripted 60 s cycle: 0..30 s Clear (0) -> Storm (4), 30..60 s Storm (4) -> Clear (0).
                // Smooth raised-cosine envelope gives continuous derivatives across the entire 60 s cycle.
                m_demoTime = std::fmod(m_demoTime + stepDt, kDemoCycleSeconds);
                const f32 u = m_demoTime / kDemoCycleSeconds;  // 0..1
                const f32 stormFactor = 0.5f - 0.5f * std::cos(u * 2.0f * 3.14159265f);
                m_currentState = 4.0f * stormFactor;
            }
            else
            {
                const f32 targetState = weatherOverride >= 0
                    ? std::clamp(static_cast<f32>(weatherOverride), 0.0f, 4.0f)
                    : std::clamp(static_cast<f32>(static_cast<i32>(env.weatherState)), 0.0f, 4.0f);
                const f32 transSec = (std::max)(env.weatherTransitionSeconds, 0.25f);
                // Move across the full 0..4 span in `transSec` seconds (smoothly eased near target).
                const f32 maxDelta = (4.0f / transSec) * stepDt;
                const f32 diff = targetState - m_currentState;
                if (std::abs(diff) <= maxDelta) m_currentState = targetState;
                else m_currentState += (diff > 0.0f ? maxDelta : -maxDelta);
            }
        }

        WeatherValues w = own ? ours : samplePreset(m_currentState);
        if (m_fade < 1.0f)
        {
            if (!own) w.fogHeight = kLn2 / (std::max)(env.heightFogFalloff, 1e-4f);
            w = between(m_from, w, smoothstep01(m_fade));
        }
        m_shown = w;
        if (w.own || m_snow > 0.0f || m_dust > 0.0f)
        {
            // Snow and dust come and go in minutes, not before the new weather is there. What melts makes things wet.
            const f32 step = begins ? 1.0f : stepDt / ((std::max)(own ? goal.kind->coverMinutes : 3.0f, 0.02f) * 60.0f);
            const auto go = [step, k = smoothstep01(m_fade)](f32& v, f32 to) { v += std::clamp((std::max)(to * k, (std::min)(v, to)) - v, -step, step); };
            const f32 snowBefore = m_snow;
            go(m_snow, ours.snowCover);
            go(m_dust, ours.dustCover);
            if (m_snow < snowBefore && !begins) m_wetness = (std::max)(m_wetness, (std::min)(0.45f, m_wetness + stepDt * 0.05f));
            w.snowCover = m_snow;
            w.dustCover = m_dust;
        }

        // Wetness rises while it rains, dries slowly afterwards.
        // In static --deterministic non-demo mode we keep the seeded steady state so frame 0..N match.
        if (!(deterministic && !weatherDemo && weatherOverride >= 0))
        {
            if (w.rainIntensity > 0.01f)
            {
                // Reaches ~90% wet in ~10 s of storm, ~16 s of light rain.
                const f32 wetRate = 0.045f + 0.135f * w.rainIntensity;
                m_wetness = std::clamp(m_wetness + stepDt * wetRate * (1.0f - m_wetness * 0.65f), 0.0f, 1.0f);
                // Puddles form slightly after the surface dampens.
                const f32 puddleTarget = std::clamp((m_wetness - 0.15f) / 0.85f, 0.0f, 1.0f);
                m_puddle = std::clamp(m_puddle + (puddleTarget - m_puddle) * std::clamp(stepDt * 0.35f, 0.0f, 1.0f), 0.0f, 1.0f);
            }
            else if (m_wetness > 0.0f || m_puddle > 0.0f)
            {
                // Dries slowly after rain stops (~28 s for full dry, faster in --weather-demo so 60 s returns dry).
                const f32 drySeconds = weatherDemo ? 18.0f : 40.0f;
                const f32 dryStep = stepDt / drySeconds;
                m_wetness = (std::max)(m_wetness - dryStep, 0.0f);
                m_puddle  = (std::max)(m_puddle - dryStep * 1.15f, 0.0f);
                if (m_wetness < 1e-4f) m_wetness = 0.0f;
                if (m_puddle < 1e-4f)  m_puddle  = 0.0f;
            }
        }

        const f32 target = weatherDemo
            ? m_currentState
            : (weatherOverride >= 0 ? static_cast<f32>(weatherOverride) : static_cast<f32>(static_cast<i32>(env.weatherState)));

        w.active        = true;
        w.transitioning = weatherDemo || (!own && std::abs(target - m_currentState) > 1e-4f) || m_fade < 1.0f;
        w.share         = m_fade;
        w.kind          = m_goal;
        w.kindBefore    = m_goalBefore;
        w.wetness       = m_wetness;
        w.puddleLevel   = m_puddle;
        w.weatherClock  = m_weatherClock;
        m_current       = w;
        return w;
    }

    RainOcclusionView buildRainOcclusionView(const DVec3& cameraWorld, const DVec3& renderOrigin, f64 snappedTopY) noexcept
    {
        RainOcclusionView out{};
        const f64 texel = static_cast<f64>(RainOcclusionView::kExtent) / static_cast<f64>(RainOcclusionView::kResolution);
        const f64 cx = std::floor(cameraWorld.x / texel) * texel;
        const f64 cz = std::floor(cameraWorld.z / texel) * texel;
        out.snappedCenter = DVec3(cx, snappedTopY, cz);

        const f64 half = 0.5 * static_cast<f64>(RainOcclusionView::kExtent);
        const f32 relMinX = static_cast<f32>((cx - half) - renderOrigin.x);
        const f32 relMinZ = static_cast<f32>((cz - half) - renderOrigin.z);
        const f32 relTopY = static_cast<f32>(snappedTopY - renderOrigin.y);
        out.boundsRel = Vec4(relMinX, relMinZ, RainOcclusionView::kExtent, relTopY);

        // Top-down orthographic camera looking straight down (-Y).
        // Up vector (0, 0, +1) keeps right = (+1, 0, 0) (det > 0): +X maps to UV u = 0..1
        // and +Z maps to NDC +y (UV v = 1..0, matching RainOcclUv in Weather.hlsli).
        const Vec3 eye(static_cast<f32>(cx - renderOrigin.x), relTopY, static_cast<f32>(cz - renderOrigin.z));
        const Vec3 target(eye.x, eye.y - 1.0f, eye.z);
        const Vec3 up(0.0f, 0.0f, 1.0f);
        const Mat4 view(DirectX::XMMatrixLookAtLH(eye.toXM(1.0f), target.toXM(1.0f), up.toXM()));
        // Reversed-Z ortho: z_view = 0 (at topY) -> depth = 1, z_view = kDepthRange (at topY - 200 m) -> depth = 0.
        const Mat4 proj(DirectX::XMMatrixOrthographicLH(RainOcclusionView::kExtent, RainOcclusionView::kExtent,
                                                        RainOcclusionView::kDepthRange, 0.0f));
        out.viewProj = view * proj;
        return out;
    }

    std::string checkWeatherSystem()
    {
        // 1. State parsing
        if (parseWeatherState("clear") != world::WeatherState::Clear) return "parseWeatherState(clear) failed";
        if (parseWeatherState("Cloudy") != world::WeatherState::Cloudy) return "parseWeatherState(Cloudy) failed";
        if (parseWeatherState("OVERCAST") != world::WeatherState::Overcast) return "parseWeatherState(OVERCAST) failed";
        if (parseWeatherState("rain") != world::WeatherState::Rain) return "parseWeatherState(rain) failed";
        if (parseWeatherState("storm") != world::WeatherState::Storm) return "parseWeatherState(storm) failed";
        if (parseWeatherState("3") != world::WeatherState::Rain) return "parseWeatherState(3) failed";
        if (parseWeatherState("hail").has_value() || parseWeatherState("").has_value()) return "parseWeatherState accepted invalid token";

        // 2. Disabled weather must return active = false with zero wetness/rain
        world::EnvironmentComponent env{};
        WeatherBlender b;
        const WeatherValues off = b.step(env, true, -1, false, 1.0f / 60.0f, true, false);
        if (off.active || off.wetness != 0.0f || off.rainIntensity != 0.0f) return "disabled weather was not inactive/zero";

        // 3. 60 s scripted Clear -> Storm -> Clear cycle: continuous, reaches Storm at 30 s, returns Clear at 60 s
        b.reset();
        constexpr u32 kFrames = 3600;  // 60 s at 60 Hz
        constexpr f32 kDt = 1.0f / 60.0f;
        WeatherValues prev = b.step(env, true, -1, true, kDt, true, false);
        if (!prev.active || prev.stateValue > 0.01f || prev.rainIntensity > 0.0f || prev.wetness > 0.0f)
            return "demo did not start clear and dry";

        f32 maxRain = 0.0f, maxWet = 0.0f, maxCloudCov = 0.0f, minSun = 1.0f;
        f32 maxJumpCov = 0.0f, maxJumpWet = 0.0f;
        WeatherValues atMid{};
        for (u32 f = 1; f <= kFrames; ++f)
        {
            const WeatherValues cur = b.step(env, true, -1, true, kDt, true, false);
            if (!std::isfinite(cur.cloudCoverage) || !std::isfinite(cur.wetness) || !std::isfinite(cur.rainIntensity))
                return "non-finite weather value during 60 s demo";
            maxJumpCov = (std::max)(maxJumpCov, std::abs(cur.cloudCoverage - prev.cloudCoverage));
            maxJumpWet = (std::max)(maxJumpWet, std::abs(cur.wetness - prev.wetness));
            maxRain = (std::max)(maxRain, cur.rainIntensity);
            maxWet  = (std::max)(maxWet, cur.wetness);
            maxCloudCov = (std::max)(maxCloudCov, cur.cloudCoverage);
            minSun  = (std::min)(minSun, cur.sunIntensityScale);
            if (f == 1800) atMid = cur;
            prev = cur;
        }
        if (atMid.stateValue < 3.95f || atMid.rainIntensity < 0.95f)
            return std::format("demo at 30 s did not reach storm (state={:.2f}, rain={:.2f})", atMid.stateValue, atMid.rainIntensity);
        if (maxWet < 0.70f || maxCloudCov < 0.95f || minSun > 0.20f)
            return std::format("demo peak storm metrics too weak (wet={:.2f}, cov={:.2f}, sun={:.2f})", maxWet, maxCloudCov, minSun);
        if (prev.stateValue > 0.05f || prev.rainIntensity > 0.01f)
            return std::format("demo at 60 s did not return to clear (state={:.2f}, rain={:.2f})", prev.stateValue, prev.rainIntensity);
        if (prev.wetness >= maxWet * 0.5f)
            return std::format("wetness did not dry after storm (end={:.2f}, peak={:.2f})", prev.wetness, maxWet);
        if (maxJumpCov > 0.02f || maxJumpWet > 0.02f)
            return std::format("discontinuity in 60 s demo (dCov={:.4f}, dWet={:.4f})", maxJumpCov, maxJumpWet);

        // 4. Wetness rises during rain and dries slower than it wets
        b.reset();
        env.weatherEnabled = true;
        env.weatherState = world::WeatherState::Clear;
        env.weatherTransitionSeconds = 1.0f;
        (void)b.step(env, true, -1, false, kDt, false, false);
        env.weatherState = world::WeatherState::Storm;
        for (u32 i = 0; i < 600; ++i) (void)b.step(env, true, -1, false, kDt, false, false);  // 10 s storm
        const f32 wetAfter10s = b.current().wetness;
        env.weatherState = world::WeatherState::Clear;
        for (u32 i = 0; i < 600; ++i) (void)b.step(env, true, -1, false, kDt, false, false);  // 10 s clear
        const f32 wetAfterDry10s = b.current().wetness;
        if (wetAfter10s < 0.65f) return std::format("wetness rose too slowly ({:.2f} after 10 s)", wetAfter10s);
        if (!(wetAfterDry10s < wetAfter10s && wetAfterDry10s > 0.2f))
            return std::format("wetness drying curve wrong ({:.2f} -> {:.2f} in 10 s)", wetAfter10s, wetAfterDry10s);

        // 5. Top-down rain occlusion projection UV and depth round-trip verification
        const DVec3 cam(12.34, 5.0, -7.89);
        const DVec3 origin(0.0, 0.0, 0.0);
        const RainOcclusionView rv = buildRainOcclusionView(cam, origin, 85.0);
        // Point at (minX + 0.25*extent, topY - 40, minZ + 0.75*extent) must map to UV (0.25, 0.25) and depth 1 - 40/200 = 0.8
        const Vec3 testPt(rv.boundsRel.x + 0.25f * rv.boundsRel.z,
                          rv.boundsRel.w - 40.0f,
                          rv.boundsRel.y + 0.75f * rv.boundsRel.z);
        const Vec3 clip = rv.viewProj.transformPoint(testPt);
        const f32 u = clip.x * 0.5f + 0.5f;
        const f32 v = 0.5f - clip.y * 0.5f;
        const f32 d = clip.z;
        if (std::abs(u - 0.25f) > 1e-4f || std::abs(v - 0.25f) > 1e-4f || std::abs(d - 0.80f) > 1e-4f)
            return std::format("rain occlusion projection mismatch: uv=({:.4f},{:.4f}) d={:.4f}", u, v, d);

        return {};
    }

    namespace detail
    {
        WeatherSystem::WeatherSystem(gfx::GfxDevice& device)
            : m_device(device)
        {
            ensurePipelines();
        }

        WeatherSystem::~WeatherSystem()
        {
            for (RoofMap& map : m_roofs) if (map.texture.isValid()) m_device.destroy(map.texture);
            if (m_dropsBuf.isValid()) m_device.destroy(m_dropsBuf);
            if (m_splashesBuf.isValid()) m_device.destroy(m_splashesBuf);
            if (m_splashCursorBuf.isValid()) m_device.destroy(m_splashCursorBuf);
            auto& pc = m_device.pipelines();
            for (gfx::PipelineHandle h : { m_rainClearArgs, m_rainSim, m_rainSplashSim, m_rainLens,
                                           m_rainDistant, m_rainStreak, m_rainSplash, m_flakeClear, m_flakeSim, m_flakeDraw, m_boltDraw })
            {
                if (h.isValid()) pc.destroy(h);
            }
        }

        void WeatherSystem::ensurePipelines()
        {
            if (m_pipelinesCreated) return;
            m_pipelinesCreated = true;
            auto& pc = m_device.pipelines();

            m_rainClearArgs = pc.createCompute({ "Weather.RainClearArgs", { "World/Rain.hlsl", "RainClearArgsCS", "cs_6_6" } });
            m_rainSim       = pc.createCompute({ "Weather.RainSim",       { "World/Rain.hlsl", "RainSimCS",       "cs_6_6" } });
            m_rainSplashSim = pc.createCompute({ "Weather.RainSplashSim", { "World/Rain.hlsl", "RainSplashSimCS", "cs_6_6" } });
            m_rainLens      = pc.createCompute({ "Weather.RainLens",      { "World/Rain.hlsl", "RainLensCS",      "cs_6_6" } });

            m_flakeClear    = pc.createCompute({ "Weather.FlakeClear",    { "World/Flakes.hlsl", "FlakeClearCS",  "cs_6_6" } });  // T26.1
            m_flakeSim      = pc.createCompute({ "Weather.FlakeSim",      { "World/Flakes.hlsl", "FlakeSimCS",    "cs_6_6" } });

            auto makeRainGfx = [&](const char* name, const char* vsEntry, const char* psEntry, const char* file = "World/Rain.hlsl") {
                gfx::GraphicsPipelineDesc d{};
                d.name                   = name;
                d.vs                     = { file, vsEntry, "vs_6_6" };
                d.ps                     = { file, psEntry, "ps_6_6" };
                d.cullMode               = D3D12_CULL_MODE_NONE;
                d.depthTest              = false;
                d.depthWrite             = false;
                d.renderTargetCount      = 2;
                d.renderTargetFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
                d.renderTargetFormats[1] = DXGI_FORMAT_R8_UNORM;
                d.blend[0]               = gfx::BlendState::premultiplied();
                d.blend[1]               = { true, D3D12_BLEND_ONE, D3D12_BLEND_ONE, D3D12_BLEND_OP_MAX,
                                             D3D12_BLEND_ONE, D3D12_BLEND_ONE, D3D12_BLEND_OP_MAX,
                                             D3D12_COLOR_WRITE_ENABLE_ALL };
                return pc.createGraphics(d);
            };
            m_rainDistant = makeRainGfx("Weather.RainDistant", "RainDistantVS", "RainDistantPS");
            m_rainStreak  = makeRainGfx("Weather.RainStreak",  "RainStreakVS",  "RainStreakPS");
            m_rainSplash  = makeRainGfx("Weather.RainSplash",  "RainSplashVS",  "RainSplashPS");
            m_flakeDraw   = makeRainGfx("Weather.Flakes", "FlakeVS", "FlakePS", "World/Flakes.hlsl");
            m_boltDraw    = makeRainGfx("Weather.Bolt",   "BoltVS",  "BoltPS",  "World/Flakes.hlsl");
        }

        void WeatherSystem::ensureRainBuffers()
        {
            if (!m_dropsBuf.isValid())
            {
                gfx::BufferDesc bd{};
                bd.size   = u64{ kMaxRainDrops } * 32u;
                bd.stride = 32u;
                bd.usage  = gfx::BufferUsage::ShaderResource | gfx::BufferUsage::UnorderedAccess;
                bd.name   = "Weather.RainDrops";
                m_dropsBuf = m_device.createBuffer(bd);
                m_rainInitialized = false;
            }
            if (!m_splashesBuf.isValid())
            {
                gfx::BufferDesc bd{};
                bd.size   = u64{ kMaxSplashes } * 32u;
                bd.stride = 32u;
                bd.usage  = gfx::BufferUsage::ShaderResource | gfx::BufferUsage::UnorderedAccess;
                bd.name   = "Weather.RainSplashes";
                m_splashesBuf = m_device.createBuffer(bd);
            }
            if (!m_splashCursorBuf.isValid())
            {
                gfx::BufferDesc bd{};
                bd.size   = 16u;
                bd.stride = 0u;
                bd.usage  = gfx::BufferUsage::ShaderResource | gfx::BufferUsage::UnorderedAccess;
                bd.name   = "Weather.SplashCursor";
                m_splashCursorBuf = m_device.createBuffer(bd);
            }
        }

        void WeatherSystem::ensureOcclusionTexture(RoofMap& map, const char* name)
        {
            if (map.texture.isValid()) return;
            gfx::TextureDesc td{};
            td.width      = RainOcclusionView::kResolution;
            td.height     = RainOcclusionView::kResolution;
            td.format     = DXGI_FORMAT_D32_FLOAT;
            td.usage      = gfx::TextureUsage::DepthStencil | gfx::TextureUsage::ShaderResource;
            td.clearDepth = 0.0f;
            td.name       = name;
            map.texture   = m_device.createTexture(td);
            map.valid     = false;
        }

        namespace
        {
            struct RainCullCB
            {
                Vec4 planes[kMaxViews * 6];
                u32  viewCount{ 0 };
                u32  instanceCount{ 0 };
                u32  maxPerView{ 0 };
                u32  pad0{ 0 };
                u32  viewFlags[8]{};
            };

            void extractFrustumPlanes(const Mat4& vp, Vec4 out[6]) noexcept
            {
                const auto& m = vp.m;
                const Vec4 r0(m._11, m._21, m._31, m._41);
                const Vec4 r1(m._12, m._22, m._32, m._42);
                const Vec4 r2(m._13, m._23, m._33, m._43);
                const Vec4 r3(m._14, m._24, m._34, m._44);
                const auto add4 = [](const Vec4& a, const Vec4& b) { return Vec4(a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w); };
                const auto sub4 = [](const Vec4& a, const Vec4& b) { return Vec4(a.x - b.x, a.y - b.y, a.z - b.z, a.w - b.w); };
                out[0] = add4(r3, r0);  // left
                out[1] = sub4(r3, r0);  // right
                out[2] = add4(r3, r1);  // bottom
                out[3] = sub4(r3, r1);  // top
                out[4] = r2;            // far (reversed-Z: z >= 0)
                out[5] = sub4(r3, r2);  // near (reversed-Z: z <= w)
                for (u32 i = 0; i < 6; ++i)
                {
                    const f32 len = std::sqrt(out[i].x * out[i].x + out[i].y * out[i].y + out[i].z * out[i].z);
                    if (len > 1e-6f)
                    {
                        const f32 inv = 1.0f / len;
                        out[i] = Vec4(out[i].x * inv, out[i].y * inv, out[i].z * inv, out[i].w * inv);
                    }
                }
            }
        }

        RainOcclusionFrame WeatherSystem::addOcclusionPass(gfx::RenderGraph& graph, const WorldViewCB& cb,
                                                           const WeatherValues& w, const RainOcclusionInputs& in)
        {
            RainOcclusionFrame out{};
            if (!w.active || !needsRoofs(w, in.stays)) return out;
            if ((in.instanceCount == 0 && !in.terrainArgs.isValid()) || !m_device.pipelines().get(in.clearCountsPso) ||
                !m_device.pipelines().get(in.cullPso) || !m_device.pipelines().get(in.shadowPso))
                return out;

            RoofMap& map = m_roofs[in.stays ? 1 : 0];
            ensureOcclusionTexture(map, in.stays ? "Weather.Roofs" : "Weather.RainOcclusion");

            // Keep snapped topY steady until camera Y drifts > 16 m so minor bobbing never re-renders the map.
            if (const f64 top = in.cameraWorld.y + RainOcclusionView::kTopOffset; !m_roofTopSet || std::abs(top - m_roofTop) > 16.0) m_roofTop = std::ceil(top);
            m_roofTopSet = true;

            const RainOcclusionView rv = buildRainOcclusionView(in.cameraWorld, in.renderOrigin, m_roofTop);
            const bool movedTexel = !map.valid ||
                                    rv.snappedCenter.x != map.center.x ||
                                    rv.snappedCenter.z != map.center.z ||
                                    rv.snappedCenter.y != map.center.y;
            const bool needsRender = movedTexel || (in.castersMoved && !in.stays) || (in.visibilityLayout != map.layout);

            const gfx::RGTexture occlTex = graph.importTexture(map.texture);
            out.boundsRel  = rv.boundsRel;
            out.depthRange = RainOcclusionView::kDepthRange;
            out.srv        = m_device.get(map.texture).srv;

            if (!needsRender)
            {
                out.depthTex = occlTex;
                return out;
            }

            map.valid  = true;
            map.center = rv.snappedCenter;
            map.layout = in.visibilityLayout;
            out.updatedThisFrame = true;

            // Build CullCB: view 0 rejects all instances; view 1 is the top-down ortho frustum (casters only).
            RainCullCB rainCull{};
            rainCull.viewCount     = 2;
            rainCull.instanceCount = in.instanceCount;
            rainCull.maxPerView    = in.instanceCount;
            rainCull.viewFlags[0]  = 0;
            rainCull.viewFlags[1]  = in.stays ? 1 | 64 : 1;  // shadow casters only; 64 only those that stay
            for (u32 p = 0; p < 6; ++p) rainCull.planes[p] = Vec4(0.0f, 0.0f, 0.0f, -1e9f);
            extractFrustumPlanes(rv.viewProj, &rainCull.planes[6]);

            WorldViewCB rainCb = cb;
            rainCb.cascadeViewProj[0] = rv.viewProj;
            rainCb.clusterLod[0]      = kInvalidIndex;

            constexpr u32 kDrawCmdStride = 24;
            struct RainOcclCullData { gfx::RGBuffer commands, counts; };
            const RainOcclCullData& rc = graph.addPass<RainOcclCullData>(in.stays ? "Roofs Cull" : "Rain Occlusion Cull", gfx::RGQueue::Graphics,
                [&](gfx::RGBuilder& b, RainOcclCullData& d) {
                    b.computePass();
                    d.commands = b.write(b.createBuffer("RainOccl.DrawCmds", { u64{ in.instanceCount } * 2 * kDrawCmdStride, kDrawCmdStride }), gfx::RGAccess::UnorderedAccess);
                    d.counts   = b.write(b.createBuffer("RainOccl.DrawCounts", { 32u, 0 }), gfx::RGAccess::UnorderedAccess);
                },
                [clearPso = in.clearCountsPso, cullPso = in.cullPso, rainCb, rainCull, count = in.instanceCount](const RainOcclCullData& d, gfx::RGContext& ctx) {
                    gfx::CommandList& cmd = ctx.cmd;
                    const u32 args[12] = {
                        ctx.uav(d.commands), ctx.uav(d.counts), kInvalidIndex,
                        0u, kInvalidIndex, kInvalidIndex, 0u,
                        kInvalidIndex, 0u, 0u, 0u, 0u
                    };
                    cmd.setPipeline(clearPso);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(rainCb);
                    cmd.setPassConstants(rainCull);
                    cmd.setPushConstants(args, 12);
                    cmd.dispatch(1);
                    cmd.uavBarrier(ctx.buffer(d.counts).resource.Get());
                    cmd.setPipeline(cullPso);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setPushConstants(args, 12);
                    cmd.dispatch((count + 63) / 64, 2, 1);
                });

            struct RainOcclDepthData { gfx::RGTexture depth; gfx::RGBuffer commands, counts, terrainList, terrainArgs; };
            const RainOcclDepthData& rd = graph.addPass<RainOcclDepthData>(in.stays ? "Roofs Depth" : "Rain Occlusion Depth", gfx::RGQueue::Graphics,
                [&](gfx::RGBuilder& b, RainOcclDepthData& d) {
                    d.depth    = b.write(occlTex, gfx::RGAccess::DepthWrite);
                    d.commands = b.read(rc.commands, gfx::RGAccess::IndirectArgs);
                    d.counts   = b.read(rc.counts, gfx::RGAccess::IndirectArgs);
                    b.read(in.indices, gfx::RGAccess::IndexBuffer);
                    b.read(in.vertices);
                    if (in.terrainArgs.isValid())
                    {
                        d.terrainList = b.read(in.terrainList);
                        d.terrainArgs = b.read(in.terrainArgs, gfx::RGAccess::IndirectArgs);
                    }
                    b.sideEffect();
                },
                [shadowPso = in.shadowPso, rainCb, rainCull, count = in.instanceCount, ibHandle = in.indexBufferHandle,
                 drawTerrain = in.drawTerrain, terrainUser = in.terrainUser](const RainOcclDepthData& d, gfx::RGContext& ctx) {
                    gfx::CommandList& cmd = ctx.cmd;
                    const D3D12_CPU_DESCRIPTOR_HANDLE dsv = ctx.dsv(d.depth);
                    cmd.clearDepthStencil(dsv, 0.0f);
                    cmd.setRenderTargets({}, &dsv);
                    cmd.setViewportAndScissor(RainOcclusionView::kResolution, RainOcclusionView::kResolution);
                    cmd.setPipeline(shadowPso);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(rainCb);
                    cmd.setPassConstants(rainCull);
                    cmd.setIndexBuffer(ctx.device().get(ibHandle));
                    cmd.setPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                    const u32 cascadeIdx = 0u;
                    cmd.setPushConstants(&cascadeIdx, 1);
                    cmd.executeIndirect(ctx.device().drawIndexedIndirectSignature(), count, ctx.buffer(d.commands),
                                        u64{ 1 } * count * kDrawCmdStride, &ctx.buffer(d.counts), 4u);
                    if (drawTerrain && d.terrainArgs.isValid()) drawTerrain(terrainUser, ctx);
                });

            out.depthTex = rd.depth;
            return out;
        }

        namespace
        {
            struct RainCB
            {
                Vec4 boxCenter;       // xyz: box center (rel renderOrigin), w: dt
                Vec4 boxHalf;         // xyz: half extents (18, 11, 18), w: exposureTime
                Vec4 camVel;          // xyz: clamped translational camera vel (m/s), w: rainIntensity
                Vec4 originDelta;     // xyz: renderOrigin - prevRenderOrigin, w: weatherClock
                u32  activeDrops;
                u32  maxSplashes;
                u32  flags;           // bit0: initDrops, bit1: splashesOn, bit2: resetSplashes
                u32  frameSeed;
                u32  dropsUav;
                u32  visDropsUav;
                u32  dropArgsUav;
                u32  splashesUav;
                u32  visSplashesUav;
                u32  splashArgsUav;
                u32  splashCursorUav;
                u32  sceneDepthSrv;
                u32  visDropsSrv;
                u32  visSplashesSrv;
                f32  windLateral;
                u32  pad0;
            };
            static_assert(sizeof(RainCB) == 128);
        }

        u32 WeatherSystem::addRainPasses(gfx::RenderGraph& graph, const WorldViewCB& cb, const WeatherValues& w,
                                         const RainRenderInputs& in, gfx::RGTexture& sceneColor, gfx::RGTexture& reactiveMask)
        {
            if (!w.active || w.rainIntensity <= 0.005f || !sceneColor.isValid() || !in.sceneDepth.isValid())
                return 0u;

            auto& pc = m_device.pipelines();
            if (!pc.get(m_rainClearArgs) || !pc.get(m_rainSim) || !pc.get(m_rainSplashSim) ||
                !pc.get(m_rainDistant) || !pc.get(m_rainStreak) || !pc.get(m_rainSplash))
                return 0u;

            ensureRainBuffers();

            const u32 maxDrops    = std::clamp(in.maxDrops, 4096u, kMaxRainDrops);
            const u32 activeDrops = std::clamp(static_cast<u32>(std::round(static_cast<f32>(maxDrops) * std::clamp(w.rainIntensity, 0.05f, 1.0f))), 1024u, kMaxRainDrops);
            const f32 stepDt      = std::clamp(in.dt, 0.0f, 0.05f);

            const bool initNow    = !m_rainInitialized || in.cameraCut;
            const Vec3 originDelta = initNow ? Vec3(0.0f) : (in.renderOrigin - m_prevRenderOrigin).toFloat();
            Vec3 camVel(0.0f);
            if (!initNow && stepDt > 1e-4f)
            {
                camVel = (in.cameraWorld - m_prevCamWorld).toFloat() * (1.0f / stepDt);
                const f32 speed = camVel.length();
                if (speed > 20.0f) camVel = camVel * (20.0f / speed);
            }
            m_prevCamWorld     = in.cameraWorld;
            m_prevRenderOrigin = in.renderOrigin;
            m_rainInitialized  = true;
            m_rainFrameSeed    = in.deterministic ? (m_rainFrameSeed + 1u) : (m_rainFrameSeed * 1664525u + 1013904223u);

            const Vec3 camRel = (in.cameraWorld - in.renderOrigin).toFloat();
            RainCB rcb{};
            rcb.boxCenter   = Vec4(camRel.x, camRel.y + 2.0f, camRel.z, stepDt);
            rcb.boxHalf     = Vec4(18.0f, 11.0f, 18.0f, 1.0f / 60.0f);
            rcb.camVel      = Vec4(camVel.x, camVel.y, camVel.z, std::clamp(w.rainIntensity, 0.0f, 1.0f));
            rcb.originDelta = Vec4(originDelta.x, originDelta.y, originDelta.z, w.weatherClock);
            rcb.activeDrops = activeDrops;
            rcb.maxSplashes = kMaxSplashes;
            rcb.flags       = (initNow ? 1u : 0u) | (in.splashesOn ? 2u : 0u) | (initNow ? 4u : 0u);
            rcb.frameSeed   = m_rainFrameSeed;
            rcb.windLateral = std::clamp(w.windSpeed / 12.0f, 0.0f, 3.0f) * 2.6f;

            const gfx::RGBuffer dropsBuf   = graph.importBuffer(m_dropsBuf);
            const gfx::RGBuffer splashesBuf = graph.importBuffer(m_splashesBuf);
            const gfx::RGBuffer cursorBuf  = graph.importBuffer(m_splashCursorBuf);

            // Pass 1: Simulate wrapping rain box + occlusion + splash spawn + per-drop lighting + compaction.
            struct RainSimData
            {
                gfx::RGBuffer  drops, visDrops, dropArgs, splashes, visSplashes, splashArgs, cursor;
                gfx::RGTexture rainOccl, atlas, vsmPool, ddgiIrr, ddgiVis, skyEnv, skyEnvPrev, cloudShadow, cloudShadowFar;
                gfx::RGBuffer  vsmTable, vsmTags, ddgiProbe, clusterGrid, clusterList, skySh, skyShPrev;
            };
            const RainSimData& sim = graph.addPass<RainSimData>("Rain Sim", gfx::RGQueue::Graphics,
                [&](gfx::RGBuilder& b, RainSimData& d) {
                    b.computePass();
                    d.drops       = b.write(dropsBuf, gfx::RGAccess::UnorderedAccess);
                    d.visDrops    = b.write(b.createBuffer("Weather.VisDrops", { u64{ activeDrops } * 32u, 32u }), gfx::RGAccess::UnorderedAccess);
                    d.dropArgs    = b.write(b.createBuffer("Weather.DropArgs", { 32u, 0u }), gfx::RGAccess::UnorderedAccess);
                    d.splashes    = b.write(splashesBuf, gfx::RGAccess::UnorderedAccess);
                    d.visSplashes = b.write(b.createBuffer("Weather.VisSplashes", { u64{ kMaxSplashes } * 32u, 32u }), gfx::RGAccess::UnorderedAccess);
                    d.splashArgs  = b.write(b.createBuffer("Weather.SplashArgs", { 32u, 0u }), gfx::RGAccess::UnorderedAccess);
                    d.cursor      = b.write(cursorBuf, gfx::RGAccess::UnorderedAccess);
                    if (in.rainOccl.isValid())       d.rainOccl       = b.read(in.rainOccl);
                    if (in.shadowAtlas.isValid())    d.atlas          = b.read(in.shadowAtlas);
                    if (in.vsmPool.isValid())        d.vsmPool        = b.read(in.vsmPool);
                    if (in.vsmTable.isValid())       d.vsmTable       = b.read(in.vsmTable);
                    if (in.vsmTags.isValid())        d.vsmTags        = b.read(in.vsmTags);
                    if (in.ddgiIrr.isValid())        d.ddgiIrr        = b.read(in.ddgiIrr);
                    if (in.ddgiVis.isValid())        d.ddgiVis        = b.read(in.ddgiVis);
                    if (in.ddgiProbe.isValid())      d.ddgiProbe      = b.read(in.ddgiProbe);
                    if (in.clusterGrid.isValid())    d.clusterGrid    = b.read(in.clusterGrid);
                    if (in.clusterList.isValid())    d.clusterList    = b.read(in.clusterList);
                    if (in.skyEnv.isValid())         d.skyEnv         = b.read(in.skyEnv);
                    if (in.skySh.isValid())          d.skySh          = b.read(in.skySh);
                    if (in.skyEnvPrev.isValid())     d.skyEnvPrev     = b.read(in.skyEnvPrev);
                    if (in.skyShPrev.isValid())      d.skyShPrev      = b.read(in.skyShPrev);
                    if (in.cloudShadow.isValid())    d.cloudShadow    = b.read(in.cloudShadow);
                    if (in.cloudShadowFar.isValid()) d.cloudShadowFar = b.read(in.cloudShadowFar);
                },
                [this, cb, rcb, activeDrops, splashesOn = in.splashesOn](const RainSimData& d, gfx::RGContext& ctx) mutable {
                    gfx::CommandList& cmd = ctx.cmd;
                    WorldViewCB viewCb = cb;
                    if (d.atlas.isValid())       viewCb.shadowAtlasSrv    = ctx.srv(d.atlas);
                    if (d.vsmPool.isValid())
                    {
                        viewCb.vsmPoolSrv      = ctx.srv(d.vsmPool);
                        viewCb.vsmPageTableSrv = ctx.srv(d.vsmTable);
                        viewCb.vsmTagSrv       = ctx.srv(d.vsmTags);
                    }
                    if (d.ddgiIrr.isValid())
                    {
                        viewCb.ddgiIrradianceSrv = ctx.srv(d.ddgiIrr);
                        viewCb.ddgiVisibilitySrv = ctx.srv(d.ddgiVis);
                        if (d.ddgiProbe.isValid()) viewCb.ddgiProbeSrv = ctx.srv(d.ddgiProbe);
                    }
                    if (d.clusterGrid.isValid())
                    {
                        viewCb.clusterGridSrv  = ctx.srv(d.clusterGrid);
                        viewCb.clusterIndexSrv = ctx.srv(d.clusterList);
                    }
                    rcb.dropsUav        = ctx.uav(d.drops);
                    rcb.visDropsUav     = ctx.uav(d.visDrops);
                    rcb.dropArgsUav     = ctx.uav(d.dropArgs);
                    rcb.splashesUav     = ctx.uav(d.splashes);
                    rcb.visSplashesUav  = ctx.uav(d.visSplashes);
                    rcb.splashArgsUav   = ctx.uav(d.splashArgs);
                    rcb.splashCursorUav = ctx.uav(d.cursor);

                    cmd.setPipeline(m_rainClearArgs);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(viewCb);
                    cmd.setPassConstants(rcb);
                    cmd.dispatch(1);
                    cmd.uavBarrier(ctx.buffer(d.dropArgs).resource.Get());
                    cmd.uavBarrier(ctx.buffer(d.splashArgs).resource.Get());
                    cmd.uavBarrier(ctx.buffer(d.cursor).resource.Get());

                    cmd.setPipeline(m_rainSim);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setPassConstants(rcb);
                    cmd.dispatch((((rcb.flags & 1u) != 0u ? kMaxRainDrops : activeDrops) + 63u) / 64u);

                    if (splashesOn)
                    {
                        cmd.uavBarrier(ctx.buffer(d.splashes).resource.Get());
                        cmd.setPipeline(m_rainSplashSim);
                        if (!cmd.hasValidPipeline()) return;
                        cmd.setPassConstants(rcb);
                        cmd.dispatch((kMaxSplashes + 63u) / 64u);
                    }
                });

            // Pass 2: Render distant rain veil + motion-blurred rain streaks + splash flipbook into HDR sceneColor + reactiveMask.
            const bool hadReactive = reactiveMask.isValid();
            struct RainRenderData
            {
                gfx::RGTexture color, reactive, depth, skyEnv, skyEnvPrev;
                gfx::RGBuffer  visDrops, dropArgs, visSplashes, splashArgs;
            };
            const RainRenderData& rr = graph.addPass<RainRenderData>("Rain Render", gfx::RGQueue::Graphics,
                [&](gfx::RGBuilder& b, RainRenderData& d) {
                    d.color = b.write(sceneColor, gfx::RGAccess::RenderTarget);
                    if (hadReactive)
                    {
                        d.reactive = b.write(reactiveMask, gfx::RGAccess::RenderTarget);
                    }
                    else
                    {
                        gfx::RGTextureDesc rd{};
                        rd.width  = in.width;
                        rd.height = in.height;
                        rd.format = DXGI_FORMAT_R8_UNORM;
                        d.reactive = b.write(b.createTexture("ReactiveMask", rd), gfx::RGAccess::RenderTarget);
                    }
                    d.depth       = b.read(in.sceneDepth);
                    d.visDrops    = b.read(sim.visDrops);
                    d.dropArgs    = b.read(sim.dropArgs, gfx::RGAccess::IndirectArgs);
                    d.visSplashes = b.read(sim.visSplashes);
                    d.splashArgs  = b.read(sim.splashArgs, gfx::RGAccess::IndirectArgs);
                    if (in.skyEnv.isValid())     d.skyEnv     = b.read(in.skyEnv);
                    if (in.skyEnvPrev.isValid()) d.skyEnvPrev = b.read(in.skyEnvPrev);
                },
                [this, cb, rcb, w = in.width, h = in.height, hadReactive, splashesOn = in.splashesOn](const RainRenderData& d, gfx::RGContext& ctx) mutable {
                    gfx::CommandList& cmd = ctx.cmd;
                    const D3D12_CPU_DESCRIPTOR_HANDLE rtvs[2] = { ctx.rtv(d.color), ctx.rtv(d.reactive) };
                    if (!hadReactive)
                    {
                        const f32 zero[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
                        cmd.clearRenderTarget(rtvs[1], zero);
                    }
                    cmd.setRenderTargets(rtvs, nullptr);
                    cmd.setViewportAndScissor(w, h);
                    cmd.setPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

                    rcb.sceneDepthSrv  = ctx.srv(d.depth);
                    rcb.visDropsSrv    = ctx.srv(d.visDrops);
                    rcb.visSplashesSrv = ctx.srv(d.visSplashes);

                    // 1. Cheap distant rain sheet beyond the near particle box
                    cmd.setPipeline(m_rainDistant);
                    if (cmd.hasValidPipeline())
                    {
                        cmd.setViewConstants(cb);
                        cmd.setPassConstants(rcb);
                        cmd.draw(3);
                    }

                    // 2. Motion-blurred GPU rain streaks
                    cmd.setPipeline(m_rainStreak);
                    if (cmd.hasValidPipeline())
                    {
                        cmd.setViewConstants(cb);
                        cmd.setPassConstants(rcb);
                        cmd.executeIndirect(ctx.device().drawIndirectSignature(), 1, ctx.buffer(d.dropArgs), 0, nullptr, 0);
                    }

                    // 3. Occlusion-driven surface splash crown flipbook
                    if (splashesOn)
                    {
                        cmd.setPipeline(m_rainSplash);
                        if (cmd.hasValidPipeline())
                        {
                            cmd.setViewConstants(cb);
                            cmd.setPassConstants(rcb);
                            cmd.executeIndirect(ctx.device().drawIndirectSignature(), 1, ctx.buffer(d.splashArgs), 0, nullptr, 0);
                        }
                    }
                });

            sceneColor   = rr.color;
            reactiveMask = rr.reactive;
            return activeDrops;
        }

        gfx::RGTexture WeatherSystem::addLensPass(gfx::RenderGraph& graph, const WorldViewCB& cb, const WeatherValues& w,
                                                  gfx::RGTexture srcColor, gfx::RGTexture skyEnv, gfx::RGTexture skyEnvPrev,
                                                  u32 outWidth, u32 outHeight)
        {
            if (!w.active || w.rainIntensity <= 0.005f || !srcColor.isValid() || !m_device.pipelines().get(m_rainLens))
                return srcColor;

            struct LensData { gfx::RGTexture src, dst, skyEnv, skyEnvPrev; };
            const LensData& ld = graph.addPass<LensData>("Rain On Camera", gfx::RGQueue::Graphics,
                [&](gfx::RGBuilder& b, LensData& d) {
                    b.computePass();
                    gfx::RGTextureDesc td{};
                    td.width  = outWidth;
                    td.height = outHeight;
                    td.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                    d.src = b.read(srcColor);
                    d.dst = b.write(b.createTexture("Weather.LensColor", td), gfx::RGAccess::UnorderedAccess);
                    if (skyEnv.isValid())     d.skyEnv     = b.read(skyEnv);
                    if (skyEnvPrev.isValid()) d.skyEnvPrev = b.read(skyEnvPrev);
                },
                [this, cb, outWidth, outHeight, rain = w.rainIntensity, clock = w.weatherClock](const LensData& d, gfx::RGContext& ctx) {
                    gfx::CommandList& cmd = ctx.cmd;
                    cmd.setPipeline(m_rainLens);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    const u32 args[6] = {
                        ctx.srv(d.src), ctx.uav(d.dst),
                        outWidth, outHeight,
                        std::bit_cast<u32>(rain), std::bit_cast<u32>(clock)
                    };
                    cmd.setPushConstants(args, 6);
                    cmd.dispatch((outWidth + 7u) / 8u, (outHeight + 7u) / 8u);
                });
            return ld.dst;
        }

        bool WeatherSystem::needsRoofs(const WeatherValues& w, bool stays) noexcept
        {
            return stays ? w.flakes > 0.0f || w.snowCover > 0.0f || w.dustCover > 0.0f : w.wetness > 0.0f || w.rainIntensity > 0.0f || w.puddleLevel > 0.0f;
        }

        WeatherValues WeatherSystem::update(const world::EnvironmentComponent& env, const RenderSettings& settings,
                                            f32 dt, bool cameraCut, const WeatherGoal& goal)
        {
            m_values = m_blender.step(env, settings.weather, settings.weatherOverride, settings.weatherDemo,
                                      dt, settings.deterministic, cameraCut, goal);
            return m_values;
        }

        // ---- T26.1: Flakes.hlsl ------------------------------------------------------------------------------------------
        namespace
        {
            struct FlakeCB
            {
                Vec4 corner[2], size[2], phase[2], way[2];
                Vec4 velocity, camVel, color, look;
                u32  count0, count1, visUav, argsUav;
                u32  visSrv, depthSrv, boltSrv, frame;
                Vec4 bolt;
            };
            static_assert(sizeof(FlakeCB) == 240);
        }

        u32 WeatherSystem::addAirPasses(gfx::RenderGraph& graph, const WorldViewCB& cb, const WeatherValues& w, const RainRenderInputs& in, std::span<const world::WeatherStrike> strikes,
                                        const Vec3& boltLight, gfx::RGTexture& sceneColor, gfx::RGTexture& reactiveMask)
        {
            auto& pc = m_device.pipelines();
            const bool flakes = w.flakes > 0.003f && pc.get(m_flakeClear) && pc.get(m_flakeSim) && pc.get(m_flakeDraw);
            if (!flakes) m_flakesSeen = false;

            // The bolts of this moment: one after the other in one list, each as bright as its stroke.
            m_bolt.clear();
            f32 brightest = 0.0f;
            if (pc.get(m_boltDraw))
                for (const world::WeatherStrike& s : strikes)
                {
                    const f32 light = s.light();
                    if (!s.bolt || s.dark() || light < 0.01f || m_bolt.size() > 4096) continue;
                    world::makeBolt(s, in.renderOrigin, m_bolt);
                    brightest = (std::max)(brightest, light);
                }
            const u32 pieces = static_cast<u32>(m_bolt.size());
            if ((!flakes && pieces == 0) || !sceneColor.isValid() || !in.sceneDepth.isValid()) return 0u;

            const f32 dt = std::clamp(in.dt, 0.0f, 0.05f);
            const Vec3 camRel = (in.cameraWorld - in.renderOrigin).toFloat();
            FlakeCB fc{};
            const u32 wantedFlakes = flakes ? std::clamp(static_cast<u32>(static_cast<f32>((std::min)(in.maxDrops, kMaxRainDrops)) * w.flakes), 256u, kMaxRainDrops) : 0u;
            fc.count0 = wantedFlakes * 9u / 20u;
            fc.count1 = wantedFlakes - fc.count0;
            const f32 drift = std::clamp(w.windSpeed, 0.0f, 36.0f) * w.flakeDrift;
            const Vec3 velocity{ cb.treeWind.x * drift, -w.flakeFall, cb.treeWind.y * drift };
            Vec3 camVel{};
            if (m_flakesSeen && dt > 1e-4f && !in.cameraCut)
            {
                camVel = (in.cameraWorld - m_flakeCamera).toFloat() * (1.0f / dt);
                if (const f32 speed = camVel.length(); speed > 20.0f) camVel = camVel * (20.0f / speed);
            }
            m_flakeCamera = in.cameraWorld;
            m_flakesSeen  = flakes;
            for (u32 b = 0; b < 2; ++b)
            {
                const DVec3 size = b == 0 ? DVec3{ 12.0, 8.0, 12.0 } : DVec3{ 40.0, 20.0, 40.0 };
                const DVec3 corner = in.cameraWorld - size * 0.5;
                const auto wrap = [](f64 v, f64 m) { return v - m * std::floor(v / m); };
                DVec3& way = m_flakeWay[b];
                way = { wrap(way.x + velocity.x * dt / size.x, 16.0), wrap(way.y + velocity.y * dt / size.y, 16.0), wrap(way.z + velocity.z * dt / size.z, 16.0) };
                fc.corner[b] = Vec4(camRel - size.toFloat() * 0.5f, 0.0f);
                fc.size[b]   = Vec4(size.toFloat(), 0.0f);
                fc.phase[b]  = Vec4(static_cast<f32>(wrap(corner.x / size.x, 1.0)), static_cast<f32>(wrap(corner.y / size.y, 1.0)), static_cast<f32>(wrap(corner.z / size.z, 1.0)), 0.0f);
                fc.way[b]    = Vec4(way.toFloat(), 0.0f);
            }
            fc.velocity = Vec4(velocity, 1.0f / 100.0f);
            fc.camVel   = Vec4(camVel, std::fmod(w.weatherClock, 4096.0f));
            fc.color    = Vec4(w.flakeColor, w.flakeGlow);
            fc.look     = Vec4(std::clamp(w.flakeSize, 0.3f, 80.0f) * 0.001f, 0.10f + 0.30f * w.flakeDrift, 0.92f, 0.0f);
            fc.frame    = cb.frameIndex;
            fc.bolt     = Vec4(boltLight * brightest, 0.0f);
            fc.visUav = fc.argsUav = fc.visSrv = fc.depthSrv = fc.boltSrv = kInvalidIndex;
            if (pieces > 0) fc.boltSrv = m_device.uploadFrameStructured(m_bolt.data(), pieces);

            struct SimData { gfx::RGBuffer vis, args, vsmTable, vsmTags, ddgiProbe, clusterGrid, clusterList, skySh, skyShPrev; gfx::RGTexture depth, rainOccl, atlas, vsmPool, ddgiIrr, ddgiVis, skyEnv, skyEnvPrev, cloudShadow, cloudShadowFar; };
            gfx::RGBuffer vis{}, args{};
            if (flakes)
            {
                const SimData& sim = graph.addPass<SimData>("Flakes", gfx::RGQueue::Graphics,
                    [&](gfx::RGBuilder& b, SimData& d) {
                        b.computePass();
                        d.vis   = b.write(b.createBuffer("Weather.VisFlakes", { u64{ wantedFlakes } * 32u, 32u }), gfx::RGAccess::UnorderedAccess);
                        d.args  = b.write(b.createBuffer("Weather.FlakeArgs", { 32u, 0u }), gfx::RGAccess::UnorderedAccess);
                        d.depth = b.read(in.sceneDepth);
                        const auto read = [&b](auto& to, auto from) { if (from.isValid()) to = b.read(from); };
                        read(d.rainOccl, in.roofs);       read(d.atlas, in.shadowAtlas);         read(d.vsmPool, in.vsmPool);
                        read(d.vsmTable, in.vsmTable);       read(d.vsmTags, in.vsmTags);           read(d.ddgiIrr, in.ddgiIrr);
                        read(d.ddgiVis, in.ddgiVis);         read(d.ddgiProbe, in.ddgiProbe);       read(d.clusterGrid, in.clusterGrid);
                        read(d.clusterList, in.clusterList); read(d.skyEnv, in.skyEnv);             read(d.skySh, in.skySh);
                        read(d.skyEnvPrev, in.skyEnvPrev);   read(d.skyShPrev, in.skyShPrev);       read(d.cloudShadow, in.cloudShadow);
                        read(d.cloudShadowFar, in.cloudShadowFar);
                    },
                    [this, cb, fc, groups = (wantedFlakes + 63u) / 64u](const SimData& d, gfx::RGContext& ctx) mutable {
                        gfx::CommandList& cmd = ctx.cmd;
                        WorldViewCB view = cb;
                        if (d.atlas.isValid()) view.shadowAtlasSrv = ctx.srv(d.atlas);
                        if (d.vsmPool.isValid())
                        {
                            view.vsmPoolSrv      = ctx.srv(d.vsmPool);
                            view.vsmPageTableSrv = ctx.srv(d.vsmTable);
                            view.vsmTagSrv       = ctx.srv(d.vsmTags);
                        }
                        if (d.ddgiIrr.isValid())
                        {
                            view.ddgiIrradianceSrv = ctx.srv(d.ddgiIrr);
                            view.ddgiVisibilitySrv = ctx.srv(d.ddgiVis);
                            if (d.ddgiProbe.isValid()) view.ddgiProbeSrv = ctx.srv(d.ddgiProbe);
                        }
                        if (d.clusterGrid.isValid())
                        {
                            view.clusterGridSrv  = ctx.srv(d.clusterGrid);
                            view.clusterIndexSrv = ctx.srv(d.clusterList);
                        }
                        fc.visUav   = ctx.uav(d.vis);
                        fc.argsUav  = ctx.uav(d.args);
                        fc.depthSrv = ctx.srv(d.depth);
                        cmd.setPipeline(m_flakeClear);
                        if (!cmd.hasValidPipeline()) return;
                        cmd.setViewConstants(view);
                        cmd.setPassConstants(fc);
                        cmd.dispatch(1);
                        cmd.uavBarrier(ctx.buffer(d.args).resource.Get());
                        cmd.setPipeline(m_flakeSim);
                        if (!cmd.hasValidPipeline()) return;
                        cmd.setPassConstants(fc);
                        cmd.dispatch(groups);
                    });
                vis  = sim.vis;
                args = sim.args;
            }

            const bool hadReactive = reactiveMask.isValid();
            struct DrawData { gfx::RGTexture color, reactive, depth; gfx::RGBuffer vis, args; };
            const DrawData& dd = graph.addPass<DrawData>(flakes ? "Flakes Draw" : "Lightning", gfx::RGQueue::Graphics,
                [&](gfx::RGBuilder& b, DrawData& d) {
                    d.color = b.write(sceneColor, gfx::RGAccess::RenderTarget);
                    if (hadReactive) d.reactive = b.write(reactiveMask, gfx::RGAccess::RenderTarget);
                    else
                    {
                        gfx::RGTextureDesc rd{};
                        rd.width   = in.width;
                        rd.height  = in.height;
                        rd.format  = DXGI_FORMAT_R8_UNORM;
                        d.reactive = b.write(b.createTexture("ReactiveMask", rd), gfx::RGAccess::RenderTarget);
                    }
                    d.depth = b.read(in.sceneDepth);
                    if (vis.isValid())
                    {
                        d.vis  = b.read(vis);
                        d.args = b.read(args, gfx::RGAccess::IndirectArgs);
                    }
                },
                [this, cb, fc, pieces, width = in.width, height = in.height, hadReactive](const DrawData& d, gfx::RGContext& ctx) mutable {
                    gfx::CommandList& cmd = ctx.cmd;
                    const D3D12_CPU_DESCRIPTOR_HANDLE rtvs[2] = { ctx.rtv(d.color), ctx.rtv(d.reactive) };
                    if (!hadReactive)
                    {
                        const f32 zero[4]{};
                        cmd.clearRenderTarget(rtvs[1], zero);
                    }
                    cmd.setRenderTargets(rtvs, nullptr);
                    cmd.setViewportAndScissor(width, height);
                    cmd.setPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                    fc.depthSrv = ctx.srv(d.depth);
                    if (pieces > 0)
                    {
                        cmd.setPipeline(m_boltDraw);
                        if (cmd.hasValidPipeline())
                        {
                            cmd.setViewConstants(cb);
                            cmd.setPassConstants(fc);
                            cmd.draw(6, pieces);
                        }
                    }
                    if (d.vis.isValid())
                    {
                        fc.visSrv = ctx.srv(d.vis);
                        cmd.setPipeline(m_flakeDraw);
                        if (cmd.hasValidPipeline())
                        {
                            cmd.setViewConstants(cb);
                            cmd.setPassConstants(fc);
                            cmd.executeIndirect(ctx.device().drawIndirectSignature(), 1, ctx.buffer(d.args), 0, nullptr, 0);
                        }
                    }
                });
            sceneColor   = dd.color;
            reactiveMask = dd.reactive;
            return wantedFlakes;
        }

        Vec4 WeatherSystem::greyLight(const WeatherValues& w) noexcept
        {
            const f32 bright = w.sunTint.x * 0.2126f + w.sunTint.y * 0.7152f + w.sunTint.z * 0.0722f;
            return Vec4(w.sunTint * (1.0f / (std::max)(bright, 1e-3f)), w.active && w.own ? std::clamp(w.greyLight, 0.0f, 1.0f) : 0.0f);
        }

        void WeatherSystem::applyToEnvironment(const WeatherValues& w, world::EnvironmentComponent& effectiveEnv,
                                               Vec3& sunColor) noexcept
        {
            if (!w.active) return;
            effectiveEnv.cloudCoverage    = w.cloudCoverage;
            effectiveEnv.cloudType        = w.cloudType;
            effectiveEnv.cloudDensity     = w.cloudDensity;
            effectiveEnv.cirrusCoverage   = w.cirrusCoverage;
            effectiveEnv.heightFogDensity = w.heightFogDensity;
            effectiveEnv.fogDensity       = w.fogDensity;
            effectiveEnv.fogNoise         = w.fogNoise;
            effectiveEnv.fogAlbedo        = w.fogAlbedo;
            effectiveEnv.cloudWindSpeed   = w.windSpeed;
            sunColor                      = sunColor * w.sunIntensityScale;
            if (w.own)  // T26.1
            {
                sunColor = sunColor * w.sunTint;
                effectiveEnv.exposureEV += w.brightness;
                if (w.fogHeight > 0.0f) effectiveEnv.heightFogFalloff = kLn2 / w.fogHeight;
            }
        }

        void WeatherSystem::fillViewConstants(WorldViewCB& cb, const WeatherValues& w, const RenderSettings& settings,
                                              u32 rainOcclSrv, u32 roofsSrv, const Vec4& rainOcclBounds, f32 rainOcclDepthRange) noexcept
        {
            cb.roofs[0] = roofsSrv;
            if (!w.active || (!needsRoofs(w, false) && !needsRoofs(w, true)))
            {
                cb.weatherParams      = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
                cb.rainOcclBounds     = Vec4(0.0f, 0.0f, 1.0f, 0.0f);
                cb.rainOcclSrv        = kInvalidIndex;
                cb.weatherFlags       = 0u;
                cb.rainOcclDepthRange = RainOcclusionView::kDepthRange;
                return;
            }
            cb.weatherParams      = Vec4(w.wetness, w.rainIntensity, w.puddleLevel, w.weatherClock);
            cb.rainOcclBounds     = rainOcclBounds;
            cb.rainOcclSrv        = rainOcclSrv;
            cb.weatherFlags       = (rainOcclSrv != kInvalidIndex ? 1u : 0u) |
                                    (settings.rainSplashes ? 2u : 0u) |
                                    (settings.rainOnCamera ? 4u : 0u);
            cb.rainOcclDepthRange = rainOcclDepthRange;
        }
    }
}
