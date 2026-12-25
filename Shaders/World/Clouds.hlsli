#ifndef ACHERON_CLOUDS_HLSLI
#define ACHERON_CLOUDS_HLSLI
// =====================================================================================
// Volumetric cloud layer (Phase 5), after A. Schneider, "The Real-time Volumetric Cloudscapes
// of Horizon Zero Dawn" (SIGGRAPH 2015) and S. Hillaire, "Physically Based Sky, Atmosphere
// and Cloud Rendering in Frostbite" (SIGGRAPH 2016).
//
// Units are metres, world +Y up, ground at y = 0. Altitude includes the planet curvature
// relative to the camera: h(p) = p.y + |p.xz - camera.xz|^2 / (2 R). The layer is a curved
// shell between cloudLayer.x and cloudLayer.x + cloudLayer.y.
//
// Density = weather coverage x height profile (by cloud type) x low-frequency Perlin-Worley
// shape, eroded by high-frequency Worley detail. Lighting = sun (6-tap optical depth march,
// dual-lobe Henyey-Greenstein, 3 multiple-scattering octaves) + sky ambient by height.
// =====================================================================================
#include "Atmosphere.hlsli"

static const float kCloudPlanetRadiusM = 6360000.0;
static const float kCloudShapeTile     = 5000.0;   // metres per shape noise tile (divides the weather tile)
static const float kCloudDetailTile    = 625.0;    // metres per detail noise tile

bool CloudsOn()
{
    return (g_View.atmoFlags & kAtmoClouds) != 0u && g_View.cloudShapeSrv != kInvalidIndex && g_View.cloudWeatherSrv != kInvalidIndex;
}

float CloudRemap(float x, float a, float b, float c, float d)
{
    return c + (x - a) / (b - a) * (d - c);
}

// Altitude above the ground with the curvature centred under the camera.
float CloudAltitude(float3 p)
{
    const float2 d = p.xz - g_View.cameraPos.xz;
    return p.y + dot(d, d) * (0.5 / kCloudPlanetRadiusM);
}

// Distance along rd from ro (below the shell) to the curved shell at altitude H.
// Solves ro.y + rd.y t + |rd.xz|^2 t^2 / 2R = H in the cancellation-free form.
float CloudShellDistance(float3 ro, float3 rd, float H)
{
    const float a = dot(rd.xz, rd.xz) * (0.5 / kCloudPlanetRadiusM);
    const float c = CloudAltitude(ro) - H;  // < 0 below the shell
    const float b = rd.y;
    const float disc = max(b * b - 4.0 * a * c, 0.0);
    const float den = b + sqrt(disc);
    return den > 1e-9 ? (-2.0 * c) / den : 1e9;
}

// T7.6: from ro above the shell at altitude H, distance along rd to the first (downward)
// crossing, or 1e9 when the ray never reaches it. Near root of the same quadratic, c > 0.
float CloudShellEnter(float3 ro, float3 rd, float H)
{
    const float a = dot(rd.xz, rd.xz) * (0.5 / kCloudPlanetRadiusM);
    const float c = CloudAltitude(ro) - H;
    const float b = rd.y;
    const float disc = b * b - 4.0 * a * c;
    if (b >= 0.0 || disc < 0.0) return 1e9;
    return (2.0 * c) / (-b + sqrt(disc));
}

bool CloudFlyThrough()
{
    return (g_View.atmoFlags & kAtmoCloudFlyThrough) != 0u;
}

// T7.6: camera inside the layer with the froxel fog on: the froxels carry the cloud density
// up to the fog range (FogInjectCS), the cloud trace starts where they end.
bool CloudFroxelHandoff()
{
    const float h = g_View.cameraPos.y;
    return CloudsOn() && CloudFlyThrough() && h >= g_View.cloudLayer.x && h < g_View.cloudLayer.x + g_View.cloudLayer.y &&
           (g_View.atmoFlags & kAtmoFogVolume) != 0u && g_View.fogParams.x > 0.0;
}

float CloudHeightFraction(float h)
{
    return saturate((h - g_View.cloudLayer.x) / max(g_View.cloudLayer.y, 1.0));
}

// Vertical density profile: 0 = stratus (thin, low), 0.5 = cumulus, 1 = towering cumulus.
float CloudHeightProfile(float hf, float type)
{
    // T26.16: a base as flat as the height where the vapour condenses, tops that thin out slowly.
    const float foot    = smoothstep(0.0, 0.035, hf);
    const float stratus = foot * saturate(CloudRemap(hf, 0.10, 0.28, 1.0, 0.0));
    const float cumulus = foot * saturate(CloudRemap(hf, 0.16, 0.62, 1.0, 0.0));
    const float tower   = foot * saturate(CloudRemap(hf, 0.35, 1.0, 1.0, 0.0));
    return type < 0.5 ? lerp(stratus, cumulus, type * 2.0) : lerp(cumulus, tower, type * 2.0 - 1.0);
}

