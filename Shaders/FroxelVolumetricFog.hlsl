// Acheron Engine 14.0 — 3D Frustum-Aligned Froxel Volumetric Fog (cs_6_0)
// Injects temporally stabilized sun + CSM + Cloud-Shadow god-rays and up to 1,024 local lights
// into a 160x90x64 Texture3D froxel grid, then front-to-back accumulates Beer-Lambert transmittance.

#define ACHERON_CUSTOM_B0
#include "Common.hlsli"

cbuffer FroxelCB : register(b0)
{
    row_major float4x4 gFroxelInvViewProj;
    row_major float4x4 gFroxelPrevViewProj;
    row_major float4x4 gFroxelCascadeVP[4];
    float4 gFroxelCascadeSplits;
    float4 gFroxelCamPosAndTime;    // xyz: camPos, w: elapsedTime
    float4 gFroxelCamForwardAndHist; // xyz: camForward, w: historyValid (0/1)
    float4 gFroxelSunDirAndInt;     // xyz: sunDir, w: sunIntensity
    float4 gFroxelSunColAndAniso;   // rgb: sunColor, w: anisotropy
    float4 gFroxelFogParams;        // x: density, y: heightFalloff, z: nearZ, w: farZ
    float4 gFroxelSkyAndLights;     // rgb: ambientMistCol, w: lightCount
    float4 gFroxelCloudAndFrame;    // xy: camXZ, z: invCloudSpan, w: cloudShadowStr
    float4 gFroxelGridDims;         // xyz: 160, 90, 64, w: frameIndex
    float4 gFroxelLocalShadowParams; // x: localShadowStr, y: localTileCount, zw: unused
};

struct FroxelLocalShadowTile
{
    row_major float4x4 viewProj;
    float4 uvBounds;
};

Texture2D<float>                       gShadowMap        : register(t0);
Texture2D<float>                       gCloudShadowMap   : register(t1);
StructuredBuffer<GpuLight>             gLights           : register(t2);
Texture3D<float4>                      gPrevFroxelRaw    : register(t3);
Texture3D<float4>                      gCurFroxelRaw     : register(t4);
Texture2D<float>                       gLocalShadowAtlas : register(t5);
StructuredBuffer<FroxelLocalShadowTile> gLocalShadowTiles : register(t6);
RWTexture3D<float4>                    gOutFroxel        : register(u0);

SamplerState               gLinear         : register(s0);
SamplerComparisonState     gShadowCmp      : register(s1);

static const float2 kFroxelCascadeOff[4] = {
    float2(0.0, 0.0), float2(0.5, 0.0), float2(0.0, 0.5), float2(0.5, 0.5)
};

float SampleFroxelCsm(float3 wp, float viewDist)
{
    uint cIdx = 3u;
    if (viewDist < gFroxelCascadeSplits.x)      cIdx = 0u;
    else if (viewDist < gFroxelCascadeSplits.y) cIdx = 1u;
    else if (viewDist < gFroxelCascadeSplits.z) cIdx = 2u;

    float4 sc  = mul(float4(wp, 1.0), gFroxelCascadeVP[cIdx]);
    float3 ndc = sc.xyz / max(sc.w, 1e-5);
    float2 luv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    if (luv.x <= 0.004 || luv.x >= 0.996 || luv.y <= 0.004 || luv.y >= 0.996 || ndc.z <= 0.0 || ndc.z >= 1.0)
        return 1.0;

    float2 atlasUv = kFroxelCascadeOff[cIdx] + luv * 0.5;
    return gShadowMap.SampleCmpLevelZero(gShadowCmp, atlasUv, ndc.z - 0.0025);
}

uint SelectFroxelCubeFace(float3 lightToWorld)
{
    float3 a = abs(lightToWorld);
    if (a.x >= a.y && a.x >= a.z) return (lightToWorld.x >= 0.0) ? 0u : 1u;
    if (a.y >= a.x && a.y >= a.z) return (lightToWorld.y >= 0.0) ? 2u : 3u;
    return (lightToWorld.z >= 0.0) ? 4u : 5u;
}

float SampleFroxelLocalShadow(uint tileIdx, float3 wp)
{
    uint maxTiles = (uint)(gFroxelLocalShadowParams.y + 0.5);
    if (tileIdx >= maxTiles) return 1.0;

    FroxelLocalShadowTile tile = gLocalShadowTiles[tileIdx];
    float4 lp = mul(float4(wp, 1.0), tile.viewProj);
    if (lp.w <= 0.001) return 1.0;

    float3 proj = lp.xyz / lp.w;
    float2 uv = float2(proj.x * 0.5 + 0.5, 0.5 - proj.y * 0.5);
    if (uv.x < 0.005 || uv.x > 0.995 || uv.y < 0.005 || uv.y > 0.995 || proj.z <= 0.0 || proj.z >= 1.0)
        return 1.0;

    float2 atlasUv = clamp(tile.uvBounds.xy + uv * tile.uvBounds.zw,
                           tile.uvBounds.xy + float2(0.0005, 0.0008),
                           tile.uvBounds.xy + tile.uvBounds.zw - float2(0.0005, 0.0008));
    return gLocalShadowAtlas.SampleCmpLevelZero(gShadowCmp, atlasUv, proj.z - 0.00045);
}

