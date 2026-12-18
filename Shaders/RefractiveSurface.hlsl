// Acheron Engine 9.0 — Refractive Glacial Ice, Crystal & Architectural Glass Shader (vs_6_0 / ps_6_0)
// Samples Opaque Scene Color Copy with RGB Chromatic Dispersion Refraction, Beer-Lambert Ice Thickness Absorption,
// Schlick Fresnel Sky/Environment Reflections & Sparkling Internal Frost Caustics!

#include "Common.hlsli"

Texture2D<float4> gOpaqueSceneCopy : register(t0);
Texture2D<float4> gEnvMap          : register(t1);
StructuredBuffer<GpuLight> gLights : register(t2);
SamplerState      gLinearClamp     : register(s0);

struct VSInput
{
    float3 position    : POSITION;
    float3 normal      : NORMAL;
    float4 tangent     : TANGENT;
    float2 texCoord    : TEXCOORD0;
    float4 color       : COLOR0;
    uint4  boneIndices : BLENDINDICES0;
    float4 boneWeights : BLENDWEIGHT0;
};

struct VSOut
{
    float4 pos       : SV_Position;
    float3 worldPos  : TEXCOORD0;
    float3 worldN    : TEXCOORD1;
    float2 uv        : TEXCOORD2;
    float4 clipPos   : TEXCOORD3;
    float  viewDepth : TEXCOORD4;
};

VSOut VSMain(VSInput input)
{
    VSOut o;
    float4 wp = mul(float4(input.position, 1.0), gWorld);
    float4 vp = mul(wp, gView);
    o.worldPos  = wp.xyz;
    o.worldN    = normalize(mul(float4(input.normal, 0.0), gNormalMatrix).xyz);
    o.uv        = input.texCoord * gUvAndSelection.xy;
    o.clipPos   = mul(wp, gViewProj);
    o.pos       = o.clipPos;
    o.viewDepth = max(vp.z, 0.05);
    return o;
}

