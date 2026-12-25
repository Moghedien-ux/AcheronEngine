#include "AtmosphereRenderer.h"
#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Gfx/PipelineCache.h>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>

namespace acheron::render::detail
{
    using namespace gfx;

    namespace
    {
        // Earth-like atmosphere (km). Rayleigh/Mie/ozone coefficients from Hillaire 2020.
        constexpr f32 kPlanetRadius   = 6360.0f;
        constexpr f32 kAtmosphereTop  = 6460.0f;
        constexpr f32 kRayleighHeight = 8.0f;
        constexpr f32 kMieHeight      = 1.2f;
        constexpr f32 kOzoneCentre    = 25.0f;
        constexpr f32 kOzoneHalfWidth = 15.0f;
        constexpr f32 kAerialRangeKm  = 32.0f;
        const Vec3 kRayleighScattering{ 5.802e-3f, 13.558e-3f, 33.1e-3f };
        constexpr f32 kMieScattering  = 3.996e-3f;
        constexpr f32 kMieAbsorption  = 0.444e-3f;
        const Vec3 kOzoneAbsorption{ 0.650e-3f, 1.881e-3f, 0.085e-3f };

        u64 hashFloats(std::initializer_list<f32> v)
        {
            u64 h = 0xCBF29CE484222325ull;
            for (f32 f : v)
            {
                h ^= std::bit_cast<u32>(f);
                h *= 0x100000001B3ull;
            }
            return h;
        }

        // CPU copy of the transmittance integral (sun colour at the camera).
        Vec3 sunTransmittance(const WorldViewCB& cb, f32 altitudeKm, const Vec3& sunDir)
        {
            const f32 r = kPlanetRadius + altitudeKm;
            const f32 mu = sunDir.y;
            // ray-sphere tests from (0, r, 0) along (sqrt(1 - mu^2), mu, 0)
            const f32 bGround = r * mu, cGround = r * r - kPlanetRadius * kPlanetRadius;
            const f32 discG = bGround * bGround - cGround;
            if (discG >= 0.0f && -bGround - std::sqrt(discG) >= 0.0f) return Vec3(0.0f);  // below the horizon
            const f32 cTop = r * r - kAtmosphereTop * kAtmosphereTop;
            const f32 tTop = -bGround + std::sqrt((std::max)(bGround * bGround - cTop, 0.0f));
            constexpr int kSteps = 48;
            const f32 dt = tTop / kSteps;
            Vec3 depth(0.0f);
            const f32 s = std::sqrt((std::max)(1.0f - mu * mu, 0.0f));
            for (int i = 0; i < kSteps; ++i)
            {
                const f32 t = (i + 0.5f) * dt;
                const f32 px = s * t, py = r + mu * t;
                const f32 h = std::sqrt(px * px + py * py) - kPlanetRadius;
                const f32 rayD = std::exp(-(std::max)(h, 0.0f) / cb.atmoRayleigh.w);
                const f32 mieD = std::exp(-(std::max)(h, 0.0f) / cb.atmoMie.z);
                const f32 ozD = (std::max)(0.0f, 1.0f - std::fabs(h - cb.atmoOzone.w) / cb.atmoGround.w);
                depth.x += (cb.atmoRayleigh.x * rayD + (cb.atmoMie.x + cb.atmoMie.y) * mieD + cb.atmoOzone.x * ozD) * dt;
                depth.y += (cb.atmoRayleigh.y * rayD + (cb.atmoMie.x + cb.atmoMie.y) * mieD + cb.atmoOzone.y * ozD) * dt;
                depth.z += (cb.atmoRayleigh.z * rayD + (cb.atmoMie.x + cb.atmoMie.y) * mieD + cb.atmoOzone.z * ozD) * dt;
            }
            return Vec3(std::exp(-depth.x), std::exp(-depth.y), std::exp(-depth.z));
        }
    }

    AtmosphereRenderer::AtmosphereRenderer(GfxDevice& device) : m_device(device)
    {
        PipelineCache& pc = device.pipelines();
        auto cs = [&](const char* name, const char* file, const char* entry) {
            return pc.createCompute({ name, { file, entry, "cs_6_6" } });
        };
        m_transmittance = cs("Atmo.Transmittance", "World/Atmosphere.hlsl", "TransmittanceLutCS");
        m_multiScatter  = cs("Atmo.MultiScatter", "World/Atmosphere.hlsl", "MultiScatterLutCS");
        m_skyView       = cs("Atmo.SkyView", "World/Atmosphere.hlsl", "SkyViewLutCS");
        m_aerial        = cs("Atmo.Aerial", "World/Atmosphere.hlsl", "AerialPerspectiveCS");
        m_skyEnv        = cs("Atmo.SkyEnv", "World/Atmosphere.hlsl", "SkyEnvCS");
        m_skyEnvDown    = cs("Atmo.SkyEnvDown", "World/Atmosphere.hlsl", "SkyEnvDownCS");
        m_skySh         = cs("Atmo.SkySh", "World/Atmosphere.hlsl", "SkyShCS");
        m_fogMedia      = cs("Fog.Media", "World/Atmosphere.hlsl", "FogMediaCS");
        m_fogInject     = cs("Fog.Inject", "World/Atmosphere.hlsl", "FogInjectCS");
        m_rayMarch      = cs("GodRays.March", "World/GodRays.hlsl", "GodRayMarchCS");
        m_rayFilter     = cs("GodRays.Filter", "World/GodRays.hlsl", "GodRayFilterCS");
        m_rayApply      = cs("GodRays.Apply", "World/GodRays.hlsl", "GodRayApplyCS");
        m_fogLocalShadow = cs("Fog.LocalShadow", "World/Atmosphere.hlsl", "FogLocalShadowCS");  // T9.1
        m_fogIntegrate  = cs("Fog.Integrate", "World/Atmosphere.hlsl", "FogIntegrateCS");
        m_apply         = cs("Atmo.Apply", "World/Atmosphere.hlsl", "AtmosphereApplyCS");
        m_gtao          = cs("World.Gtao", "World/Gtao.hlsl", "GtaoCS");
        m_gtaoFarDepth  = cs("World.GtaoFarDepth", "World/Gtao.hlsl", "GtaoFarDepthCS");
        m_gtaoDenoise   = cs("World.GtaoDenoise", "World/Gtao.hlsl", "GtaoDenoiseCS");
        m_contactShadow = cs("World.ContactShadow", "World/Gtao.hlsl", "ContactShadowCS");
        m_cloudShapeNoise  = cs("Clouds.ShapeNoise", "World/Clouds.hlsl", "CloudShapeNoiseCS");
        m_cloudDetailNoise = cs("Clouds.DetailNoise", "World/Clouds.hlsl", "CloudDetailNoiseCS");
        m_cloudWeather     = cs("Clouds.Weather", "World/Clouds.hlsl", "CloudWeatherCS");
        m_cloudShadowPso   = cs("Clouds.Shadow", "World/Clouds.hlsl", "CloudShadowCS");
        m_cloudTrace       = cs("Clouds.Trace", "World/Clouds.hlsl", "CloudTraceCS");
        m_cloudTemporal    = cs("Clouds.Temporal", "World/Clouds.hlsl", "CloudTemporalCS");
        m_cirrusNoise      = cs("Clouds.CirrusNoise", "World/Clouds.hlsl", "CirrusNoiseCS");
        m_fogNoise         = cs("Fog.Noise", "World/Clouds.hlsl", "FogNoiseCS");

        auto tex2d = [&](u32 w, u32 h, u16 mips, const char* name) {
            TextureDesc td{};
            td.width     = w;
            td.height    = h;
            td.mipLevels = mips;
            td.format    = DXGI_FORMAT_R16G16B16A16_FLOAT;
            td.usage     = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess;
            td.name      = name;
            return device.createTexture(td);
        };
        m_transmittanceLut = tex2d(256, 64, 1, "Atmo.TransmittanceLut");
        m_multiScatterLut  = tex2d(32, 32, 1, "Atmo.MultiScatterLut");
        m_skyEnvTex[0]     = tex2d(kSkyEnvSize, kSkyEnvSize, kSkyEnvMips, "Atmo.SkyCapture0");
        m_skyEnvTex[1]     = tex2d(kSkyEnvSize, kSkyEnvSize, kSkyEnvMips, "Atmo.SkyCapture1");
        auto cloudTex = [&](TextureDimension dim, u32 size, u16 depth, DXGI_FORMAT format, const char* name, u16 mips = 1) {
            TextureDesc td{};
            td.mipLevels        = mips;
            td.dimension        = dim;
            td.width            = size;
            td.height           = size;
            td.depthOrArraySize = depth;
            td.format           = format;
            td.usage            = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess;
            td.name             = name;
            return device.createTexture(td);
        };
        m_cloudShapeTex   = cloudTex(TextureDimension::Texture3D, kCloudShapeSize, kCloudShapeSize, DXGI_FORMAT_R8G8B8A8_UNORM, "Clouds.ShapeNoise");
        m_cloudDetailTex  = cloudTex(TextureDimension::Texture3D, kCloudDetailSize, kCloudDetailSize, DXGI_FORMAT_R8G8B8A8_UNORM, "Clouds.DetailNoise");
        m_cloudWeatherTex = cloudTex(TextureDimension::Texture2D, kCloudWeatherSize, 1, DXGI_FORMAT_R8G8B8A8_UNORM, "Clouds.Weather");
        m_cloudShadowTex  = cloudTex(TextureDimension::Texture2D, kCloudShadowSize, 1, DXGI_FORMAT_R16_FLOAT, "Clouds.ShadowMap");
        m_cloudShadowFarTex = cloudTex(TextureDimension::Texture2D, kCloudShadowSize, 1, DXGI_FORMAT_R16_FLOAT, "Clouds.ShadowMapFar");
        m_cirrusTex       = cloudTex(TextureDimension::Texture2D, kCirrusSize, 1, DXGI_FORMAT_R8G8B8A8_UNORM, "Clouds.Cirrus", kCirrusMips);
        m_fogNoiseTex     = cloudTex(TextureDimension::Texture3D, kFogNoiseSize, kFogNoiseSize, DXGI_FORMAT_R8_UNORM, "Fog.Noise");
        BufferDesc bd{};
        bd.size   = 16 * 16;
        bd.stride = 16;
        bd.usage  = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess;
        bd.name   = "Atmo.SkySH";
        m_skyShBuffer[0] = device.createBuffer(bd);
        m_skyShBuffer[1] = device.createBuffer(bd);
    }

