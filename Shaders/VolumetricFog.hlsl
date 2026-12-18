// Acheron Engine 7.0 — 3D Volumetric Fog & Local Point/Spot + Sun Light Shaft Raymarcher (cs_6_0)
// Casts true 3D volumetric sunbeams through arches/ruins via 4-Cascade CSM and luminous mist halos around torches!

#define ACHERON_CUSTOM_B0
#include "Common.hlsli"

cbuffer VolumetricFogCB : register(b0)
{
    row_major float4x4 gInvViewProj;
    row_major float4x4 gCascadeViewProj[4];
    float4 gCascadeSplits;
    float4 gCameraPosAndTime;       // xyz: cameraPos, w: elapsed time
    float4 gSunDirAndIntensity;     // xyz: sunDir, w: sunIntensity
    float4 gSunColorAndAniso;       // rgb: sunColor, w: Henyey-Greenstein anisotropy (0.65)
    float4 gVolParams;              // x: density, y: heightFalloff, z: maxDistance, w: frameIndex
    float4 gAmbientFogAndLightCnt;  // rgb: ambient mist color, w: active light count
    float4 gTexSizeAndInv;          // xy: halfW, halfH; zw: 1/halfW, 1/halfH
};

Texture2D<float>           gDepthTex  : register(t0);
Texture2D<float>           gShadowMap : register(t1);
StructuredBuffer<GpuLight> gLights    : register(t2);
Texture2D<float4>          gVolInput  : register(t3); // Used by CSVolumetricBlur
RWTexture2D<float4>        gVolOut    : register(u0);

SamplerState               gLinear    : register(s0);
SamplerComparisonState     gShadowCmp : register(s1);

static const float2 kVolCascadeOffsets[4] = {
    float2(0.0, 0.0), float2(0.5, 0.0), float2(0.0, 0.5), float2(0.5, 0.5)
};

float3 ReconstructWorldVol(float2 uv, float depth)
{
    float4 ndc = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0);
    float4 wp  = mul(ndc, gInvViewProj);
    return wp.xyz / max(abs(wp.w), 1e-5) * (wp.w >= 0.0 ? 1.0 : -1.0);
}

float InterleavedNoiseVol(float2 p, float frame)
{
    float2 q = p + float2(frame * 5.588238, frame * 3.719234);
    return frac(52.9829189 * frac(dot(q, float2(0.06711056, 0.00583715))));
}

float SampleVolCsm(float3 worldPos, float viewDist)
{
    uint cIdx = 3;
    if (viewDist < gCascadeSplits.x)      cIdx = 0;
    else if (viewDist < gCascadeSplits.y) cIdx = 1;
    else if (viewDist < gCascadeSplits.z) cIdx = 2;

    float4 sc = mul(float4(worldPos, 1.0), gCascadeViewProj[cIdx]);
    float3 ndc = sc.xyz / max(sc.w, 1e-5);
    float2 luv = float2(ndc.x * 0.5 + 0.5, -ndc.y * 0.5 + 0.5);
    if (luv.x <= 0.005 || luv.x >= 0.995 || luv.y <= 0.005 || luv.y >= 0.995 || ndc.z <= 0.0 || ndc.z >= 1.0)
        return 1.0;

    float2 atlasUv = kVolCascadeOffsets[cIdx] + luv * 0.5;
    return gShadowMap.SampleCmpLevelZero(gShadowCmp, atlasUv, ndc.z - 0.0025);
}

