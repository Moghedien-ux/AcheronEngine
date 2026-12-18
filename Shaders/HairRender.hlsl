// Acheron Engine 9.0 — GPU Strand-Based Hair Ribbon Renderer + Dual-Lobe Marschner / Kajiya-Kay Anisotropic Shading
// Procedurally expands Verlet-simulated hair strands into tapered camera-facing ribbons with zero VB/IB overhead!

#include "Common.hlsli"

struct HairParticle
{
    float3 pos;
    float  invMass;
    float3 prevPos;
    float  restLen;
};

cbuffer HairRenderCB : register(b2)
{
    float4 gRootColorAndWidth;   // rgb: root linear color, w: base strand width (m)
    float4 gTipColorAndCount;    // rgb: tip linear color, w: segmentsPerStrand
    float4 gHairShadingParams;   // x: primaryShift, y: secondaryShift, z: specPower, w: ambientScale
};

StructuredBuffer<HairParticle> gParticles   : register(t0);
StructuredBuffer<GpuLight>     gLights      : register(t1);
Texture2D<float>               gShadowAtlas : register(t2);
SamplerState                   gLinearClamp : register(s0);
SamplerComparisonState         gShadowCmp   : register(s1);

struct VSOut
{
    float4 pos       : SV_Position;
    float3 worldPos  : TEXCOORD0;
    float3 tangent   : TEXCOORD1;
    float2 strandUv  : TEXCOORD2; // x: root(0)->tip(1), y: side(-1..+1)
    float  strandId  : TEXCOORD3;
};

// 6 vertices per segment quad (2 triangles): total vertices = strandCount * (segmentsPerStrand - 1) * 6
VSOut VSMain(uint vid : SV_VertexID)
{
    uint segCount  = max((uint)(gTipColorAndCount.w + 0.5), 2u);
    uint quadsPerS = segCount - 1u;
    uint quadIdx   = vid / 6u;
    uint cornerIdx = vid % 6u;

    uint strandIdx = quadIdx / quadsPerS;
    uint segIdx    = quadIdx % quadsPerS;
    uint baseIdx   = strandIdx * segCount;

    float3 p0 = gParticles[baseIdx + segIdx].pos;
    float3 p1 = gParticles[baseIdx + segIdx + 1u].pos;
    float3 pNext = (segIdx + 2u < segCount) ? gParticles[baseIdx + segIdx + 2u].pos : (p1 + (p1 - p0));
    float3 pPrev = (segIdx > 0u) ? gParticles[baseIdx + segIdx - 1u].pos : (p0 - (p1 - p0));

    float3 t0 = normalize(p1 - pPrev);
    float3 t1 = normalize(pNext - p0);

    // 2 triangles: (0,0), (1,0), (0,1) | (1,0), (1,1), (0,1)
    static const float2 kCorners[6] = {
        float2(0.0, -1.0), float2(1.0, -1.0), float2(0.0,  1.0),
        float2(1.0, -1.0), float2(1.0,  1.0), float2(0.0,  1.0)
    };
    float2 c = kCorners[cornerIdx];

    float3 wp = lerp(p0, p1, c.x);
    float3 T  = normalize(lerp(t0, t1, c.x));
    float  u  = (float(segIdx) + c.x) / float(quadsPerS);

    // Camera-facing ribbon billboard side vector tapered cleanly toward hair tip
    float3 V = normalize(gCameraPosAndTime.xyz - wp);
    float3 side = cross(T, V);
    float sideLen = length(side);
    side = (sideLen > 1e-4) ? (side / sideLen) : float3(1.0, 0.0, 0.0);

    float width = gRootColorAndWidth.w * lerp(1.0, 0.24, u * u);
    wp += side * (c.y * width);

    VSOut o;
    o.pos      = mul(float4(wp, 1.0), gViewProj);
    o.worldPos = wp;
    o.tangent  = T;
    o.strandUv = float2(u, c.y);
    o.strandId = frac(float(strandIdx) * 0.6180339);
    return o;
}