    AtmosphereRenderer::~AtmosphereRenderer()
    {
        for (auto& [id, v] : m_views)
        {
            for (gfx::TextureHandle h : { v->skyView, v->aerial, v->fog[0], v->fog[1], v->cloudColor[0], v->cloudColor[1], v->cloudDepth[0], v->cloudDepth[1], v->rays[0], v->rays[1] })
            {
                if (h.isValid()) m_device.destroy(h);
            }
        }
        m_views.clear();
        for (gfx::TextureHandle h : { m_transmittanceLut, m_multiScatterLut, m_skyEnvTex[0], m_skyEnvTex[1], m_cloudShapeTex, m_cloudDetailTex, m_cloudWeatherTex, m_cloudShadowTex, m_cloudShadowFarTex, m_cirrusTex, m_fogNoiseTex })
        {
            if (h.isValid()) m_device.destroy(h);
        }
        for (gfx::BufferHandle h : m_skyShBuffer)
            if (h.isValid()) m_device.destroy(h);
        auto& pc = m_device.pipelines();
        for (gfx::PipelineHandle h : { m_transmittance, m_multiScatter, m_skyView, m_aerial, m_skyEnv, m_skyEnvDown, m_skySh,
                                  m_fogMedia, m_fogInject, m_fogLocalShadow, m_fogIntegrate, m_apply, m_rayMarch, m_rayFilter, m_rayApply, m_gtao, m_gtaoFarDepth, m_gtaoDenoise, m_contactShadow, m_cloudShapeNoise, m_cloudDetailNoise,
                                  m_cloudWeather, m_cloudShadowPso, m_cloudTrace, m_cloudTemporal, m_cirrusNoise, m_fogNoise })
        {
            pc.destroy(h);
        }
    }

    bool AtmosphereRenderer::ready(PipelineHandle h) const
    {
        return h.isValid() && m_device.pipelines().get(h) != nullptr;
    }

    u32 AtmosphereRenderer::fogNoiseSrv() const
    {
        return ready(m_fogNoise) ? m_device.get(m_fogNoiseTex).srv : kInvalidIndex;
    }

    AtmosphereRenderer::ViewState& AtmosphereRenderer::view(u32 viewportId)
    {
        auto it = m_views.find(viewportId);
        if (it != m_views.end()) return *it->second;
        auto v = std::make_unique<ViewState>();
        TextureDesc sv{};
        sv.width  = 192;
        sv.height = 108;
        sv.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        sv.usage  = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess;
        sv.name   = std::format("Atmo.SkyViewLut_{}", viewportId);
        v->skyView = m_device.createTexture(sv);
        TextureDesc ap{};
        ap.dimension        = TextureDimension::Texture3D;
        ap.width            = 32;
        ap.height           = 32;
        ap.depthOrArraySize = 32;
        ap.format           = DXGI_FORMAT_R16G16B16A16_FLOAT;
        ap.usage            = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess;
        ap.name             = std::format("Atmo.AerialPerspective_{}", viewportId);
        v->aerial = m_device.createTexture(ap);
        ViewState& ref = *v;
        m_views.emplace(viewportId, std::move(v));
        return ref;
    }

