#ifndef ACHERON_WEATHER_HLSLI
#define ACHERON_WEATHER_HLSLI
// =====================================================================================
// T7.7 — Shared weather shading helpers:
//   * Top-down 512^2 rain occlusion depth map lookup (roofs/overhangs keep surfaces dry)
//   * Porous surface darkening, thin water film (F0 = 0.02, lower roughness)
//   * Puddles in height-map lows or world-space noise on upward-facing surfaces
//   * Analytic rain ripple normal animation inside puddles (no texture downloads)
//   * Fast ray-hit darkening for DDGI, SSGI and RT reflections
// Sources: Lagarde 2013, "Water drop 2b - Dynamic rain and its effects".
// =====================================================================================
#include "WorldShared.hlsli"

// Periodic 2D value noise (wrapped to 4096 m via worldTile so it never jitters far from 0).
float WetHash2(float2 p)
{
    p = frac(p * float2(0.1031, 0.1030));
    p += dot(p, p.yx + 33.33);
    return frac((p.x + p.y) * p.x);
}

float WetNoise(float2 p)
{
    const float2 i = floor(p);
    const float2 f = frac(p);
    const float2 u = f * f * (3.0 - 2.0 * f);
    const float a = WetHash2(i);
    const float b = WetHash2(i + float2(1.0, 0.0));
    const float c = WetHash2(i + float2(0.0, 1.0));
    const float d = WetHash2(i + float2(1.0, 1.0));
    return lerp(lerp(a, b, u.x), lerp(c, d, u.x), u.y);
}

// Reconstruct world Y of the highest rain occluder at a single texel of the 512^2 depth map.
// Reversed-Z ortho: d = 1 at topY, d = 0 at topY - depthRange (0 = open sky).
float RainCoverYFromDepth(float d)
{
    if (d <= 1e-6) return -1e9;
    return g_View.rainOcclBounds.w - (1.0 - d) * g_View.rainOcclDepthRange;
}

// Map world XZ into the 512^2 top-down rain occlusion texture UV (matches buildRainOcclusionView).
float2 RainOcclUv(float3 worldPos)
{
    const float2 t = (worldPos.xz - g_View.rainOcclBounds.xy) / g_View.rainOcclBounds.z;
    return float2(t.x, 1.0 - t.y);
}

// Single-tap cover height at worldPos.xz (-1e9 when outside map or map disabled).
float CoverHeight(uint map, float3 worldPos)
{
    if (map == kInvalidIndex) return -1e9;
    const float2 uv = RainOcclUv(worldPos);
    if (any(uv <= 0.0) || any(uv >= 1.0)) return -1e9;
    Texture2D<float> occl = ResourceDescriptorHeap[map];
    const float d = occl.SampleLevel(g_PointClamp, uv, 0);
    return RainCoverYFromDepth(d);
}
float RainCoverHeight(float3 worldPos) { return CoverHeight(g_View.rainOcclSrv, worldPos); }

// 2x2 bilinearly filtered rain-exposure comparison around uv (snapped to quad center so
// hardware GatherRed and sub-texel weights agree with zero ULP mismatch).
float RainExposure2x2(Texture2D<float> occl, float2 uv, float worldY, float res, float invRes)
{
    const float2 tc = uv * res - 0.5;
    const float2 base = floor(tc);
    const float2 f = tc - base;
    const float4 d = occl.GatherRed(g_PointClamp, (base + 1.0) * invRes);
    // GatherRed layout: w=(0,0), z=(1,0), x=(0,1), y=(1,1)
    const float4 rawY = g_View.rainOcclBounds.w - (1.0 - d) * g_View.rainOcclDepthRange;
    // Smooth 18 cm vertical margin prevents floors/slopes from self-occluding while giving soft eave falloff;
    // empty texels (d <= 1e-6) evaluate to 1.0 (open sky).
    const float4 exp4 = max(step(d, 1e-6), smoothstep(rawY - 0.30, rawY - 0.12, worldY.xxxx));
    return lerp(lerp(exp4.w, exp4.z, f.x), lerp(exp4.x, exp4.y, f.x), f.y);
}