[numthreads(8, 8, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID)
{
    uint2 dim = uint2(gTexSizeAndInv.xy);
    if (dtid.x >= dim.x || dtid.y >= dim.y) return;

    float densityBase = gVolParams.x;
    if (densityBase <= 1e-5)
    {
        gVolOut[dtid.xy] = float4(0.0, 0.0, 0.0, 1.0);
        return;
    }

    float2 uv = (float2(dtid.xy) + 0.5) * gTexSizeAndInv.zw;
    float depth = gDepthTex.SampleLevel(gLinear, uv, 0);

    float3 camPos = gCameraPosAndTime.xyz;
    float3 worldEnd = ReconstructWorldVol(uv, min(depth, 0.9996));
    float3 rayVec = worldEnd - camPos;
    float sceneDist = length(rayVec);
    float3 rayDir = rayVec / max(sceneDist, 1e-4);

    float maxDist = min(sceneDist, max(gVolParams.z, 25.0));
    const int kSteps = 18;
    float jitter = InterleavedNoiseVol(float2(dtid.xy), fmod(gVolParams.w, 16.0));

    float3 sunDir = normalize(gSunDirAndIntensity.xyz);
    float cosTheta = dot(rayDir, sunDir);
    float sunPhase = HenyeyGreenstein(cosTheta, clamp(gSunColorAndAniso.w, 0.15, 0.88));
    float3 sunCol = gSunColorAndAniso.rgb * gSunDirAndIntensity.w;

    uint lightCount = min((uint)(gAmbientFogAndLightCnt.w + 0.5), 24u);
    float time = gCameraPosAndTime.w;

    float3 inScatter = float3(0.0, 0.0, 0.0);
    float transmittance = 1.0;
    float prevT = 0.5;

    for (int i = 0; i < kSteps; ++i)
    {
        float u = (float(i) + jitter) / float(kSteps);
        // Quadratic distribution gives finer sampling near foreground ruins & torches
        float curT = lerp(0.5, maxDist, u * u);
        float stepLen = max(curT - prevT, 0.05);
        prevT = curT;

        float3 P = camPos + rayDir * curT;

        // Height-attenuated animated swirling alpine/tomb mist density (hugs valley floor & braziers cleanly!)
        float hAtten = exp(-max(P.y - 0.4, 0.0) * max(gVolParams.y, 0.02) * 1.65);
        float mistNoise = 0.65 + 0.55 * ValueNoise3D(P * 0.14 + float3(time * 0.12, -time * 0.04, time * 0.08));
        float sigma = densityBase * (0.14 + 0.86 * hAtten) * mistNoise;

        // 1. Directional Sun Volumetric God-Ray Scattering (shadowed by 4-Cascade CSM!)
        float vis = SampleVolCsm(P, curT);
        float3 stepLight = sunCol * (vis * sunPhase * 0.48) + gAmbientFogAndLightCnt.rgb * 0.035;

        // 2. Local Dynamic Point/Spot Lights (Torch & Brazier Volumetric Halos!)
        for (uint li = 0; li < lightCount; ++li)
        {
            GpuLight lgt = gLights[li];
            uint lType = (uint)(lgt.positionAndType.w + 0.5);
            if (lType == LIGHT_DIRECTIONAL) continue;

            float3 toL = lgt.positionAndType.xyz - P;
            float d2 = dot(toL, toL);
            float rng = max(lgt.directionAndRange.w, 1.0);
            if (d2 < rng * rng)
            {
                float d = sqrt(d2);
                float ratio = d / rng;
                float win = saturate(1.0 - ratio * ratio);
                float att = (win * win) / (d2 + 0.65);
                if (lType == LIGHT_SPOT)
                {
                    float3 L = toL / max(d, 1e-4);
                    float cAng = dot(-L, normalize(lgt.directionAndRange.xyz));
                    float sp = saturate((cAng - lgt.spotParams.y) / max(lgt.spotParams.x - lgt.spotParams.y, 1e-4));
                    att *= sp * sp;
                }
                float localGain = (lType == LIGHT_SPOT) ? 0.14 : 0.06;
                stepLight += lgt.colorAndIntensity.rgb * (lgt.colorAndIntensity.w * att * localGain);
            }
        }

        float3 S = stepLight * sigma;
        float stepTrans = exp(-sigma * stepLen);
        float3 integ = (S - S * stepTrans) / max(sigma, 1e-5);
        inScatter += transmittance * integ;
        transmittance *= stepTrans;
        if (transmittance < 0.03) break;
    }

    gVolOut[dtid.xy] = float4(inScatter, transmittance);
}

[numthreads(8, 8, 1)]
void CSVolumetricBlur(uint3 dtid : SV_DispatchThreadID)
{
    uint2 dim = uint2(gTexSizeAndInv.xy);
    if (dtid.x >= dim.x || dtid.y >= dim.y) return;

    float2 invDim = gTexSizeAndInv.zw;
    float2 uv = (float2(dtid.xy) + 0.5) * invDim;
    float dCenter = gDepthTex.SampleLevel(gLinear, uv, 0);

    float4 sum = gVolInput[dtid.xy] * 0.36;
    float wSum = 0.36;

    static const int2 kOffs[4] = { int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1) };
    [unroll]
    for (int i = 0; i < 4; ++i)
    {
        int2 q = clamp(int2(dtid.xy) + kOffs[i] * 2, int2(0, 0), int2(dim) - 1);
        float2 quv = (float2(q) + 0.5) * invDim;
        float dq = gDepthTex.SampleLevel(gLinear, quv, 0);
        float w = 0.16 * exp(-abs(dCenter - dq) * 140.0);
        sum  += gVolInput[q] * w;
        wSum += w;
    }

    gVolOut[dtid.xy] = sum / max(wSum, 1e-4);
}