    Vec3 AtmosphereRenderer::setupView(WorldViewCB& cb, const world::EnvironmentComponent& env, bool atmosphere, bool fog, bool clouds, bool cirrus, bool hasSun,
                                       const Vec3& sunDir, const Vec3& sunIlluminance, const Vec3& cameraPos, const DVec3& renderOrigin, f32 cameraTime, u32 viewportId,
                                       bool perspective, bool cameraCut, bool hasParticleFog)
    {
        ViewState& vs = view(viewportId);
        const bool lutPipes = ready(m_transmittance) && ready(m_multiScatter) && ready(m_skyView) && ready(m_skyEnv) && ready(m_skyEnvDown) &&
                              ready(m_skySh) && ready(m_apply);
        const bool physical = atmosphere && lutPipes;
        const bool fogOn = fog && perspective && ready(m_fogMedia) && ready(m_fogInject) && ready(m_fogIntegrate) && ready(m_apply) &&
                           (env.heightFogDensity > 0.0f || hasParticleFog);

        const f32 rayleigh = (std::max)(env.rayleighScale, 0.0f), mie = (std::max)(env.mieScale, 0.0f);
        const f32 altitudeKm = std::clamp(cameraPos.y * 0.001f, 0.0005f, kAtmosphereTop - kPlanetRadius - 1.0f);
        const f32 sunRadius = std::clamp(env.sunDiskDegrees, 0.0f, 5.0f) * 0.5f * kDegToRad;
        cb.sunIlluminance = Vec4(sunIlluminance, sunRadius);
        cb.atmoRayleigh   = Vec4(kRayleighScattering * rayleigh, kRayleighHeight);
        cb.atmoMie        = Vec4(kMieScattering * mie, kMieAbsorption * mie, kMieHeight, std::clamp(env.mieAnisotropy, 0.0f, 0.95f));
        cb.atmoOzone      = Vec4(kOzoneAbsorption * (rayleigh > 0.0f ? 1.0f : 0.0f), kOzoneCentre);
        cb.atmoGround     = Vec4(env.ground, kOzoneHalfWidth);
        cb.atmoParams     = Vec4(kPlanetRadius, kAtmosphereTop, altitudeKm, kAerialRangeKm);
        cb.fogParams      = Vec4((std::max)(env.heightFogDensity, 0.0f), (std::max)(env.heightFogFalloff, 1e-4f), env.heightFogBase,
                                 std::clamp(env.fogAnisotropy, -0.9f, 0.95f));
        cb.fogAlbedo      = Vec4(env.fogAlbedo, std::clamp(env.volumetricRange, 16.0f, 512.0f));
        cb.fogGrid        = Vec4(static_cast<f32>(m_fogGrid[0]), static_cast<f32>(m_fogGrid[1]), static_cast<f32>(m_fogGrid[2]), std::clamp(env.fogNoise, 0.0f, 1.0f));
        cb.transmittanceSrv = cb.multiScatterSrv = cb.skyViewSrv = cb.aerialSrv = kInvalidIndex;
        cb.skyEnvSrv = cb.skyShSrv = cb.fogSrv = cb.aoSrv = kInvalidIndex;
        cb.skyEnvMips = kSkyEnvMips;
        cb.skyEnvPrevSrv = cb.skyShPrevSrv = kInvalidIndex;
        cb.skyBlend = 1.0f;
        cb.atmoFlags  = 0;
        cb.skyZenith.w = physical ? (std::max)(env.skyLightIntensity, 0.0f) : env.ambientIntensity;

        m_frameParamHash = hashFloats({ cb.atmoRayleigh.x, cb.atmoRayleigh.y, cb.atmoRayleigh.z, cb.atmoMie.x, cb.atmoMie.y, cb.atmoOzone.x,
                                        env.ground.x, env.ground.y, env.ground.z });
        // T7.1: the sun direction is hashed on a ~0.1 degree grid (1/573 rad), so a flowing sun
        // rebuilds the sky-view LUT and the capture only when it has moved that far
        const Vec3 sunQ(std::round(sunDir.x * 573.0f), std::round(sunDir.y * 573.0f), std::round(sunDir.z * 573.0f));
        m_frameEnvHash = hashCombine(m_frameParamHash, hashFloats({ sunQ.x, sunQ.y, sunQ.z, sunIlluminance.x, sunIlluminance.y,
                                                                    sunIlluminance.z, std::round(altitudeKm * 100.0f), cb.atmoMie.w,
                                                                    hasSun ? 1.0f : 0.0f, cb.nightSky.x, cb.nightSky.y, cb.nightSky.z,
                                                                    cb.greyLight.w * cb.greyLight.x, cb.greyLight.w * cb.greyLight.z, cb.greyLight.w,
                                                                    cb.aurora.x, cb.aurora.w * std::floor(cb.auroraTop.w * 0.25f) }));  // T26.1: the northern lights move slowly
        vs.fogThisFrame = fogOn;
        if (cameraCut || !fogOn) vs.fogValid = false;

        if (physical)
        {
            cb.atmoFlags       |= kAtmoPhysicalSky | (perspective ? kAtmoAerial : 0u);
            cb.transmittanceSrv = m_device.get(m_transmittanceLut).srv;
            cb.multiScatterSrv  = m_device.get(m_multiScatterLut).srv;
            // T7.1: advance the old->new capture blend once per frame (the first view of a frame sees a new time)
            if (cameraTime != m_blendTime)
            {
                if (m_blendTime >= 0.0f) m_skyBlend = (std::min)(m_skyBlend + std::clamp(cameraTime - m_blendTime, 0.0f, 0.25f) / kSkyBlendSeconds, 1.0f);
                m_blendTime = cameraTime;
            }
            cb.skyEnvSrv        = m_device.get(m_skyEnvTex[m_envFront]).srv;
            cb.skyShSrv         = m_device.get(m_skyShBuffer[m_envFront]).srv;
            cb.skyEnvPrevSrv    = m_device.get(m_skyEnvTex[m_envFront ^ 1u]).srv;
            cb.skyShPrevSrv     = m_device.get(m_skyShBuffer[m_envFront ^ 1u]).srv;
            cb.skyBlend         = m_skyBlend;
            cb.skyViewSrv       = m_device.get(vs.skyView).srv;
            cb.aerialSrv        = perspective ? m_device.get(vs.aerial).srv : kInvalidIndex;
        }
        if (fogOn) cb.atmoFlags |= kAtmoFogVolume;

        // ---- volumetric clouds --------------------------------------------------------------
        const bool cloudPipes = ready(m_cloudShapeNoise) && ready(m_cloudDetailNoise) && ready(m_cloudWeather) && ready(m_cloudShadowPso) &&
                                ready(m_cloudTrace) && ready(m_cloudTemporal);
        const bool cloudsOn = clouds && env.volumetricClouds && physical && perspective && cloudPipes && env.cloudCoverage > 0.0f &&
                              env.cloudDensity > 0.0f;
        cb.cloudShapeSrv = cb.cloudDetailSrv = cb.cloudWeatherSrv = cb.cloudShadowSrv = cb.cloudShadowFarSrv = kInvalidIndex;
        vs.cloudsThisFrame = cloudsOn;
        if (cameraCut || !cloudsOn) vs.cloudValid = false;
        if (!cloudsOn) m_cloudShadowFarAge = kCloudShadowFarInterval;  // T7.4: re-trace the far map when clouds return
        if (cloudsOn)
        {
            const f32 base = std::clamp(env.cloudBase, 200.0f, 8000.0f);
            const f32 thickness = std::clamp(env.cloudThickness, 200.0f, 8000.0f);
            const f32 heading = env.cloudWindHeading * kDegToRad;
            const f32 speed = (std::max)(env.cloudWindSpeed, 0.0f);
            const f32 cSpeed = (std::max)(env.cirrusWind, 0.0f);
            // T7.7: integrate wind incrementally so changing cloudWindSpeed during weather transitions
            // accelerates clouds smoothly without phase jumps or temporal history smearing.
            if (m_windTime < 0.0f || cameraTime <= 0.0f || cameraTime < m_windTime)
            {
                m_cloudWindX  = std::fmod(static_cast<f64>(std::cos(heading)) * speed * cameraTime, static_cast<f64>(kCloudWeatherTile));
                m_cloudWindZ  = std::fmod(static_cast<f64>(std::sin(heading)) * speed * cameraTime, static_cast<f64>(kCloudWeatherTile));
                m_cirrusWindX = std::fmod(static_cast<f64>(std::cos(heading)) * cSpeed * cameraTime * 0.001, static_cast<f64>(kCirrusTileKm));
                m_cirrusWindZ = std::fmod(static_cast<f64>(std::sin(heading)) * cSpeed * cameraTime * 0.001, static_cast<f64>(kCirrusTileKm));
                m_windTime = cameraTime;
            }
            else if (cameraTime != m_windTime)
            {
                const f64 wdt = std::clamp(static_cast<f64>(cameraTime - m_windTime), 0.0, 0.25);
                m_cloudWindX  = std::fmod(m_cloudWindX + static_cast<f64>(std::cos(heading)) * speed * wdt, static_cast<f64>(kCloudWeatherTile));
                m_cloudWindZ  = std::fmod(m_cloudWindZ + static_cast<f64>(std::sin(heading)) * speed * wdt, static_cast<f64>(kCloudWeatherTile));
                m_cirrusWindX = std::fmod(m_cirrusWindX + static_cast<f64>(std::cos(heading)) * cSpeed * wdt * 0.001, static_cast<f64>(kCirrusTileKm));
                m_cirrusWindZ = std::fmod(m_cirrusWindZ + static_cast<f64>(std::sin(heading)) * cSpeed * wdt * 0.001, static_cast<f64>(kCirrusTileKm));
                m_windTime = cameraTime;
            }
            // every noise tile divides the weather tile, so wrapping the offset is seamless
            const f32 windX = static_cast<f32>(m_cloudWindX);
            const f32 windZ = static_cast<f32>(m_cloudWindZ);
            if (!m_cloudShadowPlaced)
            {
                // centre the shadow map where the camera's sun ray crosses the cloud base, snapped to texels
                m_cloudShadowPlaced = true;
                // T10.1: placed in absolute world xz (double), so it stays put when the render origin moves
                DVec3 c = renderOrigin + DVec3(cameraPos);
                const Vec3 s = sunDir.normalized();
                if (hasSun && s.y > 0.01f)
                {
                    const f32 t = (std::max)(base - cameraPos.y, 0.0f) / s.y;
                    c += DVec3(s.x * t, 0.0, s.z * t);
                }
                const f64 texel = kCloudShadowExtent / static_cast<f32>(kCloudShadowSize);
                // T7.4 far cascade: re-placed and re-traced only every kCloudShadowFarInterval frames (250 m
                // texels; the wind moves a texel in ~25 s), so the origin always matches the stored content
                if (cameraCut || !m_cloudShadowFarOn) m_cloudShadowFarAge = kCloudShadowFarInterval;
                m_cloudShadowFarUpdate = m_cloudShadowFarOn && ++m_cloudShadowFarAge >= kCloudShadowFarInterval;
                if (m_cloudShadowFarUpdate)
                {
                    m_cloudShadowFarAge = 0;
                    const f64 farTexel = kCloudShadowFarExtent / static_cast<f64>(kCloudShadowSize);
                    m_cloudShadowFarOrigin = DVec3(std::floor((c.x - 0.5 * kCloudShadowFarExtent) / farTexel) * farTexel, 0.0,
                                                   std::floor((c.z - 0.5 * kCloudShadowFarExtent) / farTexel) * farTexel);
                }
                m_cloudShadowOrigin = DVec3(std::floor((c.x - 0.5 * kCloudShadowExtent) / texel) * texel, 0.0,
                                            std::floor((c.z - 0.5 * kCloudShadowExtent) / texel) * texel);
            }
            cb.cloudLayer  = Vec4(base, thickness, std::clamp(env.cloudCoverage, 0.0f, 1.0f), std::clamp(env.cloudDensity, 0.001f, 0.2f));
            cb.cloudWind   = Vec4(windX, windZ, kCloudWeatherTile, std::clamp(env.cloudType, 0.0f, 1.0f));
            const Vec3 shadowCorner = (m_cloudShadowOrigin - renderOrigin).toFloat();
            // T10.1: noise lookups add the render origin, wrapped to the weather tile (every cloud noise tile divides it)
            cb.cloudOrigin = Vec4(static_cast<f32>(std::fmod(renderOrigin.x, static_cast<f64>(kCloudWeatherTile))), static_cast<f32>(std::fmod(renderOrigin.z, static_cast<f64>(kCloudWeatherTile))), 0.0f, 0.0f);
            cb.cloudShadow = Vec4(shadowCorner.x, shadowCorner.z, kCloudShadowExtent, std::clamp(env.cloudShadowStrength, 0.0f, 1.0f));
            cb.cloudParams = Vec4(std::clamp(env.cloudDetail, 0.0f, 1.0f), std::clamp(env.cloudAmbient, 0.0f, 4.0f), kCloudMaxDistance, 0.0f);
            cb.cloudShapeSrv   = m_device.get(m_cloudShapeTex).srv;
            cb.cloudDetailSrv  = m_device.get(m_cloudDetailTex).srv;
            cb.cloudWeatherSrv = m_device.get(m_cloudWeatherTex).srv;
            cb.cloudShadowSrv  = m_device.get(m_cloudShadowTex).srv;
            if (m_cloudShadowFarOn)
            {
                const Vec3 farCorner = (m_cloudShadowFarOrigin - renderOrigin).toFloat();
                cb.cloudShadowFar    = Vec4(farCorner.x, farCorner.z, kCloudShadowFarExtent, 0.0f);
                cb.cloudShadowFarSrv = m_device.get(m_cloudShadowFarTex).srv;
            }
            cb.atmoFlags |= kAtmoClouds;
            // the sky capture (reflections, sky light, DDGI misses) follows the clouds twice a second
            const f32 windStep = env.cloudWindSpeed > 0.0f ? std::floor(cameraTime * 2.0f) : 0.0f;
            m_frameEnvHash = hashCombine(m_frameEnvHash, hashFloats({ base, thickness, cb.cloudLayer.z, cb.cloudLayer.w, cb.cloudWind.w,
                                                                      cb.cloudParams.x, cb.cloudParams.y, windStep }));
        }
        m_stats.clouds = m_stats.clouds || cloudsOn;

        // ---- T7.3 cirrus: 2D layer at kCirrusAltitudeKm, in the sky background and the capture ----
        const bool cirrusOn = cirrus && physical && ready(m_cirrusNoise) && ready(m_skyEnvDown) && env.cirrusCoverage > 0.0f;
        cb.cirrusSrv = cirrusOn ? m_device.get(m_cirrusTex).srv : kInvalidIndex;
        if (cirrusOn)
        {
            const f64 tile = kCirrusTileKm;
            f64 cwx = m_cirrusWindX, cwz = m_cirrusWindZ;
            if (!cloudsOn)
            {
                const f32 heading = env.cloudWindHeading * kDegToRad;
                const f64 travelKm = static_cast<f64>((std::max)(env.cirrusWind, 0.0f)) * cameraTime * 0.001;
                cwx = std::cos(heading) * travelKm;
                cwz = std::sin(heading) * travelKm;
            }
            // T10.1: plus the render origin (the shader only adds the relative camera), wrapped in double
            cb.cirrusParams = Vec4(std::clamp(env.cirrusCoverage, 0.0f, 1.0f), static_cast<f32>(std::fmod(cwx + renderOrigin.x * 0.001, tile)),
                                   static_cast<f32>(std::fmod(cwz + renderOrigin.z * 0.001, tile)), kCirrusAltitudeKm);
            // the capture follows the drifting cirrus twice a second, like the volumetric clouds
            const f32 windStep = env.cirrusWind > 0.0f ? std::floor(cameraTime * 2.0f) : 0.0f;
            m_frameEnvHash = hashCombine(m_frameEnvHash, hashFloats({ cb.cirrusParams.x, windStep, 7.3f }));
        }
        m_stats.cirrus = m_stats.cirrus || cirrusOn;

        m_stats.physicalSky       = m_stats.physicalSky || physical;
        m_stats.aerialPerspective = m_stats.aerialPerspective || (physical && perspective);
        m_stats.volumetricFog     = m_stats.volumetricFog || fogOn;
        if (fogOn)
        {
            m_stats.fogDims[0] = m_fogGrid[0];
            m_stats.fogDims[1] = m_fogGrid[1];
            m_stats.fogDims[2] = m_fogGrid[2];
        }
        if (!physical || !hasSun) return sunIlluminance;
        return sunIlluminance * sunTransmittance(cb, altitudeKm, sunDir.normalized());
    }

