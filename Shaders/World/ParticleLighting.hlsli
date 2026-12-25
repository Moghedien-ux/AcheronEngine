#ifndef ACHERON_PARTICLE_LIGHTING_HLSLI
#define ACHERON_PARTICLE_LIGHTING_HLSLI
// =====================================================================================
// Shared particle & rain lighting (T14.1 + T7.7):
// Evaluates sun (VSM/CSM + CloudShadow + TerrainShadow + optional emitter self-shadow),
// DDGI/sky isotropic+directional ambient, moonlight, and clustered local lights
// (LocalShadow VSM + AreaLight + dual-lobe Henyey-Greenstein phase).
// =====================================================================================
#include "Shading.hlsli"
#include "Atmosphere.hlsli"

float DualLobeHG(float cosTheta, float g)
{
    const float gc = clamp(g, -0.85, 0.90);
    return (0.75 * HenyeyGreenstein(cosTheta, gc) + 0.25 * HenyeyGreenstein(cosTheta, -0.25 * gc)) * 2.5;
}

float ParticleOrderedUintToFloat(uint u)
{
    const uint mask = ((u >> 31) != 0u) ? 0x80000000u : 0xFFFFFFFFu;
    return asfloat(u ^ mask);
}

float ParticleEmitterSelfShadow(float3 p, float3 dir, float maxDist, uint emitterIdx, float selfStrength, uint boundsSrv)
{
    if (selfStrength <= 1e-4 || emitterIdx == kInvalidIndex || boundsSrv == kInvalidIndex) return 1.0;
    ByteAddressBuffer bounds = ResourceDescriptorHeap[boundsSrv];
    const uint base = emitterIdx * 32u;
    if (bounds.Load(base + 28u) == 0u) return 1.0;

    const float3 bMin = float3(ParticleOrderedUintToFloat(bounds.Load(base + 0u)),
                               ParticleOrderedUintToFloat(bounds.Load(base + 4u)),
                               ParticleOrderedUintToFloat(bounds.Load(base + 8u)));
    const float3 bMax = float3(ParticleOrderedUintToFloat(bounds.Load(base + 12u)),
                               ParticleOrderedUintToFloat(bounds.Load(base + 16u)),
                               ParticleOrderedUintToFloat(bounds.Load(base + 20u)));
    const float3 center  = 0.5 * (bMin + bMax);
    const float3 halfExt = max(0.5 * (bMax - bMin), 0.25);

    const float3 o = (p - center) / halfExt;
    const float3 d = dir / halfExt;
    const float a = dot(d, d);
    const float b = dot(o, d);
    const float c = dot(o, o) - 1.0;
    const float disc = b * b - a * c;
    if (disc <= 0.0 || a <= 1e-8) return 1.0;

    const float s = sqrt(disc);
    const float t0 = max((-b - s) / a, 0.0);
    const float t1 = min(max((-b + s) / a, 0.0), maxDist);
    const float chord = max(t1 - t0, 0.0);
    if (chord <= 1e-4) return 1.0;

    const float r2 = saturate(c - (b * b) / a + 1.0);
    const float tau = chord * (0.50 + 0.50 * (1.0 - r2)) * selfStrength * 0.65;
    return max(exp(-tau), 0.14 * exp(-0.20 * tau));
}

// Unified particle lighting core shared by ParticleSystem (T14.1/T14.2) and WeatherSystem rain/splashes (T7.7).
void EvaluateParticleLightingCore(float3 worldPos, float3 n, float3 viewDir, float2 screenPx, float viewZ,
                                  float phaseG, uint emitterIdx, float selfShadowStrength, uint boundsSrv,
                                  out float3 sunIrr, out float3 localAmb)
{
    sunIrr = 0.0;
    if (g_View.sunDirection.w > 0.0)
    {
        const float3 sunDir = g_View.sunDirection.xyz;
        uint cascade = 0;
        float shadow = SunShadow(worldPos, n, cascade);
        shadow *= CloudShadow(worldPos) * TerrainShadow(worldPos);
        shadow *= ParticleEmitterSelfShadow(worldPos, sunDir, 1e6, emitterIdx, selfShadowStrength, boundsSrv);
        sunIrr = g_View.sunColor.rgb * shadow * smoothstep(-0.02, 0.05, sunDir.y);
    }

    float3 amb = DiffuseAmbient(worldPos, n, -viewDir);
    const float3 oppSky = SkyIrradiance(-n) * g_View.skyZenith.w;
    float known;
    const float4 isoGi = SampleDdgiIsotropic(worldPos, known);
    const float3 omniAmb = isoGi.rgb + oppSky * ((1.0 - isoGi.a) * known);
    localAmb = lerp(amb, omniAmb, 0.30);

    if (g_View.moonDirection.w > 0.0 && g_View.moonDirection.y > 0.0)
    {
        const float3 md = g_View.moonDirection.xyz;
        const float wrapM = saturate((dot(n, md) + 0.65) / 1.65);
        localAmb += g_View.moonColor.rgb * (0.5 * wrapM / kPi + 0.5 * DualLobeHG(dot(viewDir, md), phaseG));
    }

    if (g_View.clusterGridSrv != kInvalidIndex && g_View.lightSrv != kInvalidIndex)
    {
        StructuredBuffer<Light> lights = ResourceDescriptorHeap[g_View.lightSrv];
        StructuredBuffer<uint2> grid   = ResourceDescriptorHeap[g_View.clusterGridSrv];
        StructuredBuffer<uint> list    = ResourceDescriptorHeap[g_View.clusterIndexSrv];
        const uint2 cell = grid[ClusterIndex(screenPx, max(viewZ, g_View.clusterParams.z))];
        for (uint k = 0; k < cell.y; ++k)
        {
            const Light L = lights[list[cell.x + k]];
            if (L.range <= 1e-4) continue;
            const float3 toL = L.position - worldPos;
            const float d2Raw = max(dot(toL, toL), 1e-4);
            const float dist = sqrt(d2Raw);
            const float3 l = toL / dist;
            const float d2 = max(d2Raw, 0.35);
            const float window = saturate(1.0 - pow(d2Raw / (L.range * L.range), 2.0));
            float atten = window * window / d2;
            if (AreaLight(L)) atten *= AreaEmission(L, l) * d2 / (d2 + 1.0 / (2.0 * kPi * AreaShapeOf(L).radiance));
            const float3 beam = L.color * LightBeam(L, worldPos, -l);
            if (all(beam <= 0.0)) continue;
            if (atten <= 1e-5) continue;
            atten *= LocalShadow(L, worldPos, n);
            atten *= ParticleEmitterSelfShadow(worldPos, l, dist, emitterIdx, selfShadowStrength * 0.45, boundsSrv);
            const float wrapNl = saturate((dot(n, l) + 0.65) / 1.65);
            const float phase  = DualLobeHG(dot(viewDir, l), phaseG);
            localAmb += beam * atten * (0.45 * wrapNl / kPi + 0.55 * phase);
        }
    }
}

#endif
