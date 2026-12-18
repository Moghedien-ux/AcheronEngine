// Acheron Engine 5.0 — Shared HLSL Shader Model 6.0+ Definitions
// Includes Nishita-inspired Atmospheric Scattering, 3D Raymarched Volumetric Clouds,
// Pre-Integrated GGX IBL Multi-Scattering, and PBR Direct/Clearcoat/Subsurface BRDF.

#ifndef ACHERON_COMMON_HLSLI
#define ACHERON_COMMON_HLSLI

static const float PI     = 3.14159265359;
static const float TWO_PI = 6.28318530718;
static const float INV_PI = 0.31830988618;

static const uint LIGHT_DIRECTIONAL = 0;
static const uint LIGHT_POINT       = 1;
static const uint LIGHT_SPOT        = 2;
static const uint LIGHT_AREA_RECT   = 3;
static const uint LIGHT_AREA_DISK   = 4;

static const uint MAT_FLAG_SKINNED         = 1u;
static const uint MAT_FLAG_TERRAIN_SPLAT   = 2u;
static const uint MAT_FLAG_WATER           = 4u;
static const uint MAT_FLAG_FOLIAGE_WIND    = 8u;
static const uint MAT_FLAG_INSTANCED       = 16u;
static const uint MAT_FLAG_SHADING_TOON    = 32u;
static const uint MAT_FLAG_SHADING_FOLIAGE = 64u;
static const uint MAT_FLAG_SHADING_UNLIT   = 128u;
static const uint MAT_FLAG_SHADING_EYE     = 256u;

struct GpuInstanceData
{
    row_major float4x4 world;
    row_major float4x4 normalMatrix;
    row_major float4x4 prevWorld;
    float4             colorTint;
};

struct GpuBoneMatrix
{
    row_major float4x4 m;
};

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
    uint4  gLightMeta;              // x: lightCount, y: debugViewMode, z: csmCascadeCount, w: flags (bit0 = hasIBL)
    float4 gWeatherParams;          // x: snowCoverage (0..1), y: weatherWetness (0..1), z: pomStrength (0..1), w: snowTrailStrength
    float4 gSnowTrailBounds;        // xy: worldCenterXZ, z: halfExtent (36.0), w: specAaStrength
    float4 gPlayerPosAndRadius;     // xyz: player world pos, w: grass bend radius
    row_major float4x4 gUnjitteredViewProj;
    row_major float4x4 gPrevViewProj;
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
    float4 gSpecialParams;          // x: subsurfaceStrength, y: windWeight, z: waterWaveAmp, w: instanceBaseIndex
    uint4  gTextureIndices;         // x: albedoTexIdx, y: normalTexIdx, z: mrTexIdx, w: materialFlags
    float4 gStyleParams0;           // x: toonSteps, y: toonSmoothness, z: rimStrength, w: foliageTranslucency
    float4 gStyleParams1;           // rgb: shadowTint (or outlineColor in OutlinePass), w: outlineWidth
    row_major float4x4 gPrevWorld;
    float4 gHeroBrdfParams;         // x: sheenStrength, y: anisotropy, z: iridescence, w: heightScale
};

