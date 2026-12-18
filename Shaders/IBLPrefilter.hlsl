// Acheron Engine 5.0 — Compute Pre-Integrated GGX BRDF LUT + HDR Sky Environment Map
#define ACHERON_CUSTOM_B0
#include "Common.hlsli"

cbuffer IblCB : register(b0)
{
    float4 gSunDirAndIntensity;
    float4 gSunColorAndTime;
    float4 gSkyZenithAndCoverage;
    float4 gSkyHorizonAndSpeed;
    float4 gGroundColorAndDim; // xyz: groundColor, w: unused
    uint4  gTexDims;           // x: width, y: height
};

RWTexture2D<float2> gBrdfLutOut : register(u0);
RWTexture2D<float4> gEnvMapOut  : register(u0);

float RadicalInverseVdC(uint bits)
{
    bits = (bits << 16u) | (bits >> 16u);
    bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
    bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
    bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
    bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
    return float(bits) * 2.3283064365386963e-10;
}

float2 Hammersley(uint i, uint N)
{
    return float2(float(i) / float(N), RadicalInverseVdC(i));
}

float3 ImportanceSampleGGX(float2 Xi, float roughness)
{
    float a = roughness * roughness;
    float phi = TWO_PI * Xi.x;
    float cosTheta = sqrt((1.0 - Xi.y) / max(1.0 + (a * a - 1.0) * Xi.y, 1e-6));
    float sinTheta = sqrt(max(1.0 - cosTheta * cosTheta, 0.0));
    return float3(cos(phi) * sinTheta, sin(phi) * sinTheta, cosTheta);
}

float GeometrySchlickGGX_IBL(float NdotV, float roughness)
{
    float a = roughness;
    float k = (a * a) * 0.5;
    return NdotV / max(NdotV * (1.0 - k) + k, 1e-6);
}

float GeometrySmith_IBL(float NdotV, float NdotL, float roughness)
{
    return GeometrySchlickGGX_IBL(NdotV, roughness) * GeometrySchlickGGX_IBL(NdotL, roughness);
}

// Pass 1: 128x128 RG16F Split-Sum GGX BRDF Integration LUT (executed once at startup)
[numthreads(8, 8, 1)]
void CSBrdfLut(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gTexDims.x || dtid.y >= gTexDims.y) return;

    float NdotV     = max((float(dtid.x) + 0.5) / float(gTexDims.x), 0.002);
    float roughness = max((float(dtid.y) + 0.5) / float(gTexDims.y), 0.02);

    float3 V = float3(sqrt(max(1.0 - NdotV * NdotV, 0.0)), 0.0, NdotV);
    float A = 0.0;
    float B = 0.0;

    const uint kSamples = 64u;
    for (uint i = 0u; i < kSamples; ++i)
    {
        float2 Xi = Hammersley(i, kSamples);
        float3 H  = ImportanceSampleGGX(Xi, roughness);
        float3 L  = normalize(2.0 * dot(V, H) * H - V);

        float NdotL = saturate(L.z);
        float NdotH = saturate(H.z);
        float VdotH = saturate(dot(V, H));

        if (NdotL > 0.0)
        {
            float G     = GeometrySmith_IBL(NdotV, NdotL, roughness);
            float GVis  = (G * VdotH) / max(NdotH * NdotV, 1e-5);
            float Fc    = pow(1.0 - VdotH, 5.0);
            A += (1.0 - Fc) * GVis;
            B += Fc * GVis;
        }
    }

    gBrdfLutOut[dtid.xy] = float2(A, B) / float(kSamples);
}

// Pass 2: 256x128 RGBA16F HDR Sky + 3D Volumetric Clouds Equirectangular Environment Radiance Map
[numthreads(8, 8, 1)]
void CSEnvMap(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gTexDims.x || dtid.y >= gTexDims.y) return;

    float2 uv  = (float2(dtid.xy) + 0.5) / float2(gTexDims.xy);
    float3 dir = EquirectUVToDir(uv);
    float3 sunDir = normalize(gSunDirAndIntensity.xyz);

    float3 col = EvaluateProceduralSky(
        dir, sunDir,
        gSkyZenithAndCoverage.rgb,
        gSkyHorizonAndSpeed.rgb,
        gGroundColorAndDim.rgb,
        gSunColorAndTime.rgb,
        true,
        gSunColorAndTime.w * gSkyHorizonAndSpeed.w,
        gSkyZenithAndCoverage.w,
        true);

    // Clamp extreme solar disk peak to keep glossy specular reflections rich without fireflies
    col = min(col, float3(12.0, 12.0, 12.0));
    gEnvMapOut[dtid.xy] = float4(col, 1.0);
}