// Base cloud shape without detail erosion (cheap: weather + one shape fetch). 0 outside clouds.
float CloudBaseDensity(float3 p, float hf, out float weatherCoverage)
{
    weatherCoverage = 0.0;
    if (hf <= 0.0 || hf >= 1.0) return 0.0;
    // shear: tops lean downwind
    const float2 windDir = normalize(g_View.cloudWind.xy + float2(1e-3, 0.0));
    // T10.1: + render origin (wrapped to the weather tile, which every noise tile divides)
    const float3 q = float3(p.x + g_View.cloudOrigin.x + g_View.cloudWind.x + windDir.x * hf * 400.0, p.y, p.z + g_View.cloudOrigin.y + g_View.cloudWind.y + windDir.y * hf * 400.0);

    Texture2D<float4> weather = ResourceDescriptorHeap[g_View.cloudWeatherSrv];
    const float4 w = weather.SampleLevel(g_LinearWrap, q.xz / g_View.cloudWind.z, 0);
    const float coverage = saturate(g_View.cloudLayer.z * 1.18);  // what the erosion takes from the rims
    const float cov = saturate(CloudRemap(w.r, 1.0 - coverage, 1.0, 0.0, 1.0));
    if (cov <= 0.0) return 0.0;
    const float type = saturate(g_View.cloudWind.w + (w.g - 0.5) * 0.6);
    // The middle of a cloud rises higher than its rim: domes, not slabs.
    const float rim = saturate(1.0 - cov / 0.6), dome = 1.0 - rim * rim;
    const float profile = CloudHeightProfile(saturate(hf / lerp(0.3, 1.0, dome)), type);
    if (profile <= 0.0) return 0.0;

    Texture3D<float4> shape = ResourceDescriptorHeap[g_View.cloudShapeSrv];
    const float4 s = shape.SampleLevel(g_LinearWrap, q.xzy / kCloudShapeTile, 0);
    const float lowFbm = dot(s.gba, float3(0.625, 0.25, 0.125));
    float base = saturate(CloudRemap(s.r, lowFbm - 1.0, 1.0, 0.0, 1.0));
    base *= profile;
    // coverage erodes the shape from the outside in; sqrt keeps thin coverage from vanishing
    base = saturate(CloudRemap(base, 1.0 - cov, 1.0, 0.0, 1.0)) * sqrt(cov);
    weatherCoverage = cov;
    return base;
}

// Detail erosion: wispy at the base, billowy towards the top.
float CloudErode(float base, float3 p, float hf)
{
    if (g_View.cloudDetailSrv == kInvalidIndex || g_View.cloudParams.x <= 0.0) return base;
    Texture3D<float4> detail = ResourceDescriptorHeap[g_View.cloudDetailSrv];
    float3 q = float3(p.x + g_View.cloudOrigin.x + g_View.cloudWind.x * 1.6, p.y, p.z + g_View.cloudOrigin.y + g_View.cloudWind.y * 1.6);
    // T26.16: pushed about over kilometres (whole waves in 40 km, the weather tile), so that seen from above no rows repeat
    // (gently: at most a sixth longer or shorter, or the clouds are drawn out)
    const float2 wave = q.zx * (6.2831853 / 40000.0);
    q.xz += 300.0 * sin(wave * 2.0 + 1.0) + 60.0 * sin(wave * 7.0 + sin(wave.yx * 3.0)) + 9.0 * sin(wave.yx * 31.0 + wave * 5.0);
    const float3 d = detail.SampleLevel(g_LinearWrap, q.xzy / kCloudDetailTile, 0).rgb;
    // T26.16: and once more, 4.3 times finer (3.4 m a texel): the small curls of an edge that is near.
    const float3 e = detail.SampleLevel(g_LinearWrap, q.xzy * (4.0 / kCloudDetailTile) + d.gbr * 0.12, 0).rgb;
    const float fbm = saturate((dot(d, float3(0.5, 0.26, 0.12)) + dot(e, float3(0.08, 0.04, 0.0)) - 0.22) * 1.75);
    const float mod = lerp(fbm, 1.0 - fbm, saturate(hf * 8.0));
    // The rim is eaten away, the core stays, and what is left is dense at once: cauliflower instead of cotton wool.
    const float left = saturate(CloudRemap(base, mod * g_View.cloudParams.x * 1.85 * (1.0 - 0.6 * base * base), 1.0, 0.0, 1.0));
    return saturate(left * 2.6);
}