    AtmosphereFrame AtmosphereRenderer::addSkyPasses(RenderGraph& graph, const WorldViewCB& cb, bool isPrimary, u32 viewportId)
    {
        AtmosphereFrame f{};
        if ((cb.atmoFlags & kAtmoPhysicalSky) == 0u) return f;
        ViewState& vs = view(viewportId);
        f.transmittance = graph.importTexture(m_transmittanceLut);
        f.multiScatter  = graph.importTexture(m_multiScatterLut);
        f.skyEnv        = graph.importTexture(m_skyEnvTex[m_envFront]);
        f.skySh         = graph.importBuffer(m_skyShBuffer[m_envFront]);
        f.skyEnvPrev    = graph.importTexture(m_skyEnvTex[m_envFront ^ 1u]);
        f.skyShPrev     = graph.importBuffer(m_skyShBuffer[m_envFront ^ 1u]);
        f.skyView       = graph.importTexture(vs.skyView);
        if (cb.aerialSrv != kInvalidIndex) f.aerial = graph.importTexture(vs.aerial);

        // ---- transmittance + multiple scattering LUTs (only when the atmosphere changes) ----
        if (!m_lutValid || m_lutHash != m_frameParamHash)
        {
            m_lutValid = true;
            m_lutHash  = m_frameParamHash;
            m_envValid = false;
            for (auto& [id, v] : m_views) v->skyViewHash = 0;
            ++m_stats.lutBuilds;
            struct TData { RGTexture lut; };
            const TData& td = graph.addPass<TData>("Atmosphere Transmittance LUT", RGQueue::Graphics,
                [&](RGBuilder& b, TData& d) { b.computePass(); d.lut = b.write(f.transmittance, RGAccess::UnorderedAccess); },
                [this, cb](const TData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    cmd.setPipeline(m_transmittance);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    const u32 a[1] = { ctx.uav(d.lut) };
                    cmd.setPushConstants(a, 1);
                    cmd.dispatch(256 / 8, 64 / 8);
                });
            f.transmittance = td.lut;
            struct MData { RGTexture t, lut; };
            const MData& md = graph.addPass<MData>("Atmosphere Multi-Scattering LUT", RGQueue::Graphics,
                [&](RGBuilder& b, MData& d) {
                    b.computePass();
                    d.t   = b.read(f.transmittance);
                    d.lut = b.write(f.multiScatter, RGAccess::UnorderedAccess);
                },
                [this, cb](const MData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    cmd.setPipeline(m_multiScatter);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    const u32 a[1] = { ctx.uav(d.lut) };
                    cmd.setPushConstants(a, 1);
                    cmd.dispatch(32, 32);
                });
            f.multiScatter = md.lut;
        }

        // ---- cloud noise (once), weather and the cloud shadow map (once per frame) ---------------
        if ((cb.atmoFlags & kAtmoClouds) != 0u)
        {
            if (!m_frameClouds.built) addCloudFramePasses(graph, cb);
            f.cloudShape   = m_frameClouds.shape;
            f.cloudDetail  = m_frameClouds.detail;
            f.cloudWeather = m_frameClouds.weather;
            f.cloudShadow  = m_frameClouds.shadow;
            f.cloudShadowFar = m_frameClouds.shadowFar;
        }

        // ---- T7.3 cirrus noise: imported once per frame, generated once ---------------------
        if (cb.cirrusSrv != kInvalidIndex)
        {
            if (!m_frameCirrus.isValid())
            {
                m_frameCirrus = graph.importTexture(m_cirrusTex);
                if (!m_cirrusValid)
                {
                    m_cirrusValid = true;
                    struct CData { RGTexture tex; };
                    const CData& cd = graph.addPass<CData>("Cirrus Noise", RGQueue::Graphics,
                        [&](RGBuilder& b, CData& d) { b.computePass(); d.tex = b.write(m_frameCirrus, RGAccess::UnorderedAccess); },
                        [this](const CData& d, RGContext& ctx) {
                            CommandList& cmd = ctx.cmd;
                            cmd.setPipeline(m_cirrusNoise);
                            if (!cmd.hasValidPipeline()) return;
                            const u32 a[2] = { ctx.uav(d.tex), kCirrusSize };
                            cmd.setPushConstants(a, 2);
                            cmd.dispatch(kCirrusSize / 8, kCirrusSize / 8);
                            cmd.setPipeline(m_skyEnvDown);
                            for (u32 m = 1; m < kCirrusMips; ++m)
                            {
                                cmd.uavBarrier(ctx.texture(d.tex).resource.Get());
                                const u32 size = kCirrusSize >> m;
                                const u32 mip[3] = { ctx.uav(d.tex, m - 1), ctx.uav(d.tex, m), size };
                                cmd.setPushConstants(mip, 3);
                                cmd.dispatch((size + 7) / 8, (size + 7) / 8);
                            }
                        });
                    m_frameCirrus = cd.tex;
                }
            }
            f.cirrus = m_frameCirrus;
        }

        // ---- sky capture (octahedral) + mip chain + SH irradiance: primary view, on change ----
        // T7.1: with time of day flowing (kAtmoStars) a change is captured in 4 quadrant tiles, one per
        // frame, into the back slot with constants frozen at the first tile; the 4th frame adds the
        // mips + SH, then the slots swap and the shaders crossfade old->new over kSkyBlendSeconds. A
        // new tiled build starts only after the blend has finished. Otherwise: one full capture.
        if (isPrimary)
        {
            const bool tiled = (cb.atmoFlags & (kAtmoStars | kAtmoWeatherFlow)) != 0u;
            i32 tile = -2; // -2 none, -1 full capture into the front slot, 0..3 quadrant into the back slot
            if (!m_envValid || (!tiled && m_envHash != m_frameEnvHash))
            {
                tile = -1;
                m_envValid = true;
                m_envHash  = m_frameEnvHash;
                m_envTile  = 0;
                m_skyBlend = 1.0f;
                ++m_stats.skyCaptures;
            }
            else if (m_envTile > 0)
                tile = static_cast<i32>(m_envTile);
            else if (tiled && m_envHash != m_frameEnvHash && m_skyBlend >= 1.0f)
            {
                tile = 0;
                m_envPendingHash = m_frameEnvHash;
                m_buildCb = cb;
            }
            if (tile >= -1)
            {
                const bool full = tile < 0, finish = full || tile == 3;
                const WorldViewCB pcb = full ? cb : m_buildCb;
                struct EData { RGTexture t, ms, env; RGBuffer sh, sh2; };
                const EData& ed = graph.addPass<EData>(full ? "Sky Capture + SH" : "Sky Capture Tile", RGQueue::Graphics,
                    [&](RGBuilder& b, EData& d) {
                        b.computePass();
                        d.t   = b.read(f.transmittance);
                        d.ms  = b.read(f.multiScatter);
                        f.readClouds(b);
                        if (f.cirrus.isValid()) b.read(f.cirrus);
                        d.env = b.write(full ? f.skyEnv : f.skyEnvPrev, RGAccess::UnorderedAccess);
                        d.sh  = b.write(full ? f.skySh : f.skyShPrev, RGAccess::UnorderedAccess);
                        // a full capture also seeds the back SH, which a tiled build reads for cloud ambient
                        if (full) d.sh2 = b.write(f.skyShPrev, RGAccess::UnorderedAccess);
                    },
                    [this, pcb, tile, full, finish](const EData& d, RGContext& ctx) {
                        CommandList& cmd = ctx.cmd;
                        cmd.setPipeline(m_skyEnv);
                        if (!cmd.hasValidPipeline()) return;
                        cmd.setViewConstants(pcb);
                        ID3D12Resource* envRes = ctx.texture(d.env).resource.Get();
                        {
                            // [3]: the previous SH (cloud ambient), read through its UAV before SkyShCS rewrites it
                            constexpr u32 half = kSkyEnvSize / 2;
                            const u32 origin = full ? 0u : (static_cast<u32>(tile & 1) * half) | ((static_cast<u32>(tile >> 1) * half) << 16);
                            const u32 a[4] = { ctx.uav(d.env, 0), kSkyEnvSize, ctx.uav(d.sh), origin };
                            cmd.setPushConstants(a, 4);
                            const u32 groups = (full ? kSkyEnvSize : half) / 8;
                            cmd.dispatch(groups, groups);
                        }
                        if (!finish) return;
                        cmd.setPipeline(m_skyEnvDown);
                        if (!cmd.hasValidPipeline()) return;
                        for (u32 m = 1; m < kSkyEnvMips; ++m)
                        {
                            cmd.uavBarrier(envRes);
                            const u32 size = kSkyEnvSize >> m;
                            const u32 a[3] = { ctx.uav(d.env, m - 1), ctx.uav(d.env, m), size };
                            cmd.setPushConstants(a, 3);
                            cmd.dispatch((size + 7) / 8, (size + 7) / 8);
                        }
                        cmd.uavBarrier(envRes);
                        cmd.uavBarrier(ctx.buffer(d.sh).resource.Get());
                        cmd.setPipeline(m_skySh);
                        if (!cmd.hasValidPipeline()) return;
                        const u32 a[3] = { ctx.uav(d.env, 2), ctx.uav(d.sh), kSkyEnvSize >> 2 };
                        cmd.setPushConstants(a, 3);
                        cmd.dispatch(1);
                        if (!full) return;
                        const u32 a2[3] = { ctx.uav(d.env, 2), ctx.uav(d.sh2), kSkyEnvSize >> 2 };
                        cmd.setPushConstants(a2, 3);
                        cmd.dispatch(1);
                    });
                if (full)
                {
                    f.skyEnv    = ed.env;
                    f.skySh     = ed.sh;
                    f.skyShPrev = ed.sh2;
                }
                else
                {
                    f.skyEnvPrev = ed.env;
                    f.skyShPrev  = ed.sh;
                    m_envTile = static_cast<u32>(tile + 1) % 4u;
                    if (tile == 3)
                    {
                        // this frame's constants still show the old front at full weight; the swap shows from the next frame
                        m_envFront ^= 1u;
                        m_skyBlend = 0.0f;
                        m_envHash  = m_envPendingHash;
                        ++m_stats.skyCaptures;
                    }
                }
            }
        }


        // ---- sky-view LUT (per view, when the sun / altitude / atmosphere changes) ----------
        const u64 svHash = hashCombine(m_frameEnvHash, 0x5157u);
        if (vs.skyViewHash != svHash)
        {
            vs.skyViewHash = svHash;
            struct SData { RGTexture t, ms, lut; };
            const SData& sd = graph.addPass<SData>("Sky-View LUT", RGQueue::Graphics,
                [&](RGBuilder& b, SData& d) {
                    b.computePass();
                    d.t   = b.read(f.transmittance);
                    d.ms  = b.read(f.multiScatter);
                    d.lut = b.write(f.skyView, RGAccess::UnorderedAccess);
                },
                [this, cb](const SData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    cmd.setPipeline(m_skyView);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    const u32 a[1] = { ctx.uav(d.lut) };
                    cmd.setPushConstants(a, 1);
                    cmd.dispatch(192 / 8, (108 + 7) / 8);
                });
            f.skyView = sd.lut;
        }

        // ---- aerial perspective volume (per view, every frame: depends on the camera) -------
        if (f.aerial.isValid() && ready(m_aerial))
        {
            struct AData { RGTexture t, ms, vol; };
            const AData& ad = graph.addPass<AData>("Aerial Perspective", asyncQueue(),
                [&](RGBuilder& b, AData& d) {
                    d.t   = b.read(f.transmittance);
                    d.ms  = b.read(f.multiScatter);
                    d.vol = b.write(f.aerial, RGAccess::UnorderedAccess);
                },
                [this, cb](const AData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    cmd.setPipeline(m_aerial);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    const u32 a[1] = { ctx.uav(d.vol) };
                    cmd.setPushConstants(a, 1);
                    cmd.dispatch(4, 4);
                });
            f.aerial = ad.vol;
        }
        return f;
    }