// Exposure to falling rain (0 = sheltered under a roof/overhang, 1 = open sky).
// 3x3 tent-filtered PCF comparison (4 bilinear GatherRed quads over the 512^2 top-down depth map)
// eliminates hard texel stair-stepping along dry/wet edges under overhangs and characters.
float OpenToSky(uint map, float3 worldPos)
{
    if (map == kInvalidIndex) return 1.0;
    const float2 uv = RainOcclUv(worldPos);
    if (any(uv <= 0.0) || any(uv >= 1.0)) return 1.0;

    Texture2D<float> occl = ResourceDescriptorHeap[map];
    uint w = 512, h = 512;
    occl.GetDimensions(w, h);
    const float res = float(max(w, 1u));
    const float invRes = 1.0 / res;
    const float2 halfTexel = float2(0.5 * invRes, 0.5 * invRes);

    const float exposed = 0.25 * (
        RainExposure2x2(occl, uv + float2(-halfTexel.x, -halfTexel.y), worldPos.y, res, invRes) +
        RainExposure2x2(occl, uv + float2( halfTexel.x, -halfTexel.y), worldPos.y, res, invRes) +
        RainExposure2x2(occl, uv + float2(-halfTexel.x,  halfTexel.y), worldPos.y, res, invRes) +
        RainExposure2x2(occl, uv + float2( halfTexel.x,  halfTexel.y), worldPos.y, res, invRes));
    const float2 edge = min(uv, 1.0 - uv);
    const float boxWeight = saturate(min(edge.x, edge.y) * 12.5);
    return lerp(1.0, exposed, boxWeight);
}
float RainExposure(float3 worldPos) { return OpenToSky(g_View.rainOcclSrv, worldPos); }

// Fast analytic concentric puddle ripple normal gradient (zero textures, 1 cell lookup).
float2 PuddleRippleGradient(float2 worldXZ, float rainIntensity, float clock)
{
    const float2 q = worldXZ * 1.65;
    const float2 cell = floor(q);
    const float  r1 = WetHash2(cell * 1.37 + 0.13);
    const float  r2 = frac(r1 * 29.31 + 0.17);
    if (r2 > saturate(rainIntensity * 1.15)) return 0.0;

    const float  speed = 1.15 + 0.65 * r1;
    const float  phase = frac(clock * speed + r1 * 13.7);
    const float2 center = cell + 0.30 + 0.40 * float2(r1, frac(r1 * 17.3 + r2));
    const float2 diff = q - center;
    const float  dist2 = dot(diff, diff);
    if (dist2 > 0.20) return 0.0;
    const float  dist = sqrt(max(dist2, 1e-6));
    const float  ring = dist - phase * 0.36;
    const float  env = saturate(1.0 - abs(ring) * 14.0) * (1.0 - phase) * smoothstep(0.0, 0.08, phase) * (1.0 - smoothstep(0.30, 0.44, dist));
    return diff * (sin(ring * 52.0) * env / dist);
}

