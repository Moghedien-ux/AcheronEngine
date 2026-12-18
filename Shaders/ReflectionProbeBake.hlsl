// Acheron Engine 23.0 — Hardware DXR 1.1 Parallax-Corrected Local Reflection Probe Baker (cs_6_5)
// Bakes up to 4 256x256 octahedral HDR reflection probe tiles into a 1024x256 R16G16B16A16_FLOAT atlas.

#define ACHERON_CUSTOM_B0
#include "Common.hlsli"

struct GpuRtMaterial
{
    float4 albedoAndRough;   // rgb: linear surface albedo, a: roughness
    float4 emissiveAndMetal; // rgb: emissive radiance, a: metallic
};

cbuffer ProbeBakeCB : register(b0)
{
    float4 gProbePosAndFlags;     // xyz: probe world position, w: probeIndex (0..3)
    float4 gSunDirAndInt;         // xyz: direction TO sun, w: sunIntensity
    float4 gSunColAndCounts;      // rgb: sunColor, w: asfloat(maxRtMaterialIdx) -> float(maxMatIdx)
    float4 gSkyZenithAndLightCnt; // rgb: skyZenith, w: localLightCount
    float4 gSkyHorizonAndAmb;     // rgb: skyHorizon, w: ambientIblStrength
    float4 gGroundColorAndHasDxr; // rgb: groundBounce, w: hasValidTlas (0 or 1)
};

RaytracingAccelerationStructure gSceneTLAS     : register(t0);
Texture2D<float4>               gSkyViewLut    : register(t1);
StructuredBuffer<GpuRtMaterial> gRtMaterials   : register(t2);
StructuredBuffer<GpuLight>      gLights        : register(t3);

RWTexture2D<float4>             gOutProbeAtlas : register(u0); // 1024 x 256 (4 x 256x256 tiles)

SamplerState                    gLinearClamp   : register(s0);

float3 OctDecodeProbe(float2 u)
{
    float2 f = u * 2.0 - 1.0;
    float3 n = float3(f.x, 1.0 - abs(f.x) - abs(f.y), f.y);
    float  t = saturate(-n.y);
    n.x += (n.x >= 0.0) ? -t : t;
    n.z += (n.z >= 0.0) ? -t : t;
    return normalize(n);
}

