// Acheron Engine 15.0 — Multi-Species Biome Foliage (vs_6_0 / ps_6_0)
// Renders 128,000+ GPU-culled instances across 4 botanical species (Meadow Grass,
// Clustered Alpine Wildflowers, Serrated Fern Fronds, Golden Sedge/Reeds) with
// coherent advected wind, avatar deflection, root AO, backlit SSS & 3D Froxel Mist!

#include "Common.hlsli"

struct GpuGrassBlade
{
    float4 posAndHeight;  // xyz: world base pos, w: height
    float4 dirAndTint;    // x: yawRad, y: width, z: lean, w: (species + localVar) * 0.25
};

StructuredBuffer<GpuGrassBlade> gBlades              : register(t0, space0);
Texture2D<float>                gShadowMap           : register(t1, space0);
Texture2D<float4>               gWindField           : register(t2, space0);
Texture2D<float>                gCloudShadowMap      : register(t3, space0);
Texture3D<float4>               gFroxelFog           : register(t4, space0);
StructuredBuffer<uint>          gVisibleGrassIndices : register(t5, space0);
StructuredBuffer<GpuLight>      gLights              : register(t6, space0);
SamplerComparisonState          gShadowCmp           : register(s0);
SamplerState                    gLinearClamp         : register(s1);

struct PSInput
{
    float4 svPos              : SV_Position;
    float3 worldPos           : TEXCOORD0;
    float3 normal             : TEXCOORD1;
    float2 uv                 : TEXCOORD2;
    float  viewDepth          : TEXCOORD3;
    float  tintVar            : TEXCOORD4;
    nointerpolation uint spId : TEXCOORD5;
};

static const float2 kBladeShape[7] = {
    float2(-0.50, 0.00), float2( 0.50, 0.00),
    float2(-0.42, 0.34), float2( 0.42, 0.34),
    float2(-0.24, 0.70), float2( 0.24, 0.70),
    float2( 0.00, 1.00)
};

static const uint kBladeIndices[15] = {
    0, 2, 3,  0, 3, 1,
    2, 4, 5,  2, 5, 3,
    4, 6, 5
};

static const float2 kGrassCascadeOffsets[4] = {
    float2(0.0, 0.0), float2(0.5, 0.0), float2(0.0, 0.5), float2(0.5, 0.5)
};

