// Acheron Engine 13.0 — Spectral Trochoidal Ocean & Physical Sky/DXR Reflections (vs_6_0 / ps_6_0)
// Multi-directional 8-wave Gerstner displacement + dual-cascade animated capillary ripples,
// Beer-Lambert depth absorption, seabed caustics, shoreline foam, DXR & Sky-View LUT reflections!

#include "Common.hlsli"

cbuffer OceanParamsCB : register(b2)
{
    float4 gOceanWaves;       // x: waveAmp, y: choppiness, z: foamStrength, w: waterLevel
    float4 gOceanScreenTime;  // x: invScreenW, y: invScreenH, z: elapsedTime, w: cloudShadowStr
    float4 gOceanCloudCenter; // x: camWorldX, y: camWorldZ, z: invCloudShadowSpan, w: unused
};

Texture2D<float4>          gOpaqueSceneCopy : register(t0); // rgb: HDR seabed/scene, a: linear viewDepth!
Texture2D<float4>          gEnvMap          : register(t1);
Texture2D<float>           gCloudShadowMap  : register(t2);
StructuredBuffer<GpuLight> gLights          : register(t3);
Texture2D<float4>          gSkyViewLut      : register(t4);
Texture2D<float4>          gRtReflTex       : register(t5);
Texture3D<float4>          gFroxelFog       : register(t6);
Texture2D<float4>          gOceanDispMap    : register(t7);
Texture2D<float4>          gOceanNormalMap  : register(t8);
Texture2D<float2>          gWaterRippleMap  : register(t9);
SamplerState               gLinearClamp     : register(s0);
SamplerState               gLinearWrap      : register(s1);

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

struct PSInput
{
    float4 svPos     : SV_Position;
    float3 worldPos  : TEXCOORD0;
    float3 normal    : TEXCOORD1;
    float2 uv        : TEXCOORD2;
    float  viewDepth : TEXCOORD3;
    float  crestFoam : TEXCOORD4;
};

struct WaveOctave
{
    float2 dir;
    float  freq;
    float  speed;
    float  ampMul;
};

static const WaveOctave kWaves[8] = {
    { float2( 0.86,  0.51), 0.22, 1.45, 0.42 },
    { float2( 0.54, -0.84), 0.34, 1.85, 0.28 },
    { float2(-0.62,  0.78), 0.49, 2.25, 0.19 },
    { float2( 0.94, -0.34), 0.72, 2.75, 0.12 },
    { float2(-0.32, -0.95), 1.05, 3.30, 0.08 },
    { float2( 0.24,  0.97), 1.48, 3.85, 0.05 },
    { float2(-0.91,  0.41), 2.05, 4.40, 0.03 },
    { float2( 0.72,  0.69), 2.75, 5.10, 0.02 }
};

PSInput VSMain(VSInput input)
{
    PSInput o;
    float4 wp = mul(float4(input.position, 1.0), gWorld);
    float t   = gOceanScreenTime.z;
    float amp = max(gOceanWaves.x, 0.04);
    float chp = saturate(gOceanWaves.y);

    float3 disp = float3(0.0, 0.0, 0.0);
    float3 normAccum = float3(0.0, 1.0, 0.0);
    float  jacobian = 0.0;

    [unroll]
    for (int i = 0; i < 8; ++i)
    {
        float2 d = kWaves[i].dir;
        float  w = kWaves[i].freq;
        float  a = amp * kWaves[i].ampMul;
        float  phase = dot(d, wp.xz) * w + t * kWaves[i].speed;
        float  s = sin(phase);
        float  c = cos(phase);

        float  q = chp / max(w * a * 4.2, 1.0);
        disp.x += q * a * d.x * c;
        disp.z += q * a * d.y * c;
        disp.y += a * s;

        normAccum.x -= d.x * w * a * c;
        normAccum.z -= d.y * w * a * c;
        jacobian    += saturate(s) * kWaves[i].ampMul;
    }

    // Blend analytical waves with tiled GPU Compute JONSWAP spectral displacement + avatar wake ripples
    float4 specD0 = gOceanDispMap.SampleLevel(gLinearWrap, wp.xz / 64.0, 0);
    float4 specD1 = gOceanDispMap.SampleLevel(gLinearWrap, wp.xz / 23.0 + float2(0.17, 0.31), 0);
    disp     += specD0.xyz * 0.55 + specD1.xyz * 0.25;
    jacobian += saturate(specD0.a * 0.5 + specD1.a * 0.35);

    float2 ripUv = (wp.xz - gOceanCloudCenter.xy) / 48.0 + 0.5;
    if (ripUv.x > 0.02 && ripUv.x < 0.98 && ripUv.y > 0.02 && ripUv.y < 0.98)
    {
        float ripH = gWaterRippleMap.SampleLevel(gLinearClamp, ripUv, 0).r;
        disp.y += ripH * 0.45;
    }

    wp.xyz += disp;
    float4 vp = mul(wp, gView);

    o.svPos     = mul(wp, gViewProj);
    o.worldPos  = wp.xyz;
    o.normal    = normalize(normAccum);
    o.uv        = input.texCoord;
    o.viewDepth = max(vp.z, 0.05);
    o.crestFoam = saturate(jacobian * 0.95);
    return o;
}