[numthreads(8, 8, 1)]
void CSBakeReflectionProbe(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= 256u || dtid.y >= 256u) return;

    const uint probeIdx = (uint)(gProbePosAndFlags.w + 0.5);
    if (probeIdx >= 4u) return;

    // Map 256x256 tile with 1px inner clamping gutter to prevent cross-tile atlas bleeding
    float2 octUv = saturate((float2(dtid.xy) - 0.5) / 254.0);
    float3 rayDir = OctDecodeProbe(octUv);
    float3 probePos = gProbePosAndFlags.xyz;

    float3 skyFallback = lerp(
        gGroundColorAndHasDxr.rgb,
        lerp(gSkyHorizonAndAmb.rgb, gSkyZenithAndLightCnt.rgb, saturate(rayDir.y * 1.4)),
        saturate(rayDir.y * 0.5 + 0.5)) * max(gSkyHorizonAndAmb.w, 0.15);

    if (gGroundColorAndHasDxr.w < 0.5)
    {
        float3 envCol = gSkyViewLut.SampleLevel(gLinearClamp,
            AtmoSkyViewDirToUV(float3(rayDir.x, max(rayDir.y, -0.05), rayDir.z)), 0).rgb;
        float3 finalFallback = (rayDir.y >= -0.02) ? max(envCol, skyFallback * 0.25) : skyFallback;
        gOutProbeAtlas[uint2(probeIdx * 256u + dtid.x, dtid.y)] = float4(min(finalFallback, 16.0), 1.0);
        return;
    }

    RayDesc ray;
    ray.Origin    = probePos;
    ray.Direction = rayDir;
    ray.TMin      = 0.25;
    ray.TMax      = 120.0;

    RayQuery<RAY_FLAG_NONE> rq;
    rq.TraceRayInline(gSceneTLAS, RAY_FLAG_NONE, 0xFF, ray);
    rq.Proceed();

    if (rq.CommittedStatus() == COMMITTED_NOTHING)
    {
        float3 skyRad = gSkyViewLut.SampleLevel(gLinearClamp,
            AtmoSkyViewDirToUV(float3(rayDir.x, max(rayDir.y, -0.05), rayDir.z)), 0).rgb;
        skyRad = (rayDir.y >= -0.08) ? lerp(skyFallback, skyRad, saturate((rayDir.y + 0.08) * 6.0)) : skyFallback;
        gOutProbeAtlas[uint2(probeIdx * 256u + dtid.x, dtid.y)] = float4(min(max(skyRad, 0.0), 16.0), 1.0);
        return;
    }

    if (!rq.CommittedTriangleFrontFace())
    {
        // Backface hit indicates ray exited geometry near probe origin — output dark interior response
        gOutProbeAtlas[uint2(probeIdx * 256u + dtid.x, dtid.y)] = float4(gGroundColorAndHasDxr.rgb * 0.12, 1.0);
        return;
    }

    float  hitDist = rq.CommittedRayT();
    float3 hitPos  = probePos + rayDir * hitDist;
    float3 sunDir  = normalize(gSunDirAndInt.xyz);

    // Sun shadow ray from hit surface
    RayDesc shRay;
    shRay.Origin    = hitPos - rayDir * 0.08;
    shRay.Direction = sunDir;
    shRay.TMin      = 0.05;
    shRay.TMax      = 90.0;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_CULL_NON_OPAQUE> shQ;
    shQ.TraceRayInline(gSceneTLAS, RAY_FLAG_NONE, 0xFF, shRay);
    shQ.Proceed();
    float sunVis = (shQ.CommittedStatus() == COMMITTED_NOTHING) ? 1.0 : 0.0;

    uint maxMatIdx = (uint)max(gSunColAndCounts.w, 0.0);
    uint instId = min(rq.CommittedInstanceID(), maxMatIdx);
    GpuRtMaterial mat = gRtMaterials[instId];
    float3 surfAlbedo   = clamp(mat.albedoAndRough.rgb, 0.03, 0.94);
    float  surfRough    = clamp(mat.albedoAndRough.a, 0.08, 1.0);
    float3 surfEmissive = min(max(mat.emissiveAndMetal.rgb, 0.0), 6.0);
    float  surfMetal    = saturate(mat.emissiveAndMetal.a);

    float  facingSun = saturate(dot(-rayDir, sunDir) * 0.55 + 0.45);
    float3 directSun = gSunColAndCounts.rgb * (gSunDirAndInt.w * 0.28 * sunVis * facingSun);

    float3 localDirect = float3(0.0, 0.0, 0.0);
    uint lCnt = min((uint)max(gSkyZenithAndLightCnt.w, 0.0), 32u);
    for (uint li = 0u; li < lCnt; ++li)
    {
        GpuLight lgt = gLights[li];
        uint lType = (uint)(lgt.positionAndType.w + 0.5);
        if (lType == LIGHT_DIRECTIONAL) continue;

        float3 toL = lgt.positionAndType.xyz - hitPos;
        float  dSq = dot(toL, toL);
        float  rng = max(lgt.directionAndRange.w, 0.05);
        if (dSq >= rng * rng) continue;

        float  dist = sqrt(max(dSq, 1e-4));
        float3 L    = toL / dist;
        float  r    = dist / rng;
        float  win  = saturate(1.0 - r * r * r * r);
        float  att  = (win * win) / (dSq + 0.45);

        if (lType == LIGHT_SPOT)
        {
            float cosAng = dot(-L, normalize(lgt.directionAndRange.xyz));
            float cone = saturate((cosAng - lgt.spotParams.y) / max(lgt.spotParams.x - lgt.spotParams.y, 1e-4));
            att *= cone * cone;
        }
        else if (lType == LIGHT_AREA_RECT || lType == LIGHT_AREA_DISK)
        {
            float facing = dot(-L, normalize(lgt.directionAndRange.xyz));
            att *= (lgt.spotParams.w > 0.5) ? abs(facing) : saturate(facing);
        }

        float hemiW = saturate(dot(-rayDir, L) * 0.6 + 0.4);
        localDirect += lgt.colorAndIntensity.rgb * (lgt.colorAndIntensity.w * att * hemiW * 0.45);
    }

    float3 ambTerm = skyFallback * lerp(0.45, 0.15, surfMetal);
    float3 hitRadiance = surfAlbedo * (directSun + localDirect + ambTerm) * lerp(1.0, 0.65, surfMetal)
                       + surfEmissive
                       + skyFallback * (surfMetal * (1.0 - surfRough * 0.5) * 0.35);

    gOutProbeAtlas[uint2(probeIdx * 256u + dtid.x, dtid.y)] = float4(min(max(hitRadiance, 0.0), 16.0), 1.0);
}
