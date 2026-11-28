// Acheron Engine 4.0 — Shared HLSL Shader Model 6.0 Definitions

#ifndef ACHERON_COMMON_HLSLI
#define ACHERON_COMMON_HLSLI

static const float PI     = 3.14159265359;
static const float INV_PI = 0.31830988618;

static const uint LIGHT_DIRECTIONAL = 0;
static const uint LIGHT_POINT       = 1;
static const uint LIGHT_SPOT        = 2;

static const uint MAT_FLAG_SKINNED       = 1u;
static const uint MAT_FLAG_TERRAIN_SPLAT = 2u;
static const uint MAT_FLAG_WATER         = 4u;
static const uint MAT_FLAG_FOLIAGE_WIND  = 8u;

struct GpuLight
{
    float4 positionAndType;     // xyz: world pos, w: light type (0=dir, 1=point, 2=spot)
    float4 directionAndRange;   // xyz: normalized direction, w: range
    float4 colorAndIntensity;   // rgb: linear color, w: intensity
    float4 spotParams;          // x: cosInnerAngle, y: cosOuterAngle, z: castShadows, w: unused
};

#ifndef ACHERON_CUSTOM_B0
cbuffer FrameCB : register(b0)
{
    row_major float4x4 gView;
    row_major float4x4 gProj;
    row_major float4x4 gViewProj;
    row_major float4x4 gInvViewProj;
    row_major float4x4 gCascadeViewProj[4];

    float4 gCascadeSplits;          // xyzw: far view-space split distances for cascades 0..3
    float4 gCameraPosAndTime;       // xyz: camera pos, w: elapsed time
    float4 gSunDirAndIntensity;     // xyz: direction TO sun, w: sun intensity
    float4 gSunColorAndShadowBias;  // rgb: sun color, w: shadow depth bias
    float4 gSkyZenithAndAmbient;    // rgb: zenith color, w: ambient IBL strength
    float4 gSkyHorizonAndFogStart;  // rgb: horizon color, w: fog start distance
    float4 gGroundColorAndFogDens;  // rgb: ground bounce color, w: fog density
    float4 gShadowParams;           // x: 1/shadowMapSize, y: shadowStrength, z: shadowEnabled, w: normalBias
    float4 gCloudAndWindParams;     // x: cloudCoverage, y: cloudSpeed, z: windStrength, w: waterLevel
    uint4  gLightMeta;              // x: lightCount, y: debugViewMode, z: csmCascadeCount, w: pad
};
#endif

cbuffer ObjectCB : register(b1)
{
    row_major float4x4 gWorld;
    row_major float4x4 gNormalMatrix;

    float4 gBaseColor;              // rgb: linear albedo tint, a: opacity
    float4 gPbrParams;              // x: metallic, y: roughness, z: ao, w: normalStrength
    float4 gEmissiveAndStrength;    // rgb: emissive color, w: emissive strength
    float4 gUvAndSelection;         // xy: uvTiling, z: isSelected (0..1), w: wireframeTint
    float4 gClearcoatAndUvOffset;   // x: clearcoat, y: clearcoatRoughness, z: uvOffsetX, w: uvOffsetY
    float4 gSpecialParams;          // x: subsurfaceStrength, y: windWeight, z: waterWaveAmp, w: pad
    uint4  gTextureIndices;         // x: albedoTexIdx, y: normalTexIdx, z: mrTexIdx, w: materialFlags
};