float SampleCapillaryHeight(float2 p, float t)
{
    float h0 = ValueNoise2D(p * 1.9 + float2( t * 0.55, -t * 0.34));
    float h1 = ValueNoise2D(p * 4.4 + float2(-t * 0.42,  t * 0.62));
    float h2 = ValueNoise2D(p * 9.5 + float2( t * 0.85,  t * 0.45));
    return h0 * 0.52 + h1 * 0.33 + h2 * 0.15;
}

float3 SamplePrefilteredSkyEnv(float3 R, float roughness)
{
    float2 uv = DirToEquirectUV(R);
    float spread = roughness * 0.05;
    float3 c0 = gEnvMap.SampleLevel(gLinearClamp, uv, 0).rgb;
    float3 c1 = gEnvMap.SampleLevel(gLinearClamp, uv + float2(spread, spread * 0.5), 0).rgb;
    float3 c2 = gEnvMap.SampleLevel(gLinearClamp, uv - float2(spread, spread * 0.5), 0).rgb;
    float3 envCol = (c0 * 2.0 + c1 + c2) * 0.25;

    // Blend with live physical sky-view LUT for accurate sunset/altitude reflections
    float3 skyLut = gSkyViewLut.SampleLevel(gLinearClamp, AtmoSkyViewDirToUV(normalize(R)), 0).rgb;
    float  hasLut = step(0.01, dot(skyLut, float3(0.33, 0.33, 0.33)));
    return lerp(envCol, lerp(envCol, skyLut, 0.72), hasLut);
}