float KajiyaSpecular(float3 T, float3 V, float3 L, float exponent)
{
    float3 H = normalize(L + V);
    float dotTH = dot(T, H);
    float sinTH = sqrt(max(1.0 - dotTH * dotTH, 0.0));
    float dirAtten = smoothstep(-1.0, 0.0, dotTH);
    return dirAtten * pow(sinTH, exponent);
}

float3 EvaluateMarschnerHairLight(float3 T, float3 V, float3 L, float3 rad, float3 baseCol, float strandVar)
{
    // Pseudo-normal perpendicular to strand tangent facing light
    float3 N = normalize(L - T * dot(L, T));
    float sinTL = sqrt(max(1.0 - dot(T, L) * dot(T, L), 0.0));
    float diff = lerp(0.28, 1.0, sinTL) * 0.72;

    // Dual-Lobe Marschner / Kajiya-Kay Anisotropic Highlights:
    // Primary R lobe (cool white cuticle reflection, shifted toward root)
    // Secondary TRT lobe (warm internal hair-color scatter, shifted toward tip)
    float3 T1 = normalize(T + N * (gHairShadingParams.x + (strandVar - 0.5) * 0.08));
    float3 T2 = normalize(T + N * (gHairShadingParams.y + (strandVar - 0.5) * 0.12));

    float spec1 = KajiyaSpecular(T1, V, L, gHairShadingParams.z);
    float spec2 = KajiyaSpecular(T2, V, L, gHairShadingParams.z * 0.42);

    // Backlit forward-scatter transmission halo through fine strands
    float backScatter = pow(saturate(dot(-V, L)), 3.0) * 0.35;

    float3 lobeR   = float3(0.92, 0.94, 0.98) * (spec1 * 0.38);
    float3 lobeTRT = baseCol * (spec2 * 0.65 + backScatter);
    return rad * (baseCol * diff + lobeR + lobeTRT);
}

float SampleHairCsmShadow(float3 wp, float viewDepth)
{
    if (gShadowParams.z < 0.5) return 1.0;

    uint cIdx = 3u;
    if (viewDepth < gCascadeSplits.x)      cIdx = 0u;
    else if (viewDepth < gCascadeSplits.y) cIdx = 1u;
    else if (viewDepth < gCascadeSplits.z) cIdx = 2u;

    float4 lp = mul(float4(wp, 1.0), gCascadeViewProj[cIdx]);
    float3 proj = lp.xyz / max(lp.w, 1e-5);
    float2 uv = float2(proj.x * 0.5 + 0.5, 0.5 - proj.y * 0.5);
    if (uv.x <= 0.004 || uv.x >= 0.996 || uv.y <= 0.004 || uv.y >= 0.996 || proj.z <= 0.0 || proj.z >= 1.0)
        return 1.0;

    float2 atlasOff = float2((cIdx & 1u) * 0.5, (cIdx >> 1u) * 0.5);
    float2 atlasUv  = clamp(atlasOff + uv * 0.5, atlasOff + 0.001, atlasOff + 0.499);
    float  bias     = max(gSunColorAndShadowBias.w * 1.4, 0.0005);

    // 4-tap PCF for soft self-consistent shadow over head/shoulders
    float t = gShadowParams.x * 1.5;
    float s0 = gShadowAtlas.SampleCmpLevelZero(gShadowCmp, atlasUv + float2(-t, -t), proj.z - bias);
    float s1 = gShadowAtlas.SampleCmpLevelZero(gShadowCmp, atlasUv + float2( t, -t), proj.z - bias);
    float s2 = gShadowAtlas.SampleCmpLevelZero(gShadowCmp, atlasUv + float2(-t,  t), proj.z - bias);
    float s3 = gShadowAtlas.SampleCmpLevelZero(gShadowCmp, atlasUv + float2( t,  t), proj.z - bias);
    return lerp(1.0, (s0 + s1 + s2 + s3) * 0.25, gShadowParams.y);
}