float CloudDensity(float3 p, bool detail)
{
    const float hf = CloudHeightFraction(CloudAltitude(p));
    float cov;
    const float base = CloudBaseDensity(p, hf, cov);
    if (!detail || base <= 0.0) return base;
    return CloudErode(base, p, hf);
}

// Sun illuminance arriving at the layer (top-of-atmosphere sun x atmospheric transmittance
// at mid-layer altitude), or the gradient-sky sun colour without the physical atmosphere.
float3 CloudSunIlluminance()
{
    if (g_View.sunDirection.w <= 0.0) return 0.0;
    if ((g_View.atmoFlags & kAtmoPhysicalSky) == 0u || g_View.transmittanceSrv == kInvalidIndex) return g_View.sunColor.rgb;
    const float hKm = (g_View.cloudLayer.x + 0.5 * g_View.cloudLayer.y) * 0.001;
    return g_View.sunIlluminance.rgb * SampleSunTransmittance(AtmoBottom() + hKm, g_View.sunDirection.y);
}

struct CloudLighting
{
    float3 sun;      // sun illuminance at the layer
    float3 ambTop;   // isotropic sky radiance at the top of the layer
    float3 ambBot;   // ... at the base (ground bounce + horizon)
    float  cosSun;   // cos(view, sun)
};

// skyUp / skyDown: cosine-weighted sky radiance from above / below (SkyIrradiance form).
CloudLighting CloudSetupLightingFrom(float3 rd, float3 skyUp, float3 skyDown)
{
    CloudLighting l;
    l.sun    = CloudSunIlluminance();
    const float amb = g_View.cloudParams.y;
    l.ambTop = skyUp * amb;
    l.ambBot = skyDown * amb * 0.6 + l.ambTop * 0.25;
    l.cosSun = dot(rd, g_View.sunDirection.xyz);
    return l;
}

CloudLighting CloudSetupLighting(float3 rd)
{
    return CloudSetupLightingFrom(rd, SkyIrradiance(float3(0.0, 1.0, 0.0)), SkyIrradiance(float3(0.0, -1.0, 0.0)));
}

// Optical depth towards the sun: up to 6 taps at growing distances (60 m .. 2.5 km), all but
// the first two without detail.
float CloudSunOpticalDepth(float3 p, uint taps)
{
    const float3 s = g_View.sunDirection.xyz;
    float od = 0.0;
    float dist = 0.0;
    float len = 60.0;
    [loop] for (uint k = 0; k < taps; ++k)
    {
        const float3 q = p + s * (dist + 0.5 * len);
        od += CloudDensity(q, k < 2u) * len;
        dist += len;
        len *= 1.8;
    }
    return od * g_View.cloudLayer.w;
}

// In-scattered radiance per unit extinction at a cloud sample.
float3 CloudSampleRadiance(CloudLighting l, float3 p, float hf, float d, uint lightTaps)
{
    float3 L = 0.0;
    if (any(l.sun > 0.0))
    {
        const float od = CloudSunOpticalDepth(p, lightTaps);
        // Multiple scattering in octaves (Wrenninge 2013, Hillaire 2016): each has less energy, sees less of the cloud
        // and scatters more evenly. T26.16: five instead of three, with the energy a thick white cloud gives back
        // (about 0.6 / pi of the light on its sunny side; three octaves gave a fifth of it, grey in full sun).
        float a = 1.0, b = 1.0, c = 1.0, sum = 0.0;
        [unroll] for (uint i = 0; i < 5; ++i)
        {
            sum += a * exp(-b * od) * lerp(HenyeyGreenstein(l.cosSun, -0.2 * c), HenyeyGreenstein(l.cosSun, 0.8 * c), 0.7);
            a *= 0.78;
            b *= 0.4;
            c *= 0.5;
        }
        // powder: dark edges facing the sun (Schneider 2015), softened; not looking towards the sun
        const float powder = 1.0 - lerp(0.5, 0.1, saturate(l.cosSun * 0.5 + 0.5)) * exp(-od * 3.0);
        L += l.sun * sum * powder;
    }
    L += lerp(l.ambBot, l.ambTop, hf) * lerp(1.0, 0.45, saturate(d * (1.2 - hf)));  // the inside sees less of the sky
    return L;
}

struct CloudMarch
{
    float3 radiance;       // in-scattered light reaching the camera (before aerial perspective)
    float  transmittance;  // of the cloud layer along the ray
    float  distance;       // transmittance-weighted cloud depth (m); tEnd when empty
};