float4 PSMain(PSInput input, bool isFrontFace : SV_IsFrontFace) : SV_Target
{
    float3 N = normalize(input.normal);
    if (!isFrontFace) N = -N;

    float t = gOceanScreenTime.z;
    float camDist = length(gCameraPosAndTime.xyz - input.worldPos);
    float rippleFade = saturate(1.0 - camDist / 130.0) * 0.75 + 0.25;

    // Dual-cascade animated capillary ripple central-difference normal perturbation
    const float eps = 0.08;
    float2 wxz = input.worldPos.xz;
    float4 specN0 = gOceanNormalMap.SampleLevel(gLinearWrap, wxz / 64.0, 0);
    float4 specN1 = gOceanNormalMap.SampleLevel(gLinearWrap, wxz / 23.0 + float2(0.17, 0.31), 0);
    float3 specN  = normalize(float3(specN0.x * 0.6 + specN1.x * 0.45, 1.0, specN0.z * 0.6 + specN1.z * 0.45));
    N = normalize(N + float3(specN.x, 0.0, specN.z) * 0.65);

    float2 ripUv = (wxz - gOceanCloudCenter.xy) / 48.0 + 0.5;
    if (ripUv.x > 0.02 && ripUv.x < 0.98 && ripUv.y > 0.02 && ripUv.y < 0.98)
    {
        float rOff = 1.0 / 256.0;
        float rC = gWaterRippleMap.SampleLevel(gLinearClamp, ripUv, 0).r;
        float rX = gWaterRippleMap.SampleLevel(gLinearClamp, ripUv + float2(rOff, 0.0), 0).r;
        float rZ = gWaterRippleMap.SampleLevel(gLinearClamp, ripUv + float2(0.0, rOff), 0).r;
        N = normalize(N + float3((rC - rX) * 6.0, 0.0, (rC - rZ) * 6.0));
    }

    float hC = SampleCapillaryHeight(wxz, t);
    float hX = SampleCapillaryHeight(wxz + float2(eps, 0.0), t);
    float hZ = SampleCapillaryHeight(wxz + float2(0.0, eps), t);
    N = normalize(N + float3((hC - hX) * 2.1 * rippleFade, 0.0, (hC - hZ) * 2.1 * rippleFade));

    float3 V = normalize(gCameraPosAndTime.xyz - input.worldPos);
    float NdotV = max(dot(N, V), 1e-4);

    float2 screenUv = input.svPos.xy * gOceanScreenTime.xy;
    float2 refrUv   = clamp(screenUv + N.xz * 0.022, float2(0.002, 0.002), float2(0.998, 0.998));
    float4 sceneRaw  = gOpaqueSceneCopy.SampleLevel(gLinearClamp, screenUv, 0);
    float4 sceneRefr = gOpaqueSceneCopy.SampleLevel(gLinearClamp, refrUv, 0);

    float sceneDepth = max(sceneRaw.a, input.viewDepth);
    float refrDepth  = (sceneRefr.a > input.viewDepth) ? sceneRefr.a : sceneDepth;
    float waterDepth = max(refrDepth - input.viewDepth, 0.0);

    float2 csUv = (input.worldPos.xz - gOceanCloudCenter.xy) * gOceanCloudCenter.z + 0.5;
    float cloudSh = 1.0;
    if (gOceanScreenTime.w > 0.01 && csUv.x > 0.01 && csUv.x < 0.99 && csUv.y > 0.01 && csUv.y < 0.99)
    {
        cloudSh = lerp(1.0, gCloudShadowMap.SampleLevel(gLinearClamp, csUv, 0), gOceanScreenTime.w);
    }

    float3 absorb = exp(-float3(0.46, 0.13, 0.075) * min(waterDepth, 24.0));
    float3 deepCol    = float3(0.012, 0.10, 0.19);
    float3 shallowCol = float3(0.045, 0.34, 0.40);

    float ca1 = ValueNoise2D(wxz * 1.1 + float2(t * 0.42, -t * 0.26));
    float ca2 = ValueNoise2D(wxz * 1.75 - float2(t * 0.31, t * 0.46));
    float caustic = pow(saturate(1.0 - abs(ca1 - ca2) * 3.8), 3.0) * exp(-waterDepth * 0.28);

    float3 refractedBed = sceneRefr.rgb * absorb + float3(0.16, 0.52, 0.58) * caustic * cloudSh;
    float3 bodyScatter  = lerp(shallowCol, deepCol, saturate(waterDepth * 0.14)) * (0.45 + 0.55 * cloudSh);
    float3 waterUnder   = lerp(refractedBed, bodyScatter, saturate(1.0 - min(absorb.g, absorb.b)));

    float3 sunDir = normalize(gSunDirAndIntensity.xyz);
    float3 sunCol = gSunColorAndShadowBias.rgb * max(gSunDirAndIntensity.w, 1.0) * cloudSh;
    float  sssWave = pow(saturate(dot(V, -sunDir + N * 0.55)), 3.0) * saturate(input.crestFoam * 0.7 + 0.25);
    waterUnder += float3(0.04, 0.42, 0.38) * sunCol * (sssWave * 0.28);

    float3 R = reflect(-V, N);
    if (R.y < 0.02) R.y = 0.02;
    float3 skyRefl = SamplePrefilteredSkyEnv(normalize(R), 0.025) * lerp(0.55, 1.0, cloudSh);

    // Blend live Hardware DXR water reflection when valid
    float4 rtRefl = gRtReflTex.SampleLevel(gLinearClamp, clamp(screenUv + N.xz * 0.015, float2(0.002, 0.002), float2(0.998, 0.998)), 0);
    skyRefl = lerp(skyRefl, rtRefl.rgb, saturate(rtRefl.a * 0.48));

    float  fresnel = 0.024 + 0.976 * pow(1.0 - NdotV, 4.8);
    float3 H = normalize(V + sunDir);
    float  D = DistributionGGX(saturate(dot(N, H)), 0.038);
    float3 sunSpec = sunCol * (min(D, 22.0) * 0.15);

    float3 color = lerp(waterUnder, skyRefl, saturate(fresnel * 0.94)) + sunSpec;

    // Acheron 21.0 — Dynamic Local-Light Wave Specular Glints & Foam Scatter
    float3 localWaterSpec = float3(0.0, 0.0, 0.0);
    float3 localWaterDiff = float3(0.0, 0.0, 0.0);
    uint localCnt = min(gLightMeta.x, 32u);
    for (uint li = 0u; li < localCnt; ++li)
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
        float  att  = (win * win) / (dSq + 0.55);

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

        float3 H_l   = normalize(V + L);
        float  NdotH = saturate(dot(N, H_l));
        float  NdotL = saturate(dot(N, L));
        float  D_sharp = min(DistributionGGX(NdotH, 0.055), 24.0);
        float  D_sheen = min(DistributionGGX(NdotH, 0.22),  10.0);
        localWaterSpec += lgt.colorAndIntensity.rgb *
            (lgt.colorAndIntensity.w * att * (D_sharp * 0.14 + D_sheen * 0.06) * (0.25 + 0.75 * fresnel) * NdotL);
        localWaterDiff += lgt.colorAndIntensity.rgb * (lgt.colorAndIntensity.w * att * (0.18 + 0.45 * NdotL));
    }
    color += localWaterSpec + localWaterDiff * 0.12;

    float foamNoise = Fbm2D(wxz * 0.72 + float2(t * 0.24, -t * 0.18));
    float shoreDist = smoothstep(0.95, 0.02, waterDepth);
    float shoreBands = 0.5 + 0.5 * sin(waterDepth * 14.0 - t * 3.8 + foamNoise * 3.5);
    float shoreFoam = shoreDist * smoothstep(0.28, 0.78, shoreBands * 0.55 + foamNoise * 0.65);
    float crestWhite = smoothstep(0.54, 0.88, input.crestFoam * 0.68 + foamNoise * 0.45) * 0.72;
    float foamMask = saturate((shoreFoam * 0.92 + crestWhite) * gOceanWaves.z);
    float3 foamCol = lerp(float3(0.68, 0.80, 0.86), float3(0.95, 0.98, 1.0), cloudSh) + min(localWaterDiff, 2.5) * 0.35;
    color = lerp(color, foamCol, foamMask);

    float edgeAlpha = smoothstep(0.0, 0.14, waterDepth);
    float outAlpha = saturate(lerp(edgeAlpha, 1.0, foamMask));

    // Distance physical atmosphere fog seamless with horizon Sky-View LUT
    float fogDensity = gGroundColorAndFogDens.w;
    if (fogDensity > 1e-5)
    {
        float fogDist = max(0.0, camDist - gSkyHorizonAndFogStart.w);
        float fogF = saturate(1.0 - exp(-fogDist * fogDensity * 0.62));
        float3 viewRay = normalize(input.worldPos - gCameraPosAndTime.xyz);
        float3 skyFog = gSkyViewLut.SampleLevel(gLinearClamp, AtmoSkyViewDirToUV(float3(viewRay.x, max(viewRay.y, -0.02), viewRay.z)), 0).rgb;
        float  useLut = step(0.01, dot(skyFog, float3(0.33, 0.33, 0.33)));
        float3 fallbackFog = lerp(gSkyHorizonAndFogStart.rgb, gSkyZenithAndAmbient.rgb, 0.22);
        color = lerp(color, lerp(fallbackFog, skyFog, useLut), fogF * 0.82);
    }

    // Unified 3D Froxel Volumetric Haze over coastal ocean & mountain lakes
    {
        float  fZ = FroxelSliceFromDepth(input.viewDepth, 0.25, 140.0);
        float4 fx = gFroxelFog.SampleLevel(gLinearClamp, float3(saturate(screenUv), fZ), 0);
        color = color * fx.a + fx.rgb * 0.78;
    }

    return float4(color, outAlpha);
}