float4 PSMain(VSOut input) : SV_Target
{
    // Temporal alpha-to-coverage edge feathering eliminates coarse ribbon aliasing
    float dither = frac(52.9829189 * frac(dot(input.pos.xy + gCameraPosAndTime.w * 19.3, float2(0.06711056, 0.00583715))));
    if (abs(input.strandUv.y) > 0.72 + 0.28 * dither) discard;

    float3 T = normalize(input.tangent);
    float3 V = normalize(gCameraPosAndTime.xyz - input.worldPos);
    float  viewDepth = mul(float4(input.worldPos, 1.0), gView).z;

    // Subtle per-strand melanin variation + root-to-tip gradient & analytical deep self-occlusion
    float3 baseCol = lerp(gRootColorAndWidth.rgb, gTipColorAndCount.rgb, input.strandUv.x);
    baseCol *= (0.82 + 0.36 * input.strandId);
    float hairDepth = (1.0 - input.strandUv.x) * (0.45 + 0.55 * (1.0 - input.strandId));
    float domSelfShadow = lerp(0.42, 1.0, exp(-hairDepth * 1.35));
    float rootAo = lerp(0.50, 1.0, smoothstep(0.0, 0.45, input.strandUv.x)) * domSelfShadow;

    // 1. Sun directional lighting w/ CSM + dual-scattering forward transmission
    float3 sunDir = normalize(gSunDirAndIntensity.xyz);
    float  sunVis = SampleHairCsmShadow(input.worldPos, max(viewDepth, 0.1));
    float  dualScatter = exp(-hairDepth * 0.55) * pow(saturate(dot(-V, sunDir)), 2.0) * 0.32;
    float3 sunRad = gSunColorAndShadowBias.rgb * min(gSunDirAndIntensity.w, 3.0) * 0.55 * lerp(0.28, 1.0, sunVis);
    float3 col = EvaluateMarschnerHairLight(T, V, sunDir, sunRad, baseCol, input.strandId)
               + baseCol * (gSunColorAndShadowBias.rgb * min(gSunDirAndIntensity.w, 2.5) * dualScatter * sunVis);

    // 2. Nearest local torches / campfires / flashlights (up to 16 active local lights)
    uint lightCount = min(gLightMeta.x, 16u);
    for (uint i = 0; i < lightCount; ++i)
    {
        GpuLight lgt = gLights[i];
        uint lType = (uint)(lgt.positionAndType.w + 0.5);
        if (lType == LIGHT_DIRECTIONAL) continue;

        float3 toL = lgt.positionAndType.xyz - input.worldPos;
        float distSq = dot(toL, toL);
        float range = max(lgt.directionAndRange.w, 0.01);
        if (distSq >= range * range) continue;

        float dist = sqrt(max(distSq, 1e-6));
        float3 L = toL / dist;
        float r = dist / range;
        float win = saturate(1.0 - r * r * r * r);
        float atten = (win * win) / (distSq + 1.10);
        if (lType == LIGHT_SPOT)
        {
            float cosAng = dot(-L, normalize(lgt.directionAndRange.xyz));
            float cone = saturate((cosAng - lgt.spotParams.y) / max(lgt.spotParams.x - lgt.spotParams.y, 1e-4));
            atten *= cone * cone;
        }
        else if (lType == LIGHT_AREA_RECT || lType == LIGHT_AREA_DISK)
        {
            float facing = dot(-L, normalize(lgt.directionAndRange.xyz));
            atten *= (lgt.spotParams.w > 0.5) ? abs(facing) : saturate(facing);
        }
        if (atten > 0.002)
        {
            float3 lRad = min(lgt.colorAndIntensity.rgb * (lgt.colorAndIntensity.w * atten), float3(2.2, 2.2, 2.2));
            col += EvaluateMarschnerHairLight(T, V, L, lRad, baseCol, input.strandId);
        }
    }

    // 3. Ambient hemisphere fill
    float3 amb = lerp(gGroundColorAndFogDens.rgb, gSkyHorizonAndFogStart.rgb, 0.55) * gSkyZenithAndAmbient.w * gHairShadingParams.w;
    col = (col + baseCol * amb) * rootAo;

    // Soft cylindrical ribbon edge alpha falloff
    float edgeFade = 1.0 - smoothstep(0.65, 1.0, abs(input.strandUv.y));
    float tipFade  = 1.0 - smoothstep(0.86, 1.0, input.strandUv.x);
    return float4(col, edgeFade * tipFade);
}
