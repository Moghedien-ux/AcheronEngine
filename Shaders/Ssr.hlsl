// Acheron Engine 16.0 — World-Space Hierarchical-Step Screen-Space Reflections (SSR)
// Complements Hardware DXR 1.1 glossy reflections on medium/rough surfaces (or all surfaces when DXR is off).
// Output: SV_Target0 (RGBA16F): RGB = linear HDR reflected radiance, A = reflection confidence (0..1)

#define ACHERON_CUSTOM_B0
#include "Common.hlsli"

cbuffer SsrPassCB : register(b0)
{
    row_major float4x4 gViewProj;
    row_major float4x4 gInvViewProj;
    row_major float4x4 gPrevViewProj;
    float4             gCameraPosAndTime;   // xyz: camera pos, w: elapsed time
    float4             gScreenAndFade;      // xy: invScreen, z: maxTraceDist, w: roughnessFadeEnd
    float4             gRayStepAndMax;      // x: stepSize, y: maxSteps, z: thicknessBias, w: historyWeight
    float4             gRoughnessParams;    // x: minRoughness, y: maxRoughness, z: fadePower, w: dxrActive (>0.5)
};

Texture2D<float4> gGBufNormalRough  : register(t0);
Texture2D<float>  gDepthTex         : register(t1);
Texture2D<float4> gHdrScene         : register(t2);
Texture2D<float4> gRtReflTex        : register(t3);
Texture2D<float4> gTaaHistory       : register(t4);
Texture2D<float>  gHiZMip1          : register(t5);
Texture2D<float>  gHiZMip2          : register(t6);
SamplerState      gLinearClamp      : register(s0);
SamplerState      gPointClamp       : register(s1);

struct VSOut
{
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut VSMain(uint vid : SV_VertexID)
{
    VSOut o;
    o.uv  = float2((vid << 1) & 2, vid & 2);
    o.pos = float4(o.uv.x * 2.0 - 1.0, 1.0 - o.uv.y * 2.0, 0.0, 1.0);
    return o;
}

float3 ReconstructWorldPosSsr(float2 uv, float depth)
{
    float4 ndc = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0);
    float4 wp  = mul(ndc, gInvViewProj);
    return wp.xyz / max(abs(wp.w), 1e-5) * (wp.w >= 0.0 ? 1.0 : -1.0);
}

bool ProjectWorldToUvDepth(float3 worldPos, row_major float4x4 vp, out float2 outUv, out float outNdcZ)
{
    float4 clip = mul(float4(worldPos, 1.0), vp);
    if (clip.w <= 0.05)
    {
        outUv   = float2(-1.0, -1.0);
        outNdcZ = 0.0;
        return false;
    }
    float3 ndc = clip.xyz / clip.w;
    outUv   = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    outNdcZ = ndc.z;
    return (outUv.x > 0.002 && outUv.x < 0.998 && outUv.y > 0.002 && outUv.y < 0.998 && outNdcZ > 0.0 && outNdcZ < 1.0);
}