PSInput VSMain(uint vid : SV_VertexID, uint instId : SV_InstanceID)
{
    PSInput o;
    uint bladeIdx   = gVisibleGrassIndices[instId];
    GpuGrassBlade b = gBlades[bladeIdx];
    float2 shape    = kBladeShape[kBladeIndices[vid]];

    float  spScaled = clamp(b.dirAndTint.w, 0.0, 0.999) * 4.0;
    uint   spId     = min((uint)spScaled, 3u);
    float  localVar = frac(spScaled);

    float camDist  = length(b.posAndHeight.xyz - gCameraPosAndTime.xyz);
    float distFade = smoothstep(84.0, 52.0, camDist);

    float hNorm = shape.y;
    float yaw   = b.dirAndTint.x;
    float ca = cos(yaw), sa = sin(yaw);
    float3 rightDir = float3(ca, 0.0, -sa);
    float3 fwdDir   = float3(sa, 0.0,  ca);

    float t       = gCameraPosAndTime.w;
    float windStr = max(gCloudAndWindParams.z, 0.1);
    float2 wUv    = (b.posAndHeight.xz - gSnowTrailBounds.xy) / 160.0 + 0.5;
    float4 wf     = (wUv.x > 0.01 && wUv.x < 0.99 && wUv.y > 0.01 && wUv.y < 0.99)
        ? gWindField.SampleLevel(gLinearClamp, wUv, 0)
        : float4(0.86, 0.51, 0.5, 0.0);
    float flutter  = sin(t * (spId == 3u ? 2.1 : 2.7) + b.posAndHeight.x * 0.55 + b.posAndHeight.z * 0.42);
    float windGain = (spId == 3u) ? 1.32 : ((spId == 2u) ? 0.72 : 1.0);
    float2 windPush = (wf.xy * (0.28 + 0.45 * wf.z + 0.55 * wf.w) + float2(flutter, flutter * 0.6) * 0.16 * windStr) * windGain;

    // Species silhouette modulation:
    // 0: Meadow Grass, 1: Wildflower crown flare near tip, 2: Broad Fern Frond, 3: Tall Golden Sedge
    float widthMult = 1.0;
    if (spId == 1u && hNorm > 0.68)      widthMult = 1.85;
    else if (spId == 2u)                 widthMult = 2.45 * sin(hNorm * 2.55 + 0.35);
    else if (spId == 3u && hNorm > 0.72) widthMult = 1.45;

    float effHeight = b.posAndHeight.w * distFade;
    float effWidth  = b.dirAndTint.y * widthMult * lerp(0.25, 1.0, distFade);
    float bend      = hNorm * hNorm;
    float3 localOff = rightDir * (shape.x * effWidth)
                    + float3(0.0, hNorm * effHeight, 0.0)
                    + fwdDir * (bend * b.dirAndTint.z * effHeight)
                    + float3(windPush.x * bend, -length(windPush) * 0.08 * bend, windPush.y * bend) * distFade;

    float3 toBlade = b.posAndHeight.xyz - gPlayerPosAndRadius.xyz;
    float pDist = length(toBlade.xz);
    float pRad  = max(gPlayerPosAndRadius.w, 0.1);
    if (pDist < pRad && abs(toBlade.y) < 1.8)
    {
        float push = (1.0 - pDist / pRad);
        push = push * push;
        float2 pushDir = (pDist > 1e-3) ? (toBlade.xz / pDist) : float2(1.0, 0.0);
        localOff.x += pushDir.x * push * 0.62 * hNorm;
        localOff.z += pushDir.y * push * 0.62 * hNorm;
        localOff.y *= lerp(1.0, 0.35, push * hNorm);
    }

    float3 wp = b.posAndHeight.xyz + localOff;
    float4 vp = mul(float4(wp, 1.0), gView);
    o.svPos     = mul(float4(wp, 1.0), gViewProj);
    o.worldPos  = wp;
    o.normal    = normalize(lerp(float3(0.0, 1.0, 0.0), fwdDir + float3(0.0, 0.55, 0.0), hNorm));
    o.uv        = float2(shape.x + 0.5, hNorm);
    o.viewDepth = max(vp.z, 0.0);
    o.tintVar   = localVar;
    o.spId      = spId;
    return o;
}