[numthreads(8, 8, 4)]
void CSFroxelInject(uint3 dtid : SV_DispatchThreadID)
{
    uint3 dim = uint3(gFroxelGridDims.xyz + 0.5);
    if (dtid.x >= dim.x || dtid.y >= dim.y || dtid.z >= dim.z) return;

    float2 uv  = (float2(dtid.xy) + 0.5) / float2(dim.xy);
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float4 nearW = mul(float4(ndc, 0.0, 1.0), gFroxelInvViewProj);
    float4 farW  = mul(float4(ndc, 0.98, 1.0), gFroxelInvViewProj);
    float3 pNear = nearW.xyz / max(abs(nearW.w), 1e-5);
    float3 pFar  = farW.xyz  / max(abs(farW.w),  1e-5);
    float3 rayDir = normalize(pFar - pNear);

    float nearZ = max(gFroxelFogParams.z, 0.05);
    float farZ  = max(gFroxelFogParams.w, 10.0);
    float jitter = Hash21(float2(dtid.xy) + float2(dtid.z * 11.3, gFroxelGridDims.w * 7.7));
    float sliceT = (float(dtid.z) + 0.25 + 0.5 * jitter) / float(dim.z);
    float viewZ  = FroxelDepthFromSlice(sliceT, nearZ, farZ);

    float cosForward = max(dot(rayDir, normalize(gFroxelCamForwardAndHist.xyz)), 0.15);
    float3 wp = gFroxelCamPosAndTime.xyz + rayDir * (viewZ / cosForward);

    // Height-attenuated 3D valley mist & atmospheric extinction
    float t = gFroxelCamPosAndTime.w;
    float baseDensity = max(gFroxelFogParams.x, 0.0) * 1.45;
    float heightAtten = exp(-max(wp.y + 3.0, 0.0) * max(gFroxelFogParams.y, 0.005));
    float mistNoise   = 0.65 + 0.70 * ValueNoise3D(wp * 0.052 + float3(t * 0.11, -t * 0.03, t * 0.07));
    float extinction  = max(baseDensity * heightAtten * mistNoise, 1e-5);

    // Sun directional scattering (CSM shadows + Live Cloud Shadow God-Rays!)
    float3 sunDir = normalize(gFroxelSunDirAndInt.xyz);
    float  sunCos = dot(rayDir, sunDir);
    float  phase  = lerp(0.25 * INV_PI, HenyeyGreenstein(sunCos, clamp(gFroxelSunColAndAniso.w, 0.05, 0.88)), 0.80);

    float csmVis = SampleFroxelCsm(wp, viewZ);
    float cloudVis = 1.0;
    if (gFroxelCloudAndFrame.w > 0.01)
    {
        float2 csUv = (wp.xz - gFroxelCloudAndFrame.xy) * gFroxelCloudAndFrame.z + 0.5;
        if (csUv.x > 0.01 && csUv.x < 0.99 && csUv.y > 0.01 && csUv.y < 0.99)
        {
            cloudVis = lerp(1.0, gCloudShadowMap.SampleLevel(gLinear, csUv, 0), gFroxelCloudAndFrame.w);
        }
    }

    float3 sunScatter = gFroxelSunColAndAniso.rgb * (gFroxelSunDirAndInt.w * phase * csmVis * cloudVis * 0.42);
    float3 ambScatter = gFroxelSkyAndLights.rgb * 0.14;
    float3 scatter = (sunScatter + ambScatter) * extinction;

    // Local Point/Spot Lights (torches, braziers, shrine beacons, volumetric flashlights!)
    uint lightCount = min((uint)(gFroxelSkyAndLights.w + 0.5), 48u);
    for (uint li = 0u; li < lightCount; ++li)
    {
        GpuLight lgt = gLights[li];
        uint lType = (uint)(lgt.positionAndType.w + 0.5);
        if (lType == LIGHT_DIRECTIONAL) continue;

        float3 toL = lgt.positionAndType.xyz - wp;
        float dSq  = dot(toL, toL);
        float rng  = max(lgt.directionAndRange.w, 0.05);
        if (dSq >= rng * rng) continue;

        float dist = sqrt(max(dSq, 1e-4));
        float3 L   = toL / dist;
        float r    = dist / rng;
        float win  = saturate(1.0 - r * r * r * r);
        float att  = (win * win) / (dSq + 0.75);

        float localVis = 1.0;
        if (lType == LIGHT_SPOT)
        {
            float cosAng = dot(-L, normalize(lgt.directionAndRange.xyz));
            float cone = saturate((cosAng - lgt.spotParams.y) / max(lgt.spotParams.x - lgt.spotParams.y, 1e-4));
            att *= cone * cone;
            if (gFroxelLocalShadowParams.x > 0.01 && lgt.spotParams.z >= 0.0 && att > 0.002)
            {
                uint tileIdx = (uint)(lgt.spotParams.z + 0.5);
                localVis = lerp(1.0, SampleFroxelLocalShadow(tileIdx, wp), gFroxelLocalShadowParams.x);
            }
        }
        else if (lType == LIGHT_POINT)
        {
            if (gFroxelLocalShadowParams.x > 0.01 && lgt.spotParams.z >= 0.0 && att > 0.002)
            {
                uint baseTile = (uint)(lgt.spotParams.z + 0.5);
                uint faceIdx  = SelectFroxelCubeFace(-toL);
                localVis = lerp(1.0, SampleFroxelLocalShadow(baseTile + faceIdx, wp), gFroxelLocalShadowParams.x);
            }
        }
        else if (lType == LIGHT_AREA_RECT || lType == LIGHT_AREA_DISK)
        {
            float facing = dot(-L, normalize(lgt.directionAndRange.xyz));
            att *= (lgt.spotParams.w > 0.5) ? abs(facing) : saturate(facing);
        }

        float nightW     = saturate(gFroxelLocalShadowParams.z);
        float localAniso = (lType == LIGHT_SPOT) ? 0.45 : lerp(0.20, 0.34, nightW);
        float localGain  = (lType == LIGHT_SPOT) ? lerp(0.28, 0.46, nightW) : lerp(0.14, 0.28, nightW);
        float effExt     = max(extinction, 0.0026 * nightW);
        float lPhase     = HenyeyGreenstein(dot(rayDir, L), localAniso);
        scatter += lgt.colorAndIntensity.rgb * (lgt.colorAndIntensity.w * att * localVis * lPhase * effExt * localGain);
    }

    float4 current = float4(max(scatter, 0.0), extinction);

    // Temporal Froxel Reprojection & Exponential Moving Average
    if (gFroxelCamForwardAndHist.w > 0.5)
    {
        float3 unjCenter = gFroxelCamPosAndTime.xyz + rayDir * (FroxelDepthFromSlice((float(dtid.z) + 0.5) / float(dim.z), nearZ, farZ) / cosForward);
        float4 prevClip = mul(float4(unjCenter, 1.0), gFroxelPrevViewProj);
        if (prevClip.w > nearZ * 0.5)
        {
            float2 pNdc = prevClip.xy / prevClip.w;
            float2 pUv  = float2(pNdc.x * 0.5 + 0.5, 0.5 - pNdc.y * 0.5);
            float  pZ   = FroxelSliceFromDepth(prevClip.w, nearZ, farZ);
            if (pUv.x >= 0.0 && pUv.x <= 1.0 && pUv.y >= 0.0 && pUv.y <= 1.0 && pZ >= 0.0 && pZ <= 1.0)
            {
                float4 prevVal = gPrevFroxelRaw.SampleLevel(gLinear, float3(pUv, pZ), 0);
                current = lerp(prevVal, current, 0.14);
            }
        }
    }

    gOutFroxel[dtid] = current;
}