float4 PSMain(VSOut input) : SV_Target
{
    float2 uv = input.uv;
    float depth = gDepthTex.SampleLevel(gPointClamp, uv, 0);
    if (depth >= 0.9998)
    {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    float4 gbNR = gGBufNormalRough.SampleLevel(gPointClamp, uv, 0);
    if (dot(gbNR.xyz, gbNR.xyz) < 1e-4)
    {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    float3 N = normalize(gbNR.xyz);
    float  roughness = clamp(gbNR.a, 0.04, 1.0);

    bool  dxrActive = (gRoughnessParams.w > 0.5);
    float roughMin  = dxrActive ? gRoughnessParams.x : 0.02;
    float roughMax  = max(gRoughnessParams.y, roughMin + 0.05);
    if (roughness > roughMax || (dxrActive && roughness < roughMin * 0.65))
    {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    float3 worldPos = ReconstructWorldPosSsr(uv, depth);
    float3 camPos   = gCameraPosAndTime.xyz;
    float3 V        = normalize(camPos - worldPos);
    float3 R        = normalize(reflect(-V, N));

    // Early reject rays pointing back toward the surface or straight behind camera
    float NdotV = saturate(dot(N, V));
    float fresnel = 0.04 + 0.96 * pow(1.0 - NdotV, 5.0);

    float maxDist   = max(gScreenAndFade.z, 8.0);
    uint  maxSteps  = clamp((uint)gRayStepAndMax.y, 16u, 48u);
    float stepSize  = max(gRayStepAndMax.x, 0.15);
    float thickMul  = max(gRayStepAndMax.z, 0.25) * lerp(1.0, 2.4, roughness);

    // Interleaved gradient noise jitter breaks banding and seeds GGX roughness-cone jitter
    float2 pxCoord = uv / max(gScreenAndFade.xy, float2(1e-5, 1e-5));
    float  tJitter = frac(gCameraPosAndTime.w * 7.13) * 16.0;
    float  ign     = frac(52.9829189 * frac(dot(pxCoord + float2(tJitter * 5.588, tJitter * 3.719), float2(0.06711056, 0.00583715))));
    float  ignAng  = frac(52.9829189 * frac(dot(pxCoord + float2(37.0, 91.0), float2(0.06711056, 0.00583715)))) * TWO_PI;

    float3 rUp = (abs(R.y) < 0.96) ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    float3 rT  = normalize(cross(rUp, R));
    float3 rB  = cross(R, rT);
    float  coneSpread = roughness * roughness * 0.24;
    float3 jitterR = normalize(R + (rT * cos(ignAng) + rB * sin(ignAng)) * (coneSpread * sqrt(ign)));
    if (dot(jitterR, N) > 0.02) R = jitterR;

    float3 rayOrigin = worldPos + N * 0.05;
    float  t         = stepSize * (0.35 + 0.65 * ign);
    float  dt        = stepSize;

    bool   hit    = false;
    float3 hitPos = rayOrigin;
    float2 hitUv  = uv;
    float  prevT  = 0.0;

    [loop]
    for (uint i = 0u; i < maxSteps; ++i)
    {
        if (t > maxDist) break;

        float3 samplePos = rayOrigin + R * t;
        float2 rayUv;
        float  rayNdcZ;
        if (!ProjectWorldToUvDepth(samplePos, gViewProj, rayUv, rayNdcZ))
        {
            break;
        }

        float sceneD = gDepthTex.SampleLevel(gPointClamp, rayUv, 0);
        float hizD1  = gHiZMip1.SampleLevel(gPointClamp, rayUv, 0);
        float hizD2  = gHiZMip2.SampleLevel(gPointClamp, rayUv, 0);
        float stepScale = 1.0;

        if (sceneD < 0.9998)
        {
            float3 scenePos     = ReconstructWorldPosSsr(rayUv, sceneD);
            float  rayCamDist   = length(samplePos - camPos);
            float  sceneCamDist = length(scenePos - camPos);
            float  diff         = rayCamDist - sceneCamDist;
            float  thickness    = max(0.18, sceneCamDist * 0.025 + dt * 0.85) * thickMul;

            if (diff > 0.02 && diff < thickness)
            {
                // 4-step binary refinement for razor-sharp contact intersections
                float lo = prevT;
                float hi = t;
                [unroll]
                for (int b = 0; b < 4; ++b)
                {
                    float mid = 0.5 * (lo + hi);
                    float3 mp = rayOrigin + R * mid;
                    float2 mUv;
                    float  mZ;
                    if (ProjectWorldToUvDepth(mp, gViewProj, mUv, mZ))
                    {
                        float sd = gDepthTex.SampleLevel(gPointClamp, mUv, 0);
                        float3 sp = ReconstructWorldPosSsr(mUv, sd);
                        if (length(mp - camPos) > length(sp - camPos))
                        {
                            hi = mid;
                            hitUv = mUv;
                            hitPos = mp;
                        }
                        else
                        {
                            lo = mid;
                        }
                    }
                    else
                    {
                        lo = mid;
                    }
                }
                hit = true;
                break;
            }
            else if (diff < -thickness * 3.0 && abs(hizD2 - sceneD) < 0.015)
            {
                stepScale = 1.6;
            }
        }
        else if (hizD1 >= 0.9998 && hizD2 >= 0.9998)
        {
            stepScale = 1.75;
        }

        prevT = t;
        t += dt * stepScale;
        dt *= 1.06;
    }

    if (!hit)
    {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    // Contact-hardening roughness-cone gather around hitUv
    float hitDist = length(hitPos - rayOrigin);
    float blurRadiusUv = clamp(roughness * roughness * saturate(hitDist / 14.0) * 0.012, 0.0, 0.010);
    float3 reflCol = max(gHdrScene.SampleLevel(gLinearClamp, hitUv, 0).rgb, 0.0);
    if (blurRadiusUv > 0.0008)
    {
        float3 coneAccum = reflCol;
        [unroll]
        for (int k = 0; k < 4; ++k)
        {
            float ka = ignAng + float(k) * (TWO_PI * 0.25);
            float2 cuv = clamp(hitUv + float2(cos(ka), sin(ka)) * blurRadiusUv, float2(0.002, 0.002), float2(0.998, 0.998));
            coneAccum += max(gHdrScene.SampleLevel(gLinearClamp, cuv, 0).rgb, 0.0);
        }
        reflCol = coneAccum * 0.2;
    }
    float  histW   = saturate(gRayStepAndMax.w);
    if (histW > 0.01)
    {
        float2 prevUv;
        float  prevZ;
        if (ProjectWorldToUvDepth(hitPos, gPrevViewProj, prevUv, prevZ))
        {
            float3 prevCol = max(gTaaHistory.SampleLevel(gLinearClamp, prevUv, 0).rgb, 0.0);
            reflCol = lerp(reflCol, prevCol, histW * 0.55);
        }
    }
    reflCol = min(reflCol, float3(8.0, 8.0, 8.0));

    float edgeFade  = saturate(min(min(hitUv.x, 1.0 - hitUv.x), min(hitUv.y, 1.0 - hitUv.y)) * 8.0);
    float distFade  = saturate(1.0 - length(hitPos - rayOrigin) / maxDist);
    float roughBand = dxrActive
        ? smoothstep(roughMin * 0.75, roughMin + 0.16, roughness) * (1.0 - smoothstep(roughMax - 0.16, roughMax, roughness))
        : (1.0 - smoothstep(roughMax - 0.16, roughMax, roughness));

    float conf = saturate(fresnel * edgeFade * distFade * roughBand * (1.0 - roughness * 0.45));
    return float4(reflCol, conf);
}