float4 PSMain(VSOut input) : SV_Target
{
    float3 N = normalize(input.worldN);
    float3 V = normalize(gCameraPosAndTime.xyz - input.worldPos);
    if (dot(N, V) < 0.0) N = -N;

    // Procedural crystalline micro-facet normal perturbation for refractive ice/crystal sparkle
    float facet1 = Fbm3D(input.worldPos * 3.8);
    float facet2 = Fbm3D(input.worldPos * 3.8 + float3(0.08, 0.04, 0.06));
    float facet3 = Fbm3D(input.worldPos * 3.8 + float3(-0.05, 0.09, 0.03));
    float3 microN = normalize(N + float3(facet2 - facet1, facet3 - facet1, facet1 - 0.5) * 0.42);

    float2 screenUv = float2(
        input.clipPos.x / max(abs(input.clipPos.w), 1e-5) * 0.5 + 0.5,
        0.5 - input.clipPos.y / max(abs(input.clipPos.w), 1e-5) * 0.5);

    // Chromatic Dispersion Refraction (R/G/B bent at distinct IORs through crystalline ice/glass!)
    float3 viewN = mul(float4(microN, 0.0), gView).xyz;
    float2 refrBase = viewN.xy * (0.058 * (1.0 - gPbrParams.y * 0.4));
    float2 uvR = clamp(screenUv + refrBase * 0.80, float2(0.002, 0.002), float2(0.998, 0.998));
    float2 uvG = clamp(screenUv + refrBase * 1.00, float2(0.002, 0.002), float2(0.998, 0.998));
    float2 uvB = clamp(screenUv + refrBase * 1.24, float2(0.002, 0.002), float2(0.998, 0.998));

    float4 tapCenter = gOpaqueSceneCopy.SampleLevel(gLinearClamp, clamp(screenUv, float2(0.002, 0.002), float2(0.998, 0.998)), 0);
    float4 tapR      = gOpaqueSceneCopy.SampleLevel(gLinearClamp, uvR, 0);
    float4 tapG      = gOpaqueSceneCopy.SampleLevel(gLinearClamp, uvG, 0);
    float4 tapB      = gOpaqueSceneCopy.SampleLevel(gLinearClamp, uvB, 0);

    // Depth-guarded foreground rejection prevents pillars/characters in front from ghosting inside crystal refraction
    float3 refracted;
    refracted.r = (tapR.a > 0.05 && tapR.a < input.viewDepth - 0.08) ? tapCenter.r : tapR.r;
    refracted.g = (tapG.a > 0.05 && tapG.a < input.viewDepth - 0.08) ? tapCenter.g : tapG.g;
    refracted.b = (tapB.a > 0.05 && tapB.a < input.viewDepth - 0.08) ? tapCenter.b : tapB.b;
    // Keep refracted background HDR controlled so crystal facets & absorption stay crisp and legible
    refracted = min(refracted, float3(2.8, 2.8, 2.8));

    // Deep Beer-Lambert glacial sapphire-cyan absorption (thicker center turns jewel blue, thin ridges glow cyan!)
    float NdotV = saturate(dot(microN, V));
    float thickness = lerp(0.85, 2.65, NdotV);
    float3 tint = clamp(gBaseColor.rgb, float3(0.08, 0.35, 0.58), float3(0.92, 0.97, 1.0));
    float3 absorbCoeff = (float3(1.0, 1.0, 1.0) - tint) * 2.4 + float3(0.45, 0.08, 0.02);
    float3 absorption = exp(-absorbCoeff * thickness);
    refracted = refracted * absorption * 0.82;

    // Internal frozen fracture veins + jewel-like rim fresnel caustics (no flat white washout!)
    float frostVein = pow(saturate(Fbm3D(input.worldPos * 7.2 + V * 0.45)), 3.6);
    float rimGlow   = pow(1.0 - NdotV, 3.2);
    float3 internalGlow = tint * (frostVein * 0.45 + rimGlow * 0.38) + gEmissiveAndStrength.rgb * (gEmissiveAndStrength.w * (0.18 + 0.55 * rimGlow));

    // Schlick Fresnel reflection (IOR ~1.31 -> F0 = 0.03) scaled cleanly for dark caves vs open sky
    float F = 0.03 + 0.97 * pow(1.0 - NdotV, 4.5);
    float3 R = reflect(-V, microN);
    float3 envRefl = ((gLightMeta.w & 1u) != 0u)
        ? gEnvMap.SampleLevel(gLinearClamp, DirToEquirectUV(R), 0).rgb
        : lerp(gSkyHorizonAndFogStart.rgb, gSkyZenithAndAmbient.rgb, saturate(R.y * 0.5 + 0.5));
    envRefl *= (0.18 + 0.25 * gSkyZenithAndAmbient.w);

    // Sharp faceted specular glints from directional sun & nearest dynamic firelights
    float3 sunDir = normalize(gSunDirAndIntensity.xyz);
    float3 Hsun = normalize(sunDir + V);
    float3 specGlint = gSunColorAndShadowBias.rgb * (pow(saturate(dot(microN, Hsun)), 160.0) * gSunDirAndIntensity.w * 0.45);

    uint lightCount = min(gLightMeta.x, 16u);
    for (uint i = 0; i < lightCount; ++i)
    {
        GpuLight lgt = gLights[i];
        uint lType = (uint)(lgt.positionAndType.w + 0.5);
        if (lType == LIGHT_DIRECTIONAL) continue;
        float3 toL = lgt.positionAndType.xyz - input.worldPos;
        float dSq = dot(toL, toL);
        float rng = max(lgt.directionAndRange.w, 0.01);
        if (dSq >= rng * rng) continue;
        float3 L = toL * rsqrt(max(dSq, 1e-6));
        float3 H = normalize(L + V);
        float r = sqrt(dSq) / rng;
        float win = saturate(1.0 - r * r * r * r);
        float atten = (win * win) / (dSq + 0.85);
        float spec = pow(saturate(dot(microN, H)), 128.0);
        // Warm orange campfire/brazier light scattering softly through frozen blue crystal edges!
        float trans = pow(saturate(dot(-V, L)), 2.2) * 0.24;
        specGlint += lgt.colorAndIntensity.rgb * (lgt.colorAndIntensity.w * atten * (spec * 0.85 + trans * tint));
    }

    float3 finalCol = lerp(refracted + internalGlow, envRefl, saturate(F * 0.65)) + min(specGlint, float3(2.5, 2.5, 2.5));

    // Distance atmospheric fog matching opaque scene haze
    float fogDensity = gGroundColorAndFogDens.w;
    if (fogDensity > 1e-6)
    {
        float3 camToPos = input.worldPos - gCameraPosAndTime.xyz;
        float  camDist  = length(camToPos);
        float  fogDist  = max(camDist - gSkyHorizonAndFogStart.w * 0.45, 0.0);
        float  heightFade = exp(-max(input.worldPos.y + 4.0, 0.0) * 0.022);
        float  fogF     = saturate(1.0 - exp(-fogDist * fogDensity * (0.45 + 0.55 * heightFade)));
        float3 fogCol   = EvaluateProceduralSky(normalize(camToPos), sunDir,
            gSkyZenithAndAmbient.rgb, gSkyHorizonAndFogStart.rgb,
            gGroundColorAndFogDens.rgb, gSunColorAndShadowBias.rgb, false);
        finalCol = lerp(finalCol, fogCol, fogF * 0.72);
    }

    return float4(finalCol, 1.0);
}