// Ray march from ro along rd over [tMin, tLimit] metres. steps: primary samples over the
// part of the ray inside the layer; jitter in [0, 1) offsets the first sample.
CloudMarch MarchClouds(float3 ro, float3 rd, float tMin, float tLimit, uint maxSteps, float jitter, bool detail, uint lightTaps, CloudLighting l)
{
    CloudMarch r;
    r.radiance = 0.0;
    r.transmittance = 1.0;
    r.distance = g_View.cloudParams.z;
    const float base = g_View.cloudLayer.x, top = base + g_View.cloudLayer.y;
    const float h0 = CloudAltitude(ro);
    const bool fly = CloudFlyThrough();
    bool dense = false;  // camera inside the layer: quadratic step distribution, fine near the camera
    float tStart, tEnd;
    if (h0 >= top)
    {
        if (!fly) return r;  // above the layer without T7.6: sky only
        // enter at the top shell, leave through the base or (grazing) back out of the top
        tStart = CloudShellEnter(ro, rd, top);
        if (tStart >= 1e9) return r;
        const float a = dot(rd.xz, rd.xz) * (0.5 / kCloudPlanetRadiusM);
        const float topExit = a > 1e-12 ? (h0 - top) / (a * tStart) : 1e9;  // far root (Vieta)
        tEnd = min(CloudShellEnter(ro, rd, base), topExit);
    }
    else if (h0 >= base)
    {
        tStart = 0.0;
        tEnd = CloudShellDistance(ro, rd, top);
        if (fly) { tEnd = min(tEnd, CloudShellEnter(ro, rd, base)); dense = true; }
    }
    else
    {
        tStart = CloudShellDistance(ro, rd, base);
        tEnd = CloudShellDistance(ro, rd, top);
    }
    tStart = max(tStart, tMin);
    tEnd = min(tEnd, min(tLimit, g_View.cloudParams.z));
    if (tStart >= tEnd) return r;
    // long grazing segments are capped: beyond ~20 km aerial perspective hides the detail
    tEnd = min(tEnd, tStart + 20000.0);

    // T26.16: long strides through empty air, short steps from just before a cloud to just behind it, growing with the
    // distance and with what already hides them. Inside the layer (dense) short steps from the camera on.
    const float len = tEnd - tStart;
    const float stride = len / float(clamp(uint(len / 160.0), 16u, maxSteps));
    const float ext = g_View.cloudLayer.w;
    float T = 1.0, dSum = 0.0, wSum = 0.0;
    float3 L = 0.0;
    bool fine = dense;
    uint emptyRun = 0;
    float t = tStart + (dense ? 5.0 : stride) * jitter;
    const uint most = maxSteps + maxSteps / 2;
    [loop] for (uint i = 0; i < most && t < tEnd; ++i)
    {
        const float3 p = ro + rd * t;
        const float hf = CloudHeightFraction(CloudAltitude(p));
        float cov;
        float d = CloudBaseDensity(p, hf, cov);
        const float room = float(most - i) * 0.6;  // never run out of steps before the end
        const float dt = max(dense ? 5.0 + 0.1 * t : max(stride * 0.3, 30.0 + 0.004 * t) * (1.0 + 2.0 * (1.0 - T)), i * 2u > most ? (tEnd - t) / room : 0.0);
        if (!fine)
        {
            if (d <= 0.0)
            {
                t += cov <= 0.0 ? stride * 1.7 : stride;
                continue;
            }
            // Somewhere since the last stride the cloud began.
            fine = true;
            emptyRun = 0;
            t = max(t - stride + dt * jitter, tStart);
            continue;
        }
        if (d > 0.0 && detail) d = CloudErode(d, p, hf);
        if (d > 0.0)
        {
            emptyRun = 0;
            const float sigma = d * ext;
            // past 10 km a shorter light march
            const float3 S = sigma * CloudSampleRadiance(l, p, hf, d, t < 10000.0 ? lightTaps : min(lightTaps, 3u));
            const float sampleT = exp(-sigma * dt);
            L += T * (S - S * sampleT) / max(sigma, 1e-7);  // energy-conserving (Hillaire 2015)
            const float absorbed = T * (1.0 - sampleT);
            dSum += t * absorbed;
            wSum += absorbed;
            T *= sampleT;
            if (T < 0.01) break;
        }
        else if (!dense && ++emptyRun > uint(stride / dt) + 2u) fine = false;
        t += dt;
    }
    // fade the far end out so the trace limit never shows as an edge
    const float fade = 1.0 - smoothstep(0.7 * g_View.cloudParams.z, g_View.cloudParams.z, wSum > 1e-4 ? dSum / wSum : tEnd);
    r.radiance = L * fade;
    r.transmittance = lerp(1.0, T, fade);
    r.distance = wSum > 1e-4 ? dSum / wSum : g_View.cloudParams.z;
    return r;
}

#endif