float4 PSMain(PSInput input) : SV_Target
{
    // Broad-leaf serrated fern frond alpha-cutout
    if (input.spId == 2u)
    {
        float xDist   = abs(input.uv.x - 0.5) * 2.0;
        float leaflet = 0.55 + 0.45 * cos(input.uv.y * 28.0);
        if (xDist > leaflet * lerp(0.95, 0.25, input.uv.y))
            discard;
    }

    float3 N = normalize(input.normal);
    float3 V = normalize(gCameraPosAndTime.xyz - input.worldPos);
    float3 sunDir = normalize(gSunDirAndIntensity.xyz);

    float3 rootCol = float3(0.042, 0.11, 0.022);
    float3 midCol  = lerp(float3(0.12, 0.29, 0.055), float3(0.17, 0.33, 0.068), input.tintVar);
    float3 tipCol  = lerp(float3(0.22, 0.40, 0.085), float3(0.30, 0.44, 0.10), input.tintVar);

    if (input.spId == 1u)
    {
        // Clustered Alpine Wildflower patch colors (Buttercup Gold, Alpine Lavender, Azure Sky, Wild Poppy)
        float3 petalCol = (input.tintVar < 0.28) ? float3(0.96, 0.78, 0.14)
                        : (input.tintVar < 0.56) ? float3(0.68, 0.46, 0.94)
                        : (input.tintVar < 0.80) ? float3(0.34, 0.64, 0.96)
                                                 : float3(0.92, 0.26, 0.22);
        float blossom = smoothstep(0.68, 0.86, input.uv.y);
        midCol = float3(0.12, 0.30, 0.07);
        tipCol = lerp(midCol, petalCol, blossom);
    }
    else if (input.spId == 2u)
    {
        // Deep emerald-forest fern frond with lighter central midrib
        float vein = exp(-abs(input.uv.x - 0.5) * 14.0);
        rootCol = float3(0.025, 0.08, 0.020);
        midCol  = lerp(float3(0.075, 0.24, 0.048), float3(0.16, 0.36, 0.09), vein);
        tipCol  = lerp(float3(0.13, 0.32, 0.065), float3(0.20, 0.38, 0.10), vein);
    }
    else if (input.spId == 3u)
    {
        // Highland golden sedge / reed with warm ochre-wheat plume tip
        rootCol = float3(0.08, 0.12, 0.035);
        midCol  = lerp(float3(0.24, 0.29, 0.08), float3(0.32, 0.34, 0.10), input.tintVar);
        tipCol  = lerp(float3(0.56, 0.46, 0.17), float3(0.68, 0.54, 0.22), input.tintVar);
    }

    float3 albedo = (input.uv.y < 0.45)
        ? lerp(rootCol, midCol, input.uv.y / 0.45)
        : lerp(midCol, tipCol, (input.uv.y - 0.45) / 0.55);

    float snowAmt = saturate(gWeatherParams.x * (0.45 + 0.65 * input.uv.y));
    albedo = lerp(albedo, float3(0.86, 0.91, 0.97), snowAmt * 0.85);

    float shadow = 1.0;
    if (gShadowParams.z > 0.5)
    {
        uint cIdx = (input.viewDepth < gCascadeSplits.x) ? 0u : ((input.viewDepth < gCascadeSplits.y) ? 1u : 2u);
        float4 sc = mul(float4(input.worldPos + float3(0, 0.08, 0), 1.0), gCascadeViewProj[cIdx]);
        float3 ndc = sc.xyz / max(sc.w, 1e-5);
        float2 luv = float2(ndc.x * 0.5 + 0.5, -ndc.y * 0.5 + 0.5);
        if (luv.x > 0.01 && luv.x < 0.99 && luv.y > 0.01 && luv.y < 0.99 && ndc.z > 0.0 && ndc.z < 1.0)
        {
            float lit = gShadowMap.SampleCmpLevelZero(gShadowCmp, kGrassCascadeOffsets[cIdx] + luv * 0.5, ndc.z - 0.002);
            shadow = lerp(1.0 - gShadowParams.y * 0.85, 1.0, lit);
        }
    }

    float2 csUv = (input.worldPos.xz - gCameraPosAndTime.xz) / 240.0 + 0.5;
    if (csUv.x > 0.01 && csUv.x < 0.99 && csUv.y > 0.01 && csUv.y < 0.99)
    {
        float cloudVis = gCloudShadowMap.SampleLevel(gLinearClamp, csUv, 0);
        shadow *= lerp(0.55, 1.0, cloudVis);
    }

    float wrapNdotL = saturate((dot(N, sunDir) + 0.48) / 1.48);
    float backLit = pow(saturate(dot(V, -sunDir)), 3.2) * input.uv.y * 0.62;
    float3 sunCol = gSunColorAndShadowBias.rgb * gSunDirAndIntensity.w;
    float3 direct = albedo * sunCol * (wrapNdotL + backLit) * shadow;

    float3 amb = albedo * lerp(gGroundColorAndFogDens.rgb, gSkyHorizonAndFogStart.rgb, 0.40 + 0.60 * input.uv.y) * gSkyZenithAndAmbient.w;
    float ao = lerp(0.28, 1.0, pow(input.uv.y, 0.72));
    float3 color = (direct + amb) * ao;

    // Dynamic Local-Light Foliage Illumination (torches, braziers, shrine beacons, area lights)
    uint grassLightCount = min(gLightMeta.x, 32u);
    for (uint li = 0u; li < grassLightCount; ++li)
    {
        GpuLight lgt = gLights[li];
        uint lType = (uint)(lgt.positionAndType.w + 0.5);
        if (lType == LIGHT_DIRECTIONAL) continue;

        float3 toL = lgt.positionAndType.xyz - input.worldPos;
        float  dSq = dot(toL, toL);
        float  rng = max(lgt.directionAndRange.w, 0.05);
        if (dSq >= rng * rng) continue;

        float  dist = sqrt(max(dSq, 1e-4));
        float3 L    = toL / dist;
        float  r    = dist / rng;
        float  win  = saturate(1.0 - r * r * r * r);
        float  att  = (win * win) / (dSq + 0.65);

        if (lType == LIGHT_SPOT)
        {
            float3 spotDir = normalize(lgt.directionAndRange.xyz);
            float  cosAng  = dot(-L, spotDir);
            float  cone    = saturate((cosAng - lgt.spotParams.y) / max(lgt.spotParams.x - lgt.spotParams.y, 1e-4));
            att *= cone * cone;
        }
        else if (lType == LIGHT_AREA_RECT || lType == LIGHT_AREA_DISK)
        {
            float facing = dot(-L, normalize(lgt.directionAndRange.xyz));
            att *= (lgt.spotParams.w > 0.5) ? abs(facing) : saturate(facing);
        }

        float wrapL = 0.45 + 0.55 * saturate(dot(N, L) * 0.5 + 0.5);
        float backL = pow(saturate(dot(V, -L)), 2.5) * input.uv.y * 0.35;
        color += albedo * lgt.colorAndIntensity.rgb * (lgt.colorAndIntensity.w * att * (wrapL + backL) * ao);
    }

    // Rain-wet blade specular glint
    if (gWeatherParams.y > 0.05)
    {
        float3 H = normalize(sunDir + V);
        float  wetGlint = pow(saturate(dot(N, H)), 24.0) * gWeatherParams.y * shadow * input.uv.y * 0.25;
        color += sunCol * wetGlint;
    }

    float fogDensity = gGroundColorAndFogDens.w;
    if (fogDensity > 1e-5)
    {
        float dist = length(input.worldPos - gCameraPosAndTime.xyz);
        float fogDist = max(0.0, dist - gSkyHorizonAndFogStart.w);
        float fogF = 1.0 - exp(-fogDist * fogDensity * 0.65);
        float3 viewDir = normalize(input.worldPos - gCameraPosAndTime.xyz);
        float3 fogCol = EvaluateProceduralSky(viewDir, sunDir, gSkyZenithAndAmbient.rgb, gSkyHorizonAndFogStart.rgb,
                                              gGroundColorAndFogDens.rgb, gSunColorAndShadowBias.rgb, false);
        color = lerp(color, fogCol, saturate(fogF * 0.85));
    }

    // Unified 3D Froxel Volumetric In-Scattering
    if (gFroxelFog.SampleLevel(gLinearClamp, float3(0.5, 0.5, 0.0), 0).a <= 1.0)
    {
        float4 ndcClip = mul(float4(input.worldPos, 1.0), gUnjitteredViewProj);
        float2 sUv = float2((ndcClip.x / max(ndcClip.w, 1e-4)) * 0.5 + 0.5, 0.5 - (ndcClip.y / max(ndcClip.w, 1e-4)) * 0.5);
        float  fZ  = FroxelSliceFromDepth(input.viewDepth, 0.25, 140.0);
        float4 fx  = gFroxelFog.SampleLevel(gLinearClamp, float3(saturate(sUv), fZ), 0);
        color = color * fx.a + fx.rgb * 0.72;
    }

    return float4(color, 1.0);
}