    RGTexture AtmosphereRenderer::addFogMediaPass(RenderGraph& graph, const WorldViewCB& cbIn, const AtmosphereFrame& frame, const FogInputs& in,
                                                  u32 viewportId)
    {
        ViewState& vs = view(viewportId);
        const bool fogOn = (cbIn.atmoFlags & kAtmoFogVolume) != 0u && vs.fogThisFrame;
        if (!fogOn || !ready(m_apply)) return {};
        vs.fogJitter = std::fmod(static_cast<f32>(vs.frame) * 0.61803399f, 1.0f);
        ++vs.frame;

        // T7.9: fog noise texture, imported once per frame (shared by every view), generated once
        if (cbIn.fogNoiseSrv != kInvalidIndex && !m_frameFogNoise.isValid())
        {
            m_frameFogNoise = graph.importTexture(m_fogNoiseTex);
            if (!m_fogNoiseValid)
            {
                m_fogNoiseValid = true;
                struct NData { RGTexture tex; };
                const NData& nd = graph.addPass<NData>("Fog Noise", RGQueue::Graphics,
                    [&](RGBuilder& b, NData& d) { b.computePass(); d.tex = b.write(m_frameFogNoise, RGAccess::UnorderedAccess); },
                    [this](const NData& d, RGContext& ctx) {
                        CommandList& cmd = ctx.cmd;
                        cmd.setPipeline(m_fogNoise);
                        if (!cmd.hasValidPipeline()) return;
                        const u32 a[2] = { ctx.uav(d.tex), kFogNoiseSize };
                        cmd.setPushConstants(a, 2);
                        cmd.dispatch(kFogNoiseSize / 4, kFogNoiseSize / 4, kFogNoiseSize / 4);
                    });
                m_frameFogNoise = nd.tex;
            }
        }
        const RGTexture fogNoise = cbIn.fogNoiseSrv != kInvalidIndex ? m_frameFogNoise : RGTexture{};

        // T17.4: half the slices per frame (a full pass when the history is not valid yet).
        const bool amortize = m_fogAmortize && vs.fogValid;

        struct MediaData { RGTexture out, ddgiIrr, ddgiVis; RGBuffer grid, list, ddgiProbe, particleFog; };
        const MediaData& md = graph.addPass<MediaData>("Volumetric Fog Media", RGQueue::Graphics,
            [&](RGBuilder& b, MediaData& d) {
                b.computePass();  // async here starves the GPU-culling chain it would overlap (see Phase4.md)
                RGTextureDesc t{};
                t.dimension        = TextureDimension::Texture3D;
                t.width            = m_fogGrid[0];
                t.height           = m_fogGrid[1];
                t.depthOrArraySize = m_fogGrid[2];
                t.format           = DXGI_FORMAT_R16G16B16A16_FLOAT;
                d.out = b.write(b.createTexture("Fog.Media", t), RGAccess::UnorderedAccess);
                if (fogNoise.isValid()) b.read(fogNoise);
                if (in.ddgiIrr.isValid())
                {
                    d.ddgiIrr = b.read(in.ddgiIrr);
                    d.ddgiVis = b.read(in.ddgiVis);
                    if (in.ddgiProbe.isValid()) d.ddgiProbe = b.read(in.ddgiProbe);  // T9.4
                }
                if (in.clusterGrid.isValid())
                {
                    d.grid = b.read(in.clusterGrid);
                    d.list = b.read(in.clusterList);
                }
                if (in.particleFog.isValid()) d.particleFog = b.read(in.particleFog);
                frame.readSky(b);
            },
            [this, cb = cbIn, jitter = vs.fogJitter, amortize, half = vs.fogIndex](const MediaData& d, RGContext& ctx) mutable {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_fogMedia);
                if (!cmd.hasValidPipeline()) return;
                if (d.ddgiIrr.isValid())
                {
                    cb.ddgiIrradianceSrv = ctx.srv(d.ddgiIrr);
                    cb.ddgiVisibilitySrv = ctx.srv(d.ddgiVis);
                    if (d.ddgiProbe.isValid()) cb.ddgiProbeSrv = ctx.srv(d.ddgiProbe);
                }
                if (d.grid.isValid())
                {
                    cb.clusterGridSrv  = ctx.srv(d.grid);
                    cb.clusterIndexSrv = ctx.srv(d.list);
                }
                cmd.setViewConstants(cb);
                u32 a[4] = { ctx.uav(d.out), 0, d.particleFog.isValid() ? ctx.srv(d.particleFog) : kInvalidIndex, amortize ? 1u | (half << 1) : 0u };
                std::memcpy(&a[1], &jitter, 4);
                cmd.setPushConstants(a, 4);
                if (amortize) cmd.dispatch(m_fogGrid[0] / 4, (m_fogGrid[1] + 3) / 4, m_fogGrid[2] / 8);  // T17.4: packed half
                else          cmd.dispatch(m_fogGrid[0] / 4, (m_fogGrid[1] + 3) / 4, m_fogGrid[2] / 4);
            });
        return md.out;
    }

    RGTexture AtmosphereRenderer::addFogPasses(RenderGraph& graph, const WorldViewCB& cbIn, RGTexture media, const FogInputs& in, u32 viewportId)
    {
        ViewState& vs = view(viewportId);
        if (!media.isValid()) return {};

        RGTexture fogIntegrated{};
        {
            if (vs.fogGridX != m_fogGrid[0])
            {
                for (auto& h : vs.fog)
                {
                    if (h.isValid()) m_device.destroy(h);
                    h = {};
                }
                vs.fogGridX = m_fogGrid[0];
            }
            for (auto& h : vs.fog)
            {
                if (h.isValid()) continue;
                TextureDesc td{};
                td.dimension        = TextureDimension::Texture3D;
                td.width            = m_fogGrid[0];
                td.height           = m_fogGrid[1];
                td.depthOrArraySize = m_fogGrid[2];
                td.format           = DXGI_FORMAT_R16G16B16A16_FLOAT;
                td.usage            = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess;
                td.name             = std::format("Fog.Froxels_{}", viewportId);
                h = m_device.createTexture(td);
                vs.fogValid = false;
            }
            const u32 cur = vs.fogIndex, prev = cur ^ 1u;
            const RGTexture curTex  = graph.importTexture(vs.fog[cur]);
            const RGTexture prevTex = graph.importTexture(vs.fog[prev]);
            const bool historyValid = vs.fogValid;
            const bool amortize = m_fogAmortize && historyValid;  // T17.4: half the slices; the other half comes from prev

            const bool localShadows = cbIn.localShadowViewSrv != kInvalidIndex && in.clusterGrid.isValid();  // T9.1

            // T9.1: shadow visibility of the VSM-shadowed local lights on a half-resolution froxel grid (see
            // FogLocalShadowCS). Without the pool (CSM path) the slotted lights stay unshadowed in the fog.
            RGTexture localVis{};
            if (localShadows && in.vsmPool.isValid() && ready(m_fogLocalShadow))
            {
                struct LocalData { RGTexture out, vsmPool; RGBuffer vsmTable, grid, list; };
                const LocalData& ld = graph.addPass<LocalData>("Volumetric Fog Local Shadows", asyncQueue(),
                    [&](RGBuilder& b, LocalData& d) {
                        b.computePass();
                        RGTextureDesc t{};
                        t.dimension        = TextureDimension::Texture3D;
                        t.width            = fogLocal(0);
                        t.height           = fogLocal(1);
                        t.depthOrArraySize = fogLocal(2);
                        t.format           = DXGI_FORMAT_R16_FLOAT;
                        d.out      = b.write(b.createTexture("Fog.LocalShadowVis", t), RGAccess::UnorderedAccess);
                        d.vsmPool  = b.read(in.vsmPool);
                        d.vsmTable = b.read(in.vsmTable);
                        d.grid     = b.read(in.clusterGrid);
                        d.list     = b.read(in.clusterList);
                    },
                    [this, cb = cbIn, jitter = vs.fogJitter](const LocalData& d, RGContext& ctx) mutable {
                        CommandList& cmd = ctx.cmd;
                        cmd.setPipeline(m_fogLocalShadow);
                        if (!cmd.hasValidPipeline()) return;
                        cb.vsmPoolSrv      = ctx.srv(d.vsmPool);
                        cb.vsmPageTableSrv = ctx.srv(d.vsmTable);
                        cb.clusterGridSrv  = ctx.srv(d.grid);
                        cb.clusterIndexSrv = ctx.srv(d.list);
                        cmd.setViewConstants(cb);
                        u32 a[2] = { ctx.uav(d.out), 0 };
                        std::memcpy(&a[1], &jitter, 4);
                        cmd.setPushConstants(a, 2);
                        cmd.dispatch(fogLocal(0) / 4, (fogLocal(1) + 3) / 4, fogLocal(2) / 4);
                    });
                localVis = ld.out;
            }

            struct InjectData { RGTexture out, media, history, atlas, vsmPool, localVis; RGBuffer vsmTable, vsmTags, grid, list, particleFog, smokeBounds; };
            const InjectData& id = graph.addPass<InjectData>("Volumetric Fog Inject", asyncQueue(),
                [&](RGBuilder& b, InjectData& d) {
                    d.out   = b.write(curTex, RGAccess::UnorderedAccess);
                    d.media = b.read(media);
                    if (historyValid) d.history = b.read(prevTex);
                    if (in.atlas.isValid()) d.atlas = b.read(in.atlas);
                    if ((cbIn.atmoFlags & kAtmoClouds) != 0u && m_frameClouds.shadow.isValid()) b.read(m_frameClouds.shadow);
                    if (in.vsmPool.isValid())
                    {
                        d.vsmPool  = b.read(in.vsmPool);
                        d.vsmTable = b.read(in.vsmTable);
                        d.vsmTags  = b.read(in.vsmTags);
                    }
                    if (localShadows)
                    {
                        d.grid = b.read(in.clusterGrid);
                        d.list = b.read(in.clusterList);
                    }
                    if (localVis.isValid()) d.localVis = b.read(localVis);
                    if (in.particleFog.isValid()) d.particleFog = b.read(in.particleFog);
                    if (in.smokeBounds.isValid() && in.smokeShadowCount > 0) d.smokeBounds = b.read(in.smokeBounds);
                },
                [this, cb = cbIn, historyValid, amortize, half = cur, jitter = vs.fogJitter, smokeCount = in.smokeShadowCount](const InjectData& d, RGContext& ctx) mutable {
                    CommandList& cmd = ctx.cmd;
                    cmd.setPipeline(m_fogInject);
                    if (!cmd.hasValidPipeline()) return;
                    if (d.atlas.isValid()) cb.shadowAtlasSrv = ctx.srv(d.atlas);
                    if (d.vsmPool.isValid())
                    {
                        cb.vsmPoolSrv      = ctx.srv(d.vsmPool);
                        cb.vsmPageTableSrv = ctx.srv(d.vsmTable);
                        cb.vsmTagSrv       = ctx.srv(d.vsmTags);
                    }
                    if (d.grid.isValid())
                    {
                        cb.clusterGridSrv  = ctx.srv(d.grid);
                        cb.clusterIndexSrv = ctx.srv(d.list);
                    }
                    cmd.setViewConstants(cb);
                    u32 a[9] = { ctx.uav(d.out), d.history.isValid() ? ctx.srv(d.history) : kInvalidIndex, (historyValid ? 1u : 0u) | (amortize ? 2u | (half << 2) : 0u), 0, ctx.srv(d.media),
                                 d.localVis.isValid() ? ctx.srv(d.localVis) : kInvalidIndex,
                                 d.particleFog.isValid() ? ctx.srv(d.particleFog) : kInvalidIndex,
                                 d.smokeBounds.isValid() ? ctx.srv(d.smokeBounds) : kInvalidIndex,
                                 d.smokeBounds.isValid() ? smokeCount : 0u };
                    std::memcpy(&a[3], &jitter, 4);
                    cmd.setPushConstants(a, 9);
                    if (amortize) cmd.dispatch(m_fogGrid[0] / 4, (m_fogGrid[1] + 3) / 4, m_fogGrid[2] / 8);  // T17.4: packed half
                    else          cmd.dispatch(m_fogGrid[0] / 4, (m_fogGrid[1] + 3) / 4, m_fogGrid[2] / 4);
                });

            struct IntegrateData { RGTexture src, prev, dst; };
            const IntegrateData& ig = graph.addPass<IntegrateData>("Volumetric Fog Integrate", asyncQueue(),
                [&](RGBuilder& b, IntegrateData& d) {
                    d.src = b.read(id.out);
                    d.prev = b.read(prevTex);
                    RGTextureDesc t{};
                    t.dimension        = TextureDimension::Texture3D;
                    t.width            = m_fogGrid[0];
                    t.height           = m_fogGrid[1];
                    t.depthOrArraySize = m_fogGrid[2];
                    t.format           = DXGI_FORMAT_R16G16B16A16_FLOAT;
                    d.dst = b.write(b.createTexture("Fog.Integrated", t), RGAccess::UnorderedAccess);
                },
                [this, cb = cbIn, amortize, half = cur](const IntegrateData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    cmd.setPipeline(m_fogIntegrate);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    const u32 a[4] = { ctx.srv(d.src), ctx.uav(d.dst), ctx.srv(d.prev), amortize ? 1u | (half << 1) : 0u };
                    cmd.setPushConstants(a, 4);
                    cmd.dispatch(m_fogGrid[0] / 8, (m_fogGrid[1] + 7) / 8);
                });
            fogIntegrated = ig.dst;
            vs.fogIndex ^= 1u;
            vs.fogValid = true;
        }
        return fogIntegrated;
    }

    RGTexture AtmosphereRenderer::addApplyPasses(RenderGraph& graph, const WorldViewCB& cbIn, const AtmosphereFrame& frame, RGTexture color,
                                                 RGTexture depth, RGTexture fogIntegrated, const CloudOutput& clouds, RGTexture wet,
                                                 const FogInputs* smokeIn)
    {
        const bool physical = (cbIn.atmoFlags & kAtmoPhysicalSky) != 0u;
        const bool hasSmokeShadow = smokeIn && smokeIn->smokeBounds.isValid() && smokeIn->smokeShadowCount > 0;
        if ((!fogIntegrated.isValid() && !physical && !hasSmokeShadow) || !ready(m_apply)) return color;

        struct ApplyData
        {
            RGTexture wet, color, depth, fog, skyView, aerial, transmittance, cloudColor, cloudDepth;
            RGTexture atlas, vsmPool;
            RGBuffer vsmTable, vsmTags, smokeBounds;
        };
        const u32 smokeCount = hasSmokeShadow ? smokeIn->smokeShadowCount : 0u;
        const ApplyData& ap = graph.addPass<ApplyData>("Atmosphere + Fog Apply", RGQueue::Graphics,
            [&](RGBuilder& b, ApplyData& d) {
                b.computePass();
                d.color = b.write(color, RGAccess::UnorderedAccess);
                d.depth = b.read(depth);
                if (wet.isValid()) d.wet = b.read(wet);
                if (fogIntegrated.isValid()) d.fog = b.read(fogIntegrated);
                if (frame.skyView.isValid()) d.skyView = b.read(frame.skyView);
                if (frame.aerial.isValid()) d.aerial = b.read(frame.aerial);
                if (frame.transmittance.isValid()) d.transmittance = b.read(frame.transmittance);
                if (clouds.color.isValid())
                {
                    d.cloudColor = b.read(clouds.color);
                    d.cloudDepth = b.read(clouds.depth);
                }
                if (hasSmokeShadow)
                {
                    d.smokeBounds = b.read(smokeIn->smokeBounds);
                    if (smokeIn->atlas.isValid()) d.atlas = b.read(smokeIn->atlas);
                    if (smokeIn->vsmPool.isValid())
                    {
                        d.vsmPool  = b.read(smokeIn->vsmPool);
                        d.vsmTable = b.read(smokeIn->vsmTable);
                        d.vsmTags  = b.read(smokeIn->vsmTags);
                    }
                }
                frame.readSky(b);
            },
            [this, cb = cbIn, smokeCount](const ApplyData& d, RGContext& ctx) mutable {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_apply);
                if (!cmd.hasValidPipeline()) return;
                if (d.atlas.isValid()) cb.shadowAtlasSrv = ctx.srv(d.atlas);
                if (d.vsmPool.isValid())
                {
                    cb.vsmPoolSrv      = ctx.srv(d.vsmPool);
                    cb.vsmPageTableSrv = ctx.srv(d.vsmTable);
                    cb.vsmTagSrv       = ctx.srv(d.vsmTags);
                }
                cmd.setViewConstants(cb);
                const u32 a[8] = { ctx.uav(d.color), ctx.srv(d.depth), d.fog.isValid() ? ctx.srv(d.fog) : kInvalidIndex,
                                   d.cloudColor.isValid() ? ctx.srv(d.cloudColor) : kInvalidIndex,
                                   d.cloudDepth.isValid() ? ctx.srv(d.cloudDepth) : kInvalidIndex,
                                   d.wet.isValid() ? ctx.srv(d.wet) : kInvalidIndex,
                                   d.smokeBounds.isValid() ? ctx.srv(d.smokeBounds) : kInvalidIndex,
                                   d.smokeBounds.isValid() ? smokeCount : 0u };
                cmd.setPushConstants(a, 8);
                cmd.dispatch((static_cast<u32>(cb.viewport.x) + 7) / 8, (static_cast<u32>(cb.viewport.y) + 7) / 8);
            });
        return ap.color;
    }

    RGTexture AtmosphereRenderer::addGodRayPasses(RenderGraph& graph, const WorldViewCB& cbIn, RGTexture color, RGTexture depth, RGTexture fog, RGTexture wet,
                                                  const FogInputs& in, u32 viewportId, f32 density, f32 range, bool cameraCut)
    {
        ViewState& vs = view(viewportId);
        if (!ready(m_rayMarch) || !ready(m_rayFilter) || !ready(m_rayApply) || !depth.isValid()) return color;
        const u32 w = (std::max)((static_cast<u32>(cbIn.viewport.x) + 1) / 2, 1u), h = (std::max)((static_cast<u32>(cbIn.viewport.y) + 1) / 2, 1u);
        bool historyValid = vs.raysFrame + 1u == cbIn.frameIndex && !cameraCut;
        if (vs.raysW != w || vs.raysH != h)
        {
            for (u32 i = 0; i < 2; ++i)
            {
                if (vs.rays[i].isValid()) m_device.destroy(vs.rays[i]);
                TextureDesc td{};
                td.width  = w;
                td.height = h;
                td.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                td.usage  = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess;
                td.name   = std::format("GodRays{}_{}", i, viewportId);
                vs.rays[i] = m_device.createTexture(td);
            }
            vs.raysW = w;
            vs.raysH = h;
            historyValid = false;
        }
        vs.raysFrame = cbIn.frameIndex;
        vs.raysIndex ^= 1u;
        const RGTexture current = graph.importTexture(vs.rays[vs.raysIndex]);
        const RGTexture before  = historyValid ? graph.importTexture(vs.rays[vs.raysIndex ^ 1u]) : RGTexture{};

        struct MarchData { RGTexture out, depth, fog, atlas, vsmPool; RGBuffer vsmTable, vsmTags; };
        const MarchData& md = graph.addPass<MarchData>("God Rays March", RGQueue::Graphics,
            [&](RGBuilder& b, MarchData& d) {
                b.computePass();
                RGTextureDesc t{};
                t.width  = w;
                t.height = h;
                t.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                d.out   = b.write(b.createTexture("GodRays.Raw", t), RGAccess::UnorderedAccess);
                d.depth = b.read(depth);
                if (fog.isValid()) d.fog = b.read(fog);
                if (in.atlas.isValid()) d.atlas = b.read(in.atlas);
                if ((cbIn.atmoFlags & kAtmoClouds) != 0u && m_frameClouds.shadow.isValid()) b.read(m_frameClouds.shadow);
                if (in.vsmPool.isValid())
                {
                    d.vsmPool  = b.read(in.vsmPool);
                    d.vsmTable = b.read(in.vsmTable);
                    d.vsmTags  = b.read(in.vsmTags);
                }
            },
            [this, cb = cbIn, w, h, density, range](const MarchData& d, RGContext& ctx) mutable {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_rayMarch);
                if (!cmd.hasValidPipeline()) return;
                if (d.atlas.isValid()) cb.shadowAtlasSrv = ctx.srv(d.atlas);
                if (d.vsmPool.isValid())
                {
                    cb.vsmPoolSrv      = ctx.srv(d.vsmPool);
                    cb.vsmPageTableSrv = ctx.srv(d.vsmTable);
                    cb.vsmTagSrv       = ctx.srv(d.vsmTags);
                }
                cmd.setViewConstants(cb);
                u32 a[7] = { ctx.uav(d.out), ctx.srv(d.depth), d.fog.isValid() ? ctx.srv(d.fog) : kInvalidIndex, 0, 0, w, h };
                std::memcpy(&a[3], &density, 4);
                std::memcpy(&a[4], &range, 4);
                cmd.setPushConstants(a, 7);
                cmd.dispatch((w + 7) / 8, (h + 7) / 8);
            });

        struct FilterData { RGTexture raw, before, out; };
        const FilterData& fd = graph.addPass<FilterData>("God Rays Filter", RGQueue::Graphics,
            [&](RGBuilder& b, FilterData& d) {
                b.computePass();
                d.raw = b.read(md.out);
                if (before.isValid()) d.before = b.read(before);
                d.out = b.write(current, RGAccess::UnorderedAccess);
            },
            [this, cb = cbIn, w, h](const FilterData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_rayFilter);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[5] = { ctx.srv(d.raw), d.before.isValid() ? ctx.srv(d.before) : kInvalidIndex, ctx.uav(d.out), w, h };
                cmd.setPushConstants(a, 5);
                cmd.dispatch((w + 7) / 8, (h + 7) / 8);
            });

        struct ApplyData { RGTexture color, rays, depth, wet; };
        const ApplyData& ad = graph.addPass<ApplyData>("God Rays Apply", RGQueue::Graphics,
            [&](RGBuilder& b, ApplyData& d) {
                b.computePass();
                d.color = b.write(color, RGAccess::UnorderedAccess);
                d.rays  = b.read(fd.out);
                d.depth = b.read(depth);
                if (wet.isValid()) d.wet = b.read(wet);
            },
            [this, cb = cbIn, w, h](const ApplyData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_rayApply);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[6] = { ctx.uav(d.color), ctx.srv(d.rays), ctx.srv(d.depth), w, h, d.wet.isValid() ? ctx.srv(d.wet) : kInvalidIndex };
                cmd.setPushConstants(a, 6);
                cmd.dispatch((static_cast<u32>(cb.viewport.x) + 7) / 8, (static_cast<u32>(cb.viewport.y) + 7) / 8);
            });
        return ad.color;
    }

    void AtmosphereRenderer::addCloudFramePasses(RenderGraph& graph, const WorldViewCB& cb)
    {
        m_frameClouds.built = true;
        RGTexture shape   = graph.importTexture(m_cloudShapeTex);
        RGTexture detail  = graph.importTexture(m_cloudDetailTex);
        RGTexture weather = graph.importTexture(m_cloudWeatherTex);
        const RGTexture shadow = graph.importTexture(m_cloudShadowTex);

        // ---- noise volumes + weather map: generated once (tiling, procedural) --------------
        if (!m_cloudNoiseValid)
        {
            m_cloudNoiseValid = true;
            struct NoiseData { RGTexture shape, detail, weather; };
            const NoiseData& nd = graph.addPass<NoiseData>("Cloud Noise", RGQueue::Graphics,
                [&](RGBuilder& b, NoiseData& d) {
                    b.computePass();
                    d.shape   = b.write(shape, RGAccess::UnorderedAccess);
                    d.detail  = b.write(detail, RGAccess::UnorderedAccess);
                    d.weather = b.write(weather, RGAccess::UnorderedAccess);
                },
                [this](const NoiseData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    cmd.setPipeline(m_cloudShapeNoise);
                    if (cmd.hasValidPipeline())
                    {
                        const u32 a[2] = { ctx.uav(d.shape), kCloudShapeSize };
                        cmd.setPushConstants(a, 2);
                        cmd.dispatch(kCloudShapeSize / 4, kCloudShapeSize / 4, kCloudShapeSize / 4);
                    }
                    cmd.setPipeline(m_cloudDetailNoise);
                    if (cmd.hasValidPipeline())
                    {
                        const u32 a[2] = { ctx.uav(d.detail), kCloudDetailSize };
                        cmd.setPushConstants(a, 2);
                        cmd.dispatch(kCloudDetailSize / 4, kCloudDetailSize / 4, kCloudDetailSize / 4);
                    }
                    cmd.setPipeline(m_cloudWeather);
                    if (cmd.hasValidPipeline())
                    {
                        const u32 a[2] = { ctx.uav(d.weather), kCloudWeatherSize };
                        cmd.setPushConstants(a, 2);
                        cmd.dispatch(kCloudWeatherSize / 8, kCloudWeatherSize / 8);
                    }
                });
            shape   = nd.shape;
            detail  = nd.detail;
            weather = nd.weather;
        }

        // ---- sun transmittance through the layer around the camera (every frame: wind) -----
        // cascade 0: 16 km near map; cascade 1 (T7.4): 64 km far map for terrain 10-30 km out
        struct ShadowData { RGTexture shape, detail, weather, out; };
        auto shadowPass = [&](const char* name, RGTexture target, u32 cascade) -> RGTexture {
            return graph.addPass<ShadowData>(name, RGQueue::Graphics,
                [&](RGBuilder& b, ShadowData& d) {
                    b.computePass();
                    d.shape   = b.read(shape);
                    d.detail  = b.read(detail);
                    d.weather = b.read(weather);
                    d.out     = b.write(target, RGAccess::UnorderedAccess);
                },
                [this, cb, cascade](const ShadowData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    cmd.setPipeline(m_cloudShadowPso);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    const u32 a[3] = { ctx.uav(d.out), kCloudShadowSize, cascade };
                    cmd.setPushConstants(a, 3);
                    cmd.dispatch(kCloudShadowSize / 8, kCloudShadowSize / 8);
                }).out;
        };
        m_frameClouds.shadow = shadowPass("Cloud Shadow Map", shadow, 0u);
        if (cb.cloudShadowFarSrv != kInvalidIndex)
        {
            const RGTexture farMap = graph.importTexture(m_cloudShadowFarTex);
            m_frameClouds.shadowFar = m_cloudShadowFarUpdate ? shadowPass("Cloud Shadow Far", farMap, 1u) : farMap;
        }
        m_frameClouds.shape   = shape;
        m_frameClouds.detail  = detail;
        m_frameClouds.weather = weather;
    }

    CloudOutput AtmosphereRenderer::addCloudPasses(RenderGraph& graph, const WorldViewCB& cbIn, const AtmosphereFrame& frame, RGTexture depth,
                                                   u32 viewportId)
    {
        ViewState& vs = view(viewportId);
        if ((cbIn.atmoFlags & kAtmoClouds) == 0u || !vs.cloudsThisFrame || !frame.cloudShape.isValid() || !depth.isValid()) return {};
        const u32 w = (std::max)((static_cast<u32>(cbIn.viewport.x) + 1) / 2, 1u);
        const u32 h = (std::max)((static_cast<u32>(cbIn.viewport.y) + 1) / 2, 1u);
        if (vs.cloudW != w || vs.cloudH != h)
        {
            for (u32 i = 0; i < 2; ++i)
            {
                if (vs.cloudColor[i].isValid()) m_device.destroy(vs.cloudColor[i]);
                if (vs.cloudDepth[i].isValid()) m_device.destroy(vs.cloudDepth[i]);
                TextureDesc td{};
                td.width  = w;
                td.height = h;
                td.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                td.usage  = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess;
                td.name   = std::format("Clouds.Color{}_{}", i, viewportId);
                vs.cloudColor[i] = m_device.createTexture(td);
                td.format = DXGI_FORMAT_R32_FLOAT;
                td.name   = std::format("Clouds.Depth{}_{}", i, viewportId);
                vs.cloudDepth[i] = m_device.createTexture(td);
            }
            vs.cloudW     = w;
            vs.cloudH     = h;
            vs.cloudValid = false;
        }
        const u32 cur = vs.cloudIndex, prev = cur ^ 1u;
        const bool historyValid = vs.cloudValid;
        const RGTexture curColor = graph.importTexture(vs.cloudColor[cur]);
        const RGTexture curDepth = graph.importTexture(vs.cloudDepth[cur]);
        RGTexture prevColor{}, prevDepth{};
        if (historyValid)
        {
            prevColor = graph.importTexture(vs.cloudColor[prev]);
            prevDepth = graph.importTexture(vs.cloudDepth[prev]);
        }
        const f32 jitter = std::fmod(static_cast<f32>(cbIn.frameIndex) * 0.61803399f, 1.0f);
        // One pixel of every 2x2 half-res block is traced per frame, in a rotating order; the
        // temporal pass rebuilds the half-res image.
        const u32 rw = (w + 1) / 2, rh = (h + 1) / 2;
        static constexpr u32 kOffsetOrder[4] = { 0u, 3u, 1u, 2u };  // (0,0) (1,1) (1,0) (0,1), as x | y << 1
        const u32 offset = kOffsetOrder[cbIn.frameIndex & 3u];

        // Ray march: async compute. Its only consumer is the apply pass at the end of the
        // frame, so it overlaps reflections, shading and everything in between. T7.5: on the
        // graphics queue when the view is mostly sky (nothing left to hide the join behind).
        const RGQueue queue = asyncQueue();
        struct TraceData { RGTexture color, depth, sceneDepth, t; };
        const TraceData& td = graph.addPass<TraceData>("Clouds Trace", queue,
            [&](RGBuilder& b, TraceData& d) {
                b.computePass();
                RGTextureDesc t{};
                t.width  = rw;
                t.height = rh;
                t.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                d.color = b.write(b.createTexture("Clouds.Raw", t), RGAccess::UnorderedAccess);
                t.format = DXGI_FORMAT_R32_FLOAT;
                d.depth = b.write(b.createTexture("Clouds.RawDepth", t), RGAccess::UnorderedAccess);
                d.sceneDepth = b.read(depth);
                if (frame.transmittance.isValid()) d.t = b.read(frame.transmittance);
                frame.readClouds(b);
                frame.readSky(b);
            },
            [this, cb = cbIn, w, h, rw, rh, offset, jitter](const TraceData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_cloudTrace);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                u32 a[9] = { ctx.uav(d.color), ctx.uav(d.depth), ctx.srv(d.sceneDepth), 0, rw, rh, w, h, offset };
                std::memcpy(&a[3], &jitter, 4);
                cmd.setPushConstants(a, 9);
                cmd.dispatch((rw + 7) / 8, (rh + 7) / 8);
            });

        struct TemporalData { RGTexture raw, rawDepth, histColor, histDepth, color, depth; };
        const TemporalData& tp = graph.addPass<TemporalData>("Clouds Temporal", queue,
            [&](RGBuilder& b, TemporalData& d) {
                b.computePass();
                d.raw      = b.read(td.color);
                d.rawDepth = b.read(td.depth);
                if (historyValid)
                {
                    d.histColor = b.read(prevColor);
                    d.histDepth = b.read(prevDepth);
                }
                d.color = b.write(curColor, RGAccess::UnorderedAccess);
                d.depth = b.write(curDepth, RGAccess::UnorderedAccess);
            },
            [this, cb = cbIn, w, h, rw, rh, offset, historyValid](const TemporalData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_cloudTemporal);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[12] = { ctx.srv(d.raw), ctx.srv(d.rawDepth), historyValid ? ctx.srv(d.histColor) : kInvalidIndex,
                                   historyValid ? ctx.srv(d.histDepth) : kInvalidIndex, ctx.uav(d.color), ctx.uav(d.depth), w, h,
                                   historyValid ? 1u : 0u, offset, rw, rh };
                cmd.setPushConstants(a, 12);
                cmd.dispatch((w + 7) / 8, (h + 7) / 8);
            });
        vs.cloudIndex ^= 1u;
        vs.cloudValid = true;
        m_stats.cloudDims[0] = w;
        m_stats.cloudDims[1] = h;
        return { tp.color, tp.depth };
    }

    RGTexture AtmosphereRenderer::addGtaoPasses(RenderGraph& graph, const WorldViewCB& cb, RGTexture depth, u32 width, u32 height, bool bentNormals)
    {
        if (!ready(m_gtao) || !ready(m_gtaoFarDepth) || !ready(m_gtaoDenoise) || !depth.isValid()) return {};
        RGTextureDesc t{};
        t.width  = width;
        t.height = height;
        t.format = bentNormals ? DXGI_FORMAT_R8G8B8A8_UNORM : DXGI_FORMAT_R8_UNORM;  // T9.3: yzw = view-space bent normal
        struct FarData { RGTexture depth, result; };
        const FarData& fp = graph.addPass<FarData>("GTAO Far Depth", RGQueue::Graphics,
            [&](RGBuilder& b, FarData& d) {
                b.computePass();
                RGTextureDesc fd{};
                fd.width  = (width + 3) / 4;
                fd.height = (height + 3) / 4;
                fd.format = DXGI_FORMAT_R32_FLOAT;
                d.depth  = b.read(depth);
                d.result = b.write(b.createTexture("GtaoFarDepth", fd), RGAccess::UnorderedAccess);
            },
            [this, cb, width, height](const FarData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_gtaoFarDepth);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[2] = { ctx.srv(d.depth), ctx.uav(d.result) };
                cmd.setPushConstants(a, 2);
                cmd.dispatch((width + 31) / 32, (height + 31) / 32);
            });
        struct RawData { RGTexture depth, farDepth, ao; };
        const RawData& raw = graph.addPass<RawData>("GTAO", RGQueue::Graphics,
            [&](RGBuilder& b, RawData& d) {
                b.computePass();
                d.depth = b.read(depth);
                d.farDepth = b.read(fp.result);
                d.ao    = b.write(b.createTexture("GtaoRaw", t), RGAccess::UnorderedAccess);
            },
            [this, cb, width, height, bentNormals](const RawData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_gtao);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[4] = { ctx.srv(d.depth), ctx.uav(d.ao), bentNormals ? 1u : 0u, ctx.srv(d.farDepth) };
                cmd.setPushConstants(a, 4);
                cmd.dispatch((width + 7) / 8, (height + 7) / 8);
            });
        struct DenoiseData { RGTexture raw, depth, ao; };
        const DenoiseData& dn = graph.addPass<DenoiseData>("GTAO Denoise", RGQueue::Graphics,
            [&](RGBuilder& b, DenoiseData& d) {
                b.computePass();
                d.raw   = b.read(raw.ao);
                d.depth = b.read(depth);
                d.ao    = b.write(b.createTexture("Gtao", t), RGAccess::UnorderedAccess);
            },
            [this, cb, width, height](const DenoiseData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_gtaoDenoise);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[3] = { ctx.srv(d.raw), ctx.srv(d.depth), ctx.uav(d.ao) };
                cmd.setPushConstants(a, 3);
                cmd.dispatch((width + 7) / 8, (height + 7) / 8);
            });
        return dn.ao;
    }

    RGTexture AtmosphereRenderer::addContactShadowPass(RenderGraph& graph, const WorldViewCB& cb, RGTexture depth, u32 width, u32 height)
    {
        if (!ready(m_contactShadow) || !depth.isValid()) return {};
        // Half render resolution; the resolve bilinearly upsamples (contact shadows are soft,
        // and this keeps the pass well under the 0.2 ms budget at 1440p).
        const u32 hw = (std::max)((width + 1) / 2, 1u);
        const u32 hh = (std::max)((height + 1) / 2, 1u);
        RGTextureDesc t{};
        t.width  = hw;
        t.height = hh;
        t.format = DXGI_FORMAT_R8_UNORM;
        struct Data { RGTexture depth, sh; };
        const Data& p = graph.addPass<Data>("Contact Shadows", RGQueue::Graphics,
            [&](RGBuilder& b, Data& d) {
                b.computePass();
                d.depth = b.read(depth);
                d.sh    = b.write(b.createTexture("ContactShadow", t), RGAccess::UnorderedAccess);
            },
            [this, cb, hw, hh](const Data& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_contactShadow);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[2] = { ctx.srv(d.depth), ctx.uav(d.sh) };
                cmd.setPushConstants(a, 2);
                cmd.dispatch((hw + 7) / 8, (hh + 7) / 8);
            });
        return p.sh;
    }
}