// =============================================================================
// Procedural Noise, 3D Volumetric Cloud FBM & Equirectangular Projection Helpers
// =============================================================================
float Hash21(float2 p)
{
    p = frac(p * float2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return frac(p.x * p.y);
}

float Hash31(float3 p)
{
    p = frac(p * float3(103.31, 217.57, 349.19));
    p += dot(p, p.yzx + 33.33);
    return frac((p.x + p.y) * p.z);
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

float ValueNoise3D(float3 p)
{
    float3 i = floor(p);
    float3 f = frac(p);
    float3 u = f * f * (3.0 - 2.0 * f);
    float n000 = Hash31(i + float3(0, 0, 0));
    float n100 = Hash31(i + float3(1, 0, 0));
    float n010 = Hash31(i + float3(0, 1, 0));
    float n110 = Hash31(i + float3(1, 1, 0));
    float n001 = Hash31(i + float3(0, 0, 1));
    float n101 = Hash31(i + float3(1, 0, 1));
    float n011 = Hash31(i + float3(0, 1, 1));
    float n111 = Hash31(i + float3(1, 1, 1));
    float nx00 = lerp(n000, n100, u.x);
    float nx10 = lerp(n010, n110, u.x);
    float nx01 = lerp(n001, n101, u.x);
    float nx11 = lerp(n011, n111, u.x);
    return lerp(lerp(nx00, nx10, u.y), lerp(nx01, nx11, u.y), u.z);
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

float Fbm3D(float3 p)
{
    float v = 0.0;
    float a = 0.52;
    [unroll]
    for (int i = 0; i < 4; ++i)
    {
        v += a * ValueNoise3D(p);
        p = p * 2.03 + float3(13.7, 29.3, 47.1);
        a *= 0.5;
    }
    return v;
}

float2 DirToEquirectUV(float3 d)
{
    float3 n = normalize(d);
    float u = atan2(n.z, n.x) / TWO_PI + 0.5;
    float v = acos(clamp(n.y, -1.0, 1.0)) / PI;
    return float2(u, v);
}

float3 EquirectUVToDir(float2 uv)
{
    float phi   = (uv.x - 0.5) * TWO_PI;
    float theta = uv.y * PI;
    float sinT  = sin(theta);
    return float3(sinT * cos(phi), cos(theta), sinT * sin(phi));
}

float HenyeyGreenstein(float cosTheta, float g)
{
    float g2 = g * g;
    float denom = max(1.0 + g2 - 2.0 * g * cosTheta, 1e-4);
    return (1.0 - g2) / (4.0 * PI * pow(denom, 1.5));
}

// Evaluate 3D volumetric cloud density inside a slab [h = 0..1]
float SampleVolumetricCloudDensity(float3 posKm, float heightFrac, float coverage, float timeSec)
{
    // Cumulus vertical profile: flat base, billowy rounded tops
    float verticalProfile = smoothstep(0.0, 0.16, heightFrac) * (1.0 - smoothstep(0.55, 1.0, heightFrac));
    float3 windDrift = float3(timeSec * 0.045, 0.0, timeSec * 0.022);
    float3 p = posKm * 0.42 + windDrift;

    float baseShape = Fbm3D(p);
    float billow    = ValueNoise3D(p * 2.65 - windDrift * 1.4);
    float shape     = baseShape * 0.76 + billow * 0.24;

    float threshold = lerp(0.76, 0.34, saturate(coverage));
    float d = saturate((shape - threshold) / max(1.0 - threshold, 0.12));
    return d * d * verticalProfile;
}

// =============================================================================
// Photorealistic Nishita-Inspired Sky + 3D Raymarched Volumetric Cloudscape
// =============================================================================
float3 EvaluateProceduralSky(
    float3 dir,
    float3 sunDir,
    float3 zenithCol,
    float3 horizonCol,
    float3 groundCol,
    float3 sunCol,
    bool includeSunDisk,
    float timeSec = 0.0,
    float cloudCoverage = 0.0,
    bool highQualityClouds = false)
{
    float3 d = normalize(dir);
    float up = d.y;

    float3 skyColor;
    if (up >= 0.0)
    {
        // Physically inspired Rayleigh + Mie sky gradient
        float horizonPow = pow(1.0 - saturate(up), 3.6);
        float zenithT    = pow(saturate(up), 0.42);
        skyColor = lerp(horizonCol, zenithCol, zenithT);

        // Subtle ozone absorption deepens upper sky
        skyColor *= lerp(float3(1.0, 1.0, 1.0), float3(0.86, 0.94, 1.08), saturate(up * 1.35));

        float sunCos = dot(d, sunDir);
        float sunCosPos = saturate(sunCos);
        float sunElev = saturate(sunDir.y * 2.2 + 0.15);

        // Warm golden horizon scatter + anisotropic Mie solar aureole
        float miePhase = HenyeyGreenstein(sunCos, 0.74);
        float mieHalo  = pow(sunCosPos, 6.0) * 0.24 + pow(sunCosPos, 48.0) * 0.65 + miePhase * 0.22;
        float horizonBand = horizonPow * (0.34 + 0.45 * (1.0 - sunElev));
        skyColor += sunCol * (mieHalo * (0.45 + 0.55 * sunElev) + horizonBand * 0.48);

        if (includeSunDisk)
        {
            float disk = smoothstep(0.99935, 0.99974, sunCosPos);
            float corona = pow(sunCosPos, 420.0) * 2.6;
            skyColor += sunCol * (disk * 24.0 + corona);
        }

        // 3D Volumetric Raymarched Cloudscape (Beer-Powder + HG Silver-Lining)
        if (cloudCoverage > 0.01 && up > 0.02)
        {
            if (highQualityClouds)
            {
                const float slabBottom = 1.65;
                const float slabTop    = 3.10;
                float tStart = slabBottom / max(up, 0.055);
                float tEnd   = slabTop    / max(up, 0.055);
                tEnd = min(tEnd, tStart + 11.0);

                const int kSteps = 8;
                float dt = (tEnd - tStart) / (float)kSteps;
                float3 rayStep = d * dt;
                float3 pos = d * (tStart + dt * 0.45);

                float transmittance = 1.0;
                float3 scatteredLight = 0.0;

                // Dual-lobe Henyey-Greenstein phase for forward silver-lining + back scatter
                float hgFwd  = HenyeyGreenstein(sunCos, 0.76);
                float hgBack = HenyeyGreenstein(sunCos, -0.25);
                float phase  = lerp(hgBack, hgFwd, 0.72) * 3.8 + 0.42;

                float3 sunIrradiance = sunCol * (1.45 + 0.45 * sunElev);
                float3 skyAmbientTop = lerp(horizonCol, zenithCol, 0.45) * 0.72;
                float3 skyAmbientBot = lerp(groundCol, horizonCol, 0.55) * 0.48;

                [unroll]
                for (int i = 0; i < kSteps; ++i)
                {
                    float hFrac = saturate((pos.y - slabBottom) / (slabTop - slabBottom));
                    float dens = SampleVolumetricCloudDensity(pos, hFrac, cloudCoverage, timeSec);
                    if (dens > 0.004)
                    {
                        // 2-step light march toward sun for volumetric self-shadowing
                        float sunDens = 0.0;
                        float3 sPos1 = pos + sunDir * 0.38;
                        float3 sPos2 = pos + sunDir * 0.95;
                        sunDens += SampleVolumetricCloudDensity(sPos1, saturate((sPos1.y - slabBottom) / (slabTop - slabBottom)), cloudCoverage, timeSec) * 0.55;
                        sunDens += SampleVolumetricCloudDensity(sPos2, saturate((sPos2.y - slabBottom) / (slabTop - slabBottom)), cloudCoverage, timeSec) * 0.85;

                        // Beer-Lambert attenuation + Powder multi-scatter brightening on cloud edges
                        float beer   = exp(-sunDens * 2.35);
                        float powder = 1.0 - exp(-dens * 3.2);
                        float lightEnergy = beer * (0.45 + 0.55 * powder);

                        float3 ambientCol = lerp(skyAmbientBot, skyAmbientTop, hFrac);
                        float3 stepLight  = ambientCol + sunIrradiance * lightEnergy * phase;

                        float stepAlpha = 1.0 - exp(-dens * dt * 1.15);
                        scatteredLight += transmittance * stepLight * stepAlpha;
                        transmittance  *= (1.0 - stepAlpha);
                        if (transmittance < 0.03) break;
                    }
                    pos += rayStep;
                }

                // Aerial perspective haze blends distant horizon clouds seamlessly into sky
                float horizonFade = smoothstep(0.025, 0.22, up);
                float cloudAlpha  = (1.0 - transmittance) * horizonFade;
                float3 cloudCol   = scatteredLight / max(1.0 - transmittance, 1e-4);
                skyColor = lerp(skyColor, lerp(horizonCol * 1.05, cloudCol, horizonFade), cloudAlpha * 0.94);
            }
            else
            {
                // Fast single-layer cloud deck for fog & cheap reflections
                float2 cloudUV = d.xz / (up + 0.14) * 1.55 + float2(timeSec * 0.018, timeSec * 0.009);
                float baseShape = Fbm2D(cloudUV);
                float density   = saturate((baseShape - (1.0 - cloudCoverage * 0.82)) * 2.9);
                float silver    = pow(sunCosPos, 12.0) * 0.85;
                float3 cloudCol = lerp(horizonCol * 0.65, sunCol * 1.35 + float3(0.18, 0.18, 0.22), 0.65) + sunCol * silver * 0.4;
                float horizonFade = smoothstep(0.025, 0.22, up);
                skyColor = lerp(skyColor, cloudCol, density * horizonFade * 0.85);
            }
        }
    }
    else
    {
        float t = pow(saturate(-up), 0.45);
        skyColor = lerp(horizonCol * 0.78, groundCol, t);
    }

    return skyColor;
}

// =============================================================================
// Physically Based Microfacet GGX BRDF + Multi-Scattering Split-Sum IBL
// =============================================================================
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

// Fdez-Aguera Multi-Scattering Energy Conservation for Split-Sum GGX IBL
void ComputeMultiScatterIBL(
    float3 F0,
    float2 brdfLut,
    float3 albedo,
    float metallic,
    float3 prefilteredEnv,
    float3 diffuseIrradiance,
    out float3 outDiffuseIBL,
    out float3 outSpecularIBL)
{
    float3 FssEss = F0 * brdfLut.x + brdfLut.y;
    float  Ess    = brdfLut.x + brdfLut.y;
    float  Ems    = max(1.0 - Ess, 0.0);
    float3 Favg   = F0 + (1.0 - F0) / 21.0;
    float3 Fms    = FssEss * Favg / max(1.0 - Ems * Favg, 1e-4);

    // Multi-scattering metallic specular energy recovery
    outSpecularIBL = FssEss * prefilteredEnv + (Fms * Ems) * diffuseIrradiance;

    // Energy-conserving diffuse lobe
    float3 kD = (1.0 - (FssEss + Fms * Ems)) * (1.0 - metallic);
    outDiffuseIBL = kD * albedo * diffuseIrradiance;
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
        result += albedo * radiance * subsurface * (wrap * 0.25 + backlit * 0.68);
    }

    return result;
}

// =============================================================================
// Physical Atmosphere LUT Coordinate Mapping (Transmittance + sky-view horizon)
// =============================================================================
float2 AtmoTransmittanceUV(float rKm, float mu)
{
    static const float R_p = 6360.0;
    static const float R_a = 6460.0;
    float H   = sqrt(max(R_a * R_a - R_p * R_p, 1.0));
    float rho = sqrt(max(rKm * rKm - R_p * R_p, 0.0));
    float d   = max(-rKm * mu + sqrt(max(rKm * rKm * (mu * mu - 1.0) + R_a * R_a, 0.0)), 0.0);
    float dMin = max(R_a - rKm, 0.0);
    float dMax = rho + H;
    float u = (d - dMin) / max(dMax - dMin, 1e-4);
    float v = rho / max(H, 1e-4);
    return clamp(float2(u, v), float2(0.002, 0.002), float2(0.998, 0.998));
}

float3 AtmoSkyViewUVToDir(float2 uv)
{
    float azimuth = (uv.x - 0.5) * TWO_PI;
    float v = uv.y;
    float adjV = (v < 0.5) ? (-2.0 * (v - 0.5)) : (2.0 * (v - 0.5));
    float signY = (v < 0.5) ? 1.0 : -1.0; // v=0 zenith (+1), v=0.5 horizon (0), v=1 nadir (-1)
    float sinLat = signY * (adjV * adjV);
    float cosLat = sqrt(max(1.0 - sinLat * sinLat, 0.0));
    return normalize(float3(cosLat * cos(azimuth), sinLat, cosLat * sin(azimuth)));
}

float2 AtmoSkyViewDirToUV(float3 dir)
{
    float3 d = normalize(dir);
    float u = atan2(d.z, d.x) / TWO_PI + 0.5;
    float sinLat = clamp(d.y, -1.0, 1.0);
    float adj = sqrt(abs(sinLat));
    float v = (sinLat >= 0.0) ? (0.5 - 0.5 * adj) : (0.5 + 0.5 * adj);
    return float2(frac(u), clamp(v, 0.004, 0.996));
}

// =============================================================================
// 3D Froxel & Cluster Exponential Depth Helpers + Hero BRDF Extensions
// =============================================================================
float FroxelDepthFromSlice(float sliceNorm, float nearZ, float farZ)
{
    float nz = max(nearZ, 0.01);
    float fz = max(farZ, nz + 0.1);
    return nz * pow(fz / nz, saturate(sliceNorm));
}

float FroxelSliceFromDepth(float viewDepth, float nearZ, float farZ)
{
    float nz = max(nearZ, 0.01);
    float fz = max(farZ, nz + 0.1);
    return saturate(log(max(viewDepth, nz) / nz) / max(log(fz / nz), 1e-4));
}

float DistributionCharlie(float roughness, float ndoth)
{
    float r = max(roughness, 0.08);
    float invR = 1.0 / r;
    float cos2h = ndoth * ndoth;
    float sin2h = max(1.0 - cos2h, 0.0078125);
    return (2.0 + invR) * pow(sin2h, invR * 0.5) / TWO_PI;
}

float VisibilityNeubelt(float ndotv, float ndotl)
{
    return 1.0 / max(4.0 * (ndotl + ndotv - ndotl * ndotv), 1e-4);
}

float DistributionGGXAniso(float ndoth, float tdoth, float bdoth, float ax, float ay)
{
    float a2 = max(ax * ay, 1e-4);
    float3 v = float3(ay * tdoth, ax * bdoth, a2 * ndoth);
    float  d = dot(v, v);
    return (a2 / max(d * d, 1e-5)) * INV_PI * (a2 * a2);
}

float3 EvaluateThinFilmIridescence(float cosTheta, float strength)
{
    float d = 480.0 * max(cosTheta, 0.05) + 120.0;
    float3 phase = float3(d / 650.0, d / 530.0, d / 460.0) * TWO_PI;
    float3 spectral = 0.5 + 0.5 * cos(phase);
    return lerp(float3(1.0, 1.0, 1.0), spectral * 1.35 + 0.25, saturate(strength));
}

#endif // ACHERON_COMMON_HLSLI