[numthreads(8, 8, 1)]
void CSFroxelAccumulate(uint3 dtid : SV_DispatchThreadID)
{
    uint3 dim = uint3(gFroxelGridDims.xyz + 0.5);
    if (dtid.x >= dim.x || dtid.y >= dim.y) return;

    float nearZ = max(gFroxelFogParams.z, 0.05);
    float farZ  = max(gFroxelFogParams.w, 10.0);

    float3 accumScatter = float3(0.0, 0.0, 0.0);
    float  accumTrans   = 1.0;

    float prevDepth = nearZ;
    for (uint z = 0u; z < dim.z; ++z)
    {
        float nextDepth = FroxelDepthFromSlice(float(z + 1u) / float(dim.z), nearZ, farZ);
        float stepLen   = max(nextDepth - prevDepth, 0.01);
        prevDepth = nextDepth;

        float4 sampleVal = gCurFroxelRaw[uint3(dtid.xy, z)];
        float3 rad = sampleVal.rgb;
        float  ext = max(sampleVal.a, 1e-5);

        float  sliceTrans   = exp(-ext * stepLen);
        float3 sliceScatter = (rad / ext) * (1.0 - sliceTrans);

        accumScatter += accumTrans * sliceScatter;
        accumTrans   *= sliceTrans;

        gOutFroxel[uint3(dtid.xy, z)] = float4(accumScatter, saturate(accumTrans));
    }
}