// Full wet surface + puddle + ripple modification for Shading.hlsli and RtReflections.hlsl.
// Uniform branch at entry keeps clear-weather cost at 1 uniform branch (0 extra instructions).
void ApplyWetness(float3 worldPos, float3 geoN, float porosity, float surfaceHeight, bool hasHeight,
                  inout float3 albedo, inout float roughness, inout float metallic, inout float3 f0, inout float3 n)
{
    const float wet = g_View.weatherParams.x;
    if (wet <= 0.0) return;

    const float exposure = RainExposure(worldPos);
    if (exposure <= 0.001) return;

    // Vertical faces shed water faster; downward overhangs stay dry.
    const float upMask = smoothstep(-0.20, 0.15, geoN.y);
    const float surfWet = wet * exposure * lerp(0.45, 1.0, saturate(geoN.y)) * upMask;
    const float por = saturate(porosity);

    // Porous surfaces darken as water fills surface pores (internal scattering).
    albedo *= lerp(1.0, lerp(0.88, 0.36, por), surfWet);
    // Thin water film reduces roughness (non-porous gets glossy; porous soil stays damp ~0.42
    // so puddles pop with crisp mirror contrast) and pulls dielectric F0 toward water (0.02).
    const float filmWeight = surfWet * lerp(0.85, 0.55, por);
    roughness = lerp(roughness, lerp(0.08, 0.42, por), filmWeight);
    f0 = lerp(f0, 0.02.xxx, surfWet * (1.0 - metallic) * 0.75);

    // Puddles: upward-facing surfaces only, pooling in height-map lows or fast periodic world noise.
    const float puddleLevel = g_View.weatherParams.z * 0.64;
    if (puddleLevel <= 0.001 || geoN.y <= 0.90) return;
    const float flat = saturate((geoN.y - 0.90) * 12.0);

    const float2 wp = (worldPos + g_View.worldTile.xyz).xz;
    const float wNoise = WetNoise(wp * 0.28) * 0.80 + (0.5 + 0.5 * sin(wp.x * 1.85 + wp.y * 1.25) * cos(wp.y * 2.05 - wp.x * 0.85)) * 0.20;
    const float h = hasHeight ? lerp(wNoise, saturate(surfaceHeight), 0.55) : wNoise;
    const float puddle = flat * exposure * saturate((puddleLevel - h + 0.045) * (1.0 / 0.09));
    if (puddle <= 0.001) return;

    albedo    *= lerp(1.0, 0.62, puddle);
    roughness  = lerp(roughness, 0.02, puddle);
    metallic   = lerp(metallic, 0.0, puddle);
    f0         = lerp(f0, 0.02.xxx, puddle);
    n          = normalize(lerp(n, geoN, puddle));

    // Analytic rain ripples in puddles while raining (gated by quality preset rainSplashes flag bit1).
    const float rain = g_View.weatherParams.y;
    if (rain > 0.0 && (g_View.weatherFlags & 2u) != 0u)
    {
        const float3 dv = g_View.cameraPos.xyz - worldPos;
        const float dist2 = dot(dv, dv);
        if (dist2 < 625.0)  // 25 m cutoff
        {
            const float rippleFade = 1.0 - smoothstep(196.0, 625.0, dist2);
            const float2 grad = PuddleRippleGradient(wp, rain, g_View.weatherParams.w);
            n = normalize(n + float3(grad.x, 0.0, grad.y) * (0.16 * puddle * rippleFade));
        }
    }
}

// T26.1: snow and dust where a ray hits (the same as ApplySurfaceLayers in Shading.hlsli, without its patchiness).
void ApplyCoverAtHit(float3 worldPos, float3 geoN, float weight, inout float3 albedo)
{
    float2 L = g_View.surfaceLayers.xy * weight;
    if (max(L.x, L.y) <= 0.0) return;
    if (g_View.coverTint.w > 0.0) L *= OpenToSky(g_View.roofs.x, worldPos);
    const float dust = saturate(L.y * 1.2 * saturate(geoN.y * 2.0 + 0.3) - 0.2);
    albedo = lerp(albedo, g_View.coverTint.rgb, dust * 0.8);
    const float snow = saturate((geoN.y + 0.175 - (1.2 - L.x * 1.1)) * 8.0) * saturate(L.x * 4.0);
    albedo = lerp(albedo, float3(0.86, 0.89, 0.93), snow);
}

// Fast wet darkening for ray-traced hits (DDGI, SSGI, RT reflections).
void ApplyWetnessDarkening(float3 worldPos, float3 geoN, float porosity, inout float3 albedo)
{
    const float wet = g_View.weatherParams.x;
    if (wet <= 0.0) return;
    const float exposure = RainExposure(worldPos);
    if (exposure <= 0.001) return;
    const float upMask = smoothstep(-0.20, 0.15, geoN.y);
    const float surfWet = wet * exposure * lerp(0.45, 1.0, saturate(geoN.y)) * upMask;
    albedo *= lerp(1.0, lerp(0.88, 0.36, saturate(porosity)), surfWet);
}

#endif