// Fast value noise & FBM for volumetric clouds, water ripples, and terrain detail
float Hash21(float2 p)
{
    p = frac(p * float2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return frac(p.x * p.y);
}

float ValueNoise2D(float2 p)
{
    float2 i = floor(p);
    float2 f = frac(p);
    float2 u = f * f * (3.0 - 2.0 * f);
    float a = Hash21(i);
    float b = Hash21(i + float2(1.0, 0.0));
    float c = Hash21(i + float2(0.0, 1.0));
    float d = Hash21(i + float2(1.0, 1.0));
    return lerp(lerp(a, b, u.x), lerp(c, d, u.x), u.y);
}

float Fbm2D(float2 p)
{
    float v = 0.0;
    float a = 0.5;
    float2x2 rot = float2x2(0.80, 0.60, -0.60, 0.80);
    [unroll]
    for (int i = 0; i < 4; ++i)
    {
        v += a * ValueNoise2D(p);
        p = mul(p, rot) * 2.04 + float2(17.1, 31.7);
        a *= 0.5;
    }
    return v;
}

// Analytical atmospheric sky + volumetric backlit cloud deck shared between Sky pass & PBR IBL
float3 EvaluateProceduralSky(float3 dir, float3 sunDir, float3 zenithCol, float3 horizonCol, float3 groundCol, float3 sunCol, bool includeSunDisk, float timeSec = 0.0, float cloudCoverage = 0.0)
{
    float3 d = normalize(dir);
    float up = d.y;

    float3 skyColor;
    if (up >= 0.0)
    {
        float t = pow(saturate(up), 0.38);
        skyColor = lerp(horizonCol, zenithCol, t);

        float sunCos = saturate(dot(d, sunDir));
        float horizonGlow = pow(1.0 - saturate(up), 4.0) * 0.38;
        float mieHalo = pow(sunCos, 8.0) * 0.42 + pow(sunCos, 96.0) * 1.45;
        skyColor += sunCol * (mieHalo + horizonGlow * saturate(sunDir.y * 2.0 + 0.35));

        if (includeSunDisk)
        {
            float disk = smoothstep(0.99930, 0.99972, sunCos);
            skyColor += sunCol * disk * 22.0;
        }

        // Procedural Volumetric Cloud Deck with Silver-Lining Sun Scattering
        if (cloudCoverage > 0.01 && up > 0.025)
        {
            float2 cloudUV = d.xz / (up + 0.14) * 1.65 + float2(timeSec * 0.018, timeSec * 0.009);
            float baseShape = Fbm2D(cloudUV);
            float detail    = Fbm2D(cloudUV * 2.8 - float2(timeSec * 0.01, 0.0));
            float density   = saturate((baseShape * 0.72 + detail * 0.28 - (1.0 - cloudCoverage * 0.82)) * 3.1);

            // Sample offset toward sun for volumetric self-shadowing
            float2 sunOff   = sunDir.xz / (max(sunDir.y, 0.15) + 0.25) * 0.14;
            float litSample = Fbm2D(cloudUV + sunOff);
            float lightTrans = saturate(1.0 - (litSample - baseShape) * 2.4);

            float silverLining = pow(sunCos, 14.0) * 0.95;
            float3 cloudLit  = lerp(horizonCol * 0.62, sunCol * 1.38 + float3(0.18, 0.18, 0.22), lightTrans);
            cloudLit += sunCol * silverLining * (1.0 - density * 0.45);
            float3 cloudDark = lerp(groundCol * 0.6 + horizonCol * 0.35, zenithCol * 0.55, 0.4);
            float3 cloudCol  = lerp(cloudDark, cloudLit, saturate(0.35 + lightTrans * 0.65));

            float horizonFade = smoothstep(0.025, 0.24, up);
            skyColor = lerp(skyColor, cloudCol, density * horizonFade * 0.88);
        }
    }
    else
    {
        float t = pow(saturate(-up), 0.45);
        skyColor = lerp(horizonCol * 0.75, groundCol, t);
    }

    return skyColor;
}

float DistributionGGX(float NdotH, float roughness)
{
    float a  = roughness * roughness;
    float a2 = a * a;
    float denom = (NdotH * NdotH) * (a2 - 1.0) + 1.0;
    return a2 / max(PI * denom * denom, 1e-6);
}

float GeometrySchlickGGX(float NdotV, float roughness)
{
    float r = roughness + 1.0;
    float k = (r * r) / 8.0;
    return NdotV / max(NdotV * (1.0 - k) + k, 1e-6);
}

float GeometrySmith(float NdotV, float NdotL, float roughness)
{
    return GeometrySchlickGGX(NdotV, roughness) * GeometrySchlickGGX(NdotL, roughness);
}

float3 FresnelSchlick(float cosTheta, float3 F0)
{
    return F0 + (1.0 - F0) * pow(saturate(1.0 - cosTheta), 5.0);
}

float3 FresnelSchlickRoughness(float cosTheta, float3 F0, float roughness)
{
    float3 maxReflect = max(float3(1.0 - roughness, 1.0 - roughness, 1.0 - roughness), F0);
    return F0 + (maxReflect - F0) * pow(saturate(1.0 - cosTheta), 5.0);
}

float3 EvaluatePbrDirect(
    float3 N, float3 V, float3 L, float3 radiance,
    float3 albedo, float metallic, float roughness, float3 F0,
    float clearcoat, float clearcoatRoughness, float subsurface = 0.0)
{
    float rawNdotL = dot(N, L);
    float NdotL = saturate(rawNdotL);

    float3 result = 0.0;
    if (NdotL > 0.0)
    {
        float NdotV = max(dot(N, V), 1e-4);
        float3 H    = normalize(V + L);
        float NdotH = saturate(dot(N, H));
        float HdotV = saturate(dot(H, V));

        float  D = DistributionGGX(NdotH, roughness);
        float  G = GeometrySmith(NdotV, NdotL, roughness);
        float3 F = FresnelSchlick(HdotV, F0);

        float3 specular = (D * G * F) / max(4.0 * NdotV * NdotL, 1e-5);
        float3 kD       = (1.0 - F) * (1.0 - metallic);
        float3 baseBrdf = kD * albedo * INV_PI + specular;

        if (clearcoat > 0.001)
        {
            float ccR = clamp(clearcoatRoughness, 0.04, 1.0);
            float Dc  = DistributionGGX(NdotH, ccR);
            float Gc  = GeometrySmith(NdotV, NdotL, ccR);
            float Fc  = (0.04 + 0.96 * pow(saturate(1.0 - HdotV), 5.0)) * clearcoat;
            float ccSpec = (Dc * Gc * Fc) / max(4.0 * NdotV * NdotL, 1e-5);
            baseBrdf = baseBrdf * (1.0 - Fc) + float3(ccSpec, ccSpec, ccSpec);
        }
        result += baseBrdf * radiance * NdotL;
    }

    // Subsurface scattering / foliage backlit translucency
    if (subsurface > 0.001)
    {
        float wrap = saturate((rawNdotL + 0.45) / 1.45);
        float backlit = pow(saturate(dot(V, -L)), 3.0);
        result += albedo * radiance * subsurface * (wrap * 0.25 + backlit * 0.65);
    }

    return result;
}

#endif // ACHERON_COMMON_HLSLI
