// Acheron Engine 16.0 — Material-Aware Toroidally-Scrolled DXR 1.1 DDGI Probe Volume (cs_6_5 / cs_6_0)
// Grid: 12x6x12 = 864 probes in a 36x24 octahedral tile atlas (8x8 irradiance w/ 1px gutter, 16x16 depth w/ 1px gutter).
// Evaluates per-instance GPU material albedo & emissive on RayQuery hits and preserves interior probe history while walking.

#define ACHERON_CUSTOM_B0
#include "Common.hlsli"

struct GpuRtMaterial
{
    float4 albedoAndRough;   // rgb: linear surface albedo, a: roughness
    float4 emissiveAndMetal; // rgb: emissive radiance, a: metallic
};

cbuffer DdgiCB : register(b0)
{
    float4 gDdgiOriginAndSpacingX;   // xyz: gridMinWorldPos, w: spacingXZ
    float4 gDdgiGridDimsAndSpacingY; // xyz: 12, 6, 12, w: spacingY
    float4 gDdgiSunDirAndInt;        // xyz: sunDir, w: sunIntensity
    float4 gDdgiSunColAndFrame;      // rgb: sunColor, w: frameIndex
    float4 gDdgiHysteresisAndAtlas;  // x: hysteresis, y: skyBounceStr, z: tileCols (36), w: rayCount (32)
    int4   gDdgiScrollOffset;        // xyz: toroidal integer offset, w: maxRtMaterialIdx
    int4   gDdgiScrollDelta;         // xyz: cell shift delta this frame, w: localLightCount
    float4 gDdgiRelocationParams;    // x: enable (0/1), y: maxOffsetFrac (0.42), z: minFrontFrac (0.28), w: historyValid (0/1)
};

RaytracingAccelerationStructure gSceneTLAS      : register(t0);
Texture2D<float4>               gSkyViewLut     : register(t1);
Texture2D<float4>               gPrevIrradiance : register(t2);
Texture2D<float2>               gPrevDepth      : register(t3);
Texture2D<float4>               gRayDataIn      : register(t4);
StructuredBuffer<GpuRtMaterial> gRtMaterials    : register(t5);
StructuredBuffer<GpuLight>      gLights         : register(t6);
StructuredBuffer<float4>        gProbeOffsetsIn : register(t7);

RWTexture2D<float4>             gOutRayData     : register(u0); // 864 x 32
RWTexture2D<float4>             gOutIrradiance  : register(u1); // 288 x 192 (36*8 x 24*8)
RWTexture2D<float2>             gOutDepth       : register(u2); // 576 x 384 (36*16 x 24*16)
RWStructuredBuffer<float4>      gProbeOffsetsOut: register(u3); // 864 probe relocation offsets + active weight

SamplerState                    gLinearClamp    : register(s0);

float3 SphericalFibonacci(uint i, uint n, float3x3 rotMat)
{
    static const float kPhi = 1.61803398875;
    float cosTheta = 1.0 - (2.0 * (float(i) + 0.5)) / float(n);
    float sinTheta = sqrt(saturate(1.0 - cosTheta * cosTheta));
    float phi = TWO_PI * frac(float(i) * (kPhi - 1.0));
    float3 d = float3(cos(phi) * sinTheta, cosTheta, sin(phi) * sinTheta);
    return normalize(mul(d, rotMat));
}

float3x3 BuildFrameRotation(float frameIdx)
{
    float a = frac(frameIdx * 0.61803398875) * TWO_PI;
    float b = frac(frameIdx * 0.38196601125) * TWO_PI;
    float ca = cos(a), sa = sin(a);
    float cb = cos(b), sb = sin(b);
    return float3x3(
        ca,        0.0, sa,
        sa * sb,   cb, -ca * sb,
       -sa * cb,   sb,  ca * cb
    );
}

float3 OctDecode(float2 u)
{
    float2 f = u * 2.0 - 1.0;
    float3 n = float3(f.x, 1.0 - abs(f.x) - abs(f.y), f.y);
    float  t = saturate(-n.y);
    n.x += (n.x >= 0.0) ? -t : t;
    n.z += (n.z >= 0.0) ? -t : t;
    return normalize(n);
}

float2 OctEncode(float3 n)
{
    n /= max(abs(n.x) + abs(n.y) + abs(n.z), 1e-5);
    if (n.y < 0.0)
    {
        float2 sgn = float2(n.x >= 0.0 ? 1.0 : -1.0, n.z >= 0.0 ? 1.0 : -1.0);
        n.xz = (1.0 - abs(n.zx)) * sgn;
    }
    return n.xz * 0.5 + 0.5;
}

int3 WrapDdgiCoord(int3 c, int3 dims)
{
    return ((c % dims) + dims) % dims;
}

int3 PhysicalProbeToLogical(uint probeIdx, int3 dims, int3 scroll)
{
    uint nx = (uint)dims.x;
    uint ny = (uint)dims.y;
    int3 phys = int3(probeIdx % nx, (probeIdx / nx) % ny, probeIdx / (nx * ny));
    return WrapDdgiCoord(phys - scroll, dims);
}

uint LogicalToPhysicalProbe(int3 logical, int3 dims, int3 scroll)
{
    int3 phys = WrapDdgiCoord(logical + scroll, dims);
    return (uint)((phys.z * dims.y + phys.y) * dims.x + phys.x);
}

bool IsFreshToroidalBoundary(int3 logical, int3 dims, int3 delta)
{
    bool fx = (delta.x > 0 && logical.x >= dims.x - delta.x) || (delta.x < 0 && logical.x < -delta.x);
    bool fy = (delta.y > 0 && logical.y >= dims.y - delta.y) || (delta.y < 0 && logical.y < -delta.y);
    bool fz = (delta.z > 0 && logical.z >= dims.z - delta.z) || (delta.z < 0 && logical.z < -delta.z);
    return fx || fy || fz;
}

float3 ProbeWorldPosFromIndex(uint probeIdx)
{
    int3 dims = int3(gDdgiGridDimsAndSpacingY.xyz + 0.5);
    int3 logical = PhysicalProbeToLogical(probeIdx, dims, gDdgiScrollOffset.xyz);
    float3 basePos = gDdgiOriginAndSpacingX.xyz + float3(
        float(logical.x) * gDdgiOriginAndSpacingX.w,
        float(logical.y) * gDdgiGridDimsAndSpacingY.w,
        float(logical.z) * gDdgiOriginAndSpacingX.w);
    if (gDdgiRelocationParams.x > 0.5 && gDdgiRelocationParams.w > 0.5)
    {
        basePos += gProbeOffsetsIn[probeIdx].xyz;
    }
    return basePos;
}

float3 SampleDdgiPrevIrradiance(float3 wp, float3 N)
{
    int3 dims = int3(gDdgiGridDimsAndSpacingY.xyz + 0.5);
    float3 spacing = float3(gDdgiOriginAndSpacingX.w, gDdgiGridDimsAndSpacingY.w, gDdgiOriginAndSpacingX.w);
    float3 rel = clamp((wp - gDdgiOriginAndSpacingX.xyz) / spacing, float3(0, 0, 0), float3(dims - 1));
    int3 baseP = clamp((int3)floor(rel), int3(0, 0, 0), dims - 1);
    uint probeIdx = LogicalToPhysicalProbe(baseP, dims, gDdgiScrollOffset.xyz);

    uint cols = (uint)(gDdgiHysteresisAndAtlas.z + 0.5);
    float2 octUv = OctEncode(N);
    float2 tileBase = float2(probeIdx % cols, probeIdx / cols) * 8.0 + 1.0 + octUv * 6.0;
    float2 atlasUv  = tileBase / float2(cols * 8.0, 24.0 * 8.0);
    return gPrevIrradiance.SampleLevel(gLinearClamp, atlasUv, 0).rgb;
}

[numthreads(32, 1, 1)]
void CSDdgiTrace(uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    uint probeIdx = gid.x;
    uint rayIdx   = gtid.x;
    float3 probePos = ProbeWorldPosFromIndex(probeIdx);

    float3x3 rotMat = BuildFrameRotation(gDdgiSunColAndFrame.w);
    float3 rayDir   = SphericalFibonacci(rayIdx, 32u, rotMat);

    RayDesc ray;
    ray.Origin    = probePos;
    ray.Direction = rayDir;
    ray.TMin      = 0.05;
    ray.TMax      = 90.0;

    RayQuery<RAY_FLAG_NONE> rq;
    rq.TraceRayInline(gSceneTLAS, RAY_FLAG_NONE, 0xFF, ray);
    rq.Proceed();

    if (rq.CommittedStatus() == COMMITTED_NOTHING)
    {
        float3 skyRad = gSkyViewLut.SampleLevel(gLinearClamp, AtmoSkyViewDirToUV(float3(rayDir.x, max(rayDir.y, -0.04), rayDir.z)), 0).rgb;
        skyRad = min(max(skyRad, 0.0), 6.0) * (0.26 * gDdgiHysteresisAndAtlas.y);
        gOutRayData[uint2(probeIdx, rayIdx)] = float4(min(skyRad, 2.2), 90.0);
        return;
    }

    float hitDist = rq.CommittedRayT();
    if (!rq.CommittedTriangleFrontFace())
    {
        // Negative hitDist signals inside-geometry backface to reject dark leaking probes
        gOutRayData[uint2(probeIdx, rayIdx)] = float4(0.0, 0.0, 0.0, -hitDist * 0.25);
        return;
    }

    float3 hitPos = probePos + rayDir * hitDist;
    float3 sunDir = normalize(gDdgiSunDirAndInt.xyz);

    RayDesc shRay;
    shRay.Origin    = hitPos - rayDir * 0.06;
    shRay.Direction = sunDir;
    shRay.TMin      = 0.04;
    shRay.TMax      = 80.0;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_CULL_NON_OPAQUE> shQ;
    shQ.TraceRayInline(gSceneTLAS, RAY_FLAG_NONE, 0xFF, shRay);
    shQ.Proceed();
    float sunVis = (shQ.CommittedStatus() == COMMITTED_NOTHING) ? 1.0 : 0.0;

    uint maxMatIdx = (uint)max(gDdgiScrollOffset.w, 0);
    uint instId = min(rq.CommittedInstanceID(), maxMatIdx);
    GpuRtMaterial mat = gRtMaterials[instId];
    float3 surfAlbedo   = clamp(mat.albedoAndRough.rgb, 0.04, 0.92);
    float3 surfEmissive = min(max(mat.emissiveAndMetal.rgb, 0.0), 2.4);

    float3 directSun   = gDdgiSunColAndFrame.rgb * (gDdgiSunDirAndInt.w * 0.22 * sunVis);
    float3 localDirect = float3(0.0, 0.0, 0.0);
    uint lCnt = min((uint)max(gDdgiScrollDelta.w, 0), 32u);
    for (uint li = 0u; li < lCnt; ++li)
    {
        GpuLight lgt = gLights[li];
        uint lType = (uint)(lgt.positionAndType.w + 0.5);
        if (lType == LIGHT_DIRECTIONAL) continue;

        float3 toL = lgt.positionAndType.xyz - hitPos;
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

        float hemiW = saturate(dot(-rayDir, L) * 0.55 + 0.45);
        localDirect += lgt.colorAndIntensity.rgb * (lgt.colorAndIntensity.w * att * hemiW * 0.24);
    }

    float3 multiBounce = SampleDdgiPrevIrradiance(hitPos, -rayDir) * 0.42;
    float3 radiance    = surfEmissive * 0.55 + surfAlbedo * (directSun + min(localDirect, 4.0) + multiBounce);

    gOutRayData[uint2(probeIdx, rayIdx)] = float4(min(radiance, 2.8), hitDist);
}

groupshared float4 s_irrTile[8][8];

[numthreads(8, 8, 1)]
void CSDdgiUpdateIrradiance(uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    uint cols = (uint)(gDdgiHysteresisAndAtlas.z + 0.5);
    uint probeIdx = gid.y * cols + gid.x;
    uint2 outPx = gid.xy * 8u + gtid.xy;

    int3 dims = int3(gDdgiGridDimsAndSpacingY.xyz + 0.5);
    int3 logical = PhysicalProbeToLogical(probeIdx, dims, gDdgiScrollOffset.xyz);
    bool freshCell = IsFreshToroidalBoundary(logical, dims, gDdgiScrollDelta.xyz);

    if (gtid.x >= 1u && gtid.x <= 6u && gtid.y >= 1u && gtid.y <= 6u)
    {
        float2 octUv = (float2(gtid.xy - 1u) + 0.5) / 6.0;
        float3 texelDir = OctDecode(octUv);
        float3x3 rotMat = BuildFrameRotation(gDdgiSunColAndFrame.w);

        float3 radSum = float3(0.0, 0.0, 0.0);
        float  wSum   = 0.0;
        float  backfaces = 0.0;

        [unroll]
        for (uint r = 0u; r < 32u; ++r)
        {
            float4 raySample = gRayDataIn[uint2(probeIdx, r)];
            if (raySample.a < 0.0)
            {
                backfaces += 1.0;
                continue;
            }
            float3 rayDir = SphericalFibonacci(r, 32u, rotMat);
            float  w = max(dot(texelDir, rayDir), 0.0);
            radSum += raySample.rgb * w;
            wSum   += w;
        }

        float3 newIrr = (wSum > 1e-4) ? (radSum / wSum) : float3(0.0, 0.0, 0.0);
        float3 prevIrr = gPrevIrradiance[outPx].rgb;
        float hyst = freshCell ? 0.0 : ((backfaces > 10.0) ? 0.98 : gDdgiHysteresisAndAtlas.x);
        float3 blended = lerp(newIrr, prevIrr, hyst);
        s_irrTile[gtid.y][gtid.x] = float4(blended, (backfaces > 10.0) ? 0.0 : 1.0);
    }
    else
    {
        s_irrTile[gtid.y][gtid.x] = float4(0.0, 0.0, 0.0, 1.0);
    }
    GroupMemoryBarrierWithGroupSync();

    // Octahedral 1px border gutter wrap so bilinear sampling across probe faces is seamless!
    uint sx = gtid.x;
    uint sy = gtid.y;
    if (sx == 0u && sy == 0u)      s_irrTile[0][0] = s_irrTile[6][6];
    else if (sx == 7u && sy == 0u) s_irrTile[0][7] = s_irrTile[6][1];
    else if (sx == 0u && sy == 7u) s_irrTile[7][0] = s_irrTile[1][6];
    else if (sx == 7u && sy == 7u) s_irrTile[7][7] = s_irrTile[1][1];
    else if (sy == 0u)             s_irrTile[0][sx] = s_irrTile[1][7u - sx];
    else if (sy == 7u)             s_irrTile[7][sx] = s_irrTile[6][7u - sx];
    else if (sx == 0u)             s_irrTile[sy][0] = s_irrTile[7u - sy][1];
    else if (sx == 7u)             s_irrTile[sy][7] = s_irrTile[7u - sy][6];

    GroupMemoryBarrierWithGroupSync();
    gOutIrradiance[outPx] = s_irrTile[sy][sx];
}

groupshared float2 s_depthTile[16][16];

[numthreads(16, 16, 1)]
void CSDdgiUpdateDepth(uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    uint cols = (uint)(gDdgiHysteresisAndAtlas.z + 0.5);
    uint probeIdx = gid.y * cols + gid.x;
    uint2 outPx = gid.xy * 16u + gtid.xy;

    int3 dims = int3(gDdgiGridDimsAndSpacingY.xyz + 0.5);
    int3 logical = PhysicalProbeToLogical(probeIdx, dims, gDdgiScrollOffset.xyz);
    bool freshCell = IsFreshToroidalBoundary(logical, dims, gDdgiScrollDelta.xyz);

    if (gtid.x >= 1u && gtid.x <= 14u && gtid.y >= 1u && gtid.y <= 14u)
    {
        float2 octUv = (float2(gtid.xy - 1u) + 0.5) / 14.0;
        float3 texelDir = OctDecode(octUv);
        float3x3 rotMat = BuildFrameRotation(gDdgiSunColAndFrame.w);

        float2 depthSum = float2(0.0, 0.0);
        float  wSum     = 0.0;

        [unroll]
        for (uint r = 0u; r < 32u; ++r)
        {
            float  dist   = min(abs(gRayDataIn[uint2(probeIdx, r)].a), 32.0);
            float3 rayDir = SphericalFibonacci(r, 32u, rotMat);
            float  w      = pow(max(dot(texelDir, rayDir), 0.0), 24.0);
            depthSum += float2(dist, dist * dist) * w;
            wSum     += w;
        }

        float2 newD  = (wSum > 1e-4) ? (depthSum / wSum) : float2(16.0, 256.0);
        float2 prevD = gPrevDepth[outPx];
        float  hyst  = freshCell ? 0.0 : gDdgiHysteresisAndAtlas.x;
        s_depthTile[gtid.y][gtid.x] = lerp(newD, prevD, hyst);
    }
    else
    {
        s_depthTile[gtid.y][gtid.x] = float2(16.0, 256.0);
    }
    GroupMemoryBarrierWithGroupSync();

    uint sx = gtid.x;
    uint sy = gtid.y;
    if (sx == 0u && sy == 0u)       s_depthTile[0][0]   = s_depthTile[14][14];
    else if (sx == 15u && sy == 0u) s_depthTile[0][15]  = s_depthTile[14][1];
    else if (sx == 0u && sy == 15u) s_depthTile[15][0]  = s_depthTile[1][14];
    else if (sx == 15u && sy == 15u)s_depthTile[15][15] = s_depthTile[1][1];
    else if (sy == 0u)              s_depthTile[0][sx]  = s_depthTile[1][15u - sx];
    else if (sy == 15u)             s_depthTile[15][sx] = s_depthTile[14][15u - sx];
    else if (sx == 0u)              s_depthTile[sy][0]  = s_depthTile[15u - sy][1];
    else if (sx == 15u)             s_depthTile[sy][15] = s_depthTile[15u - sy][14];

    GroupMemoryBarrierWithGroupSync();
    gOutDepth[outPx] = s_depthTile[sy][sx];
}

// Acheron 21.0 — Automatic DDGI Probe Relocation out of walls & backfaces
[numthreads(64, 1, 1)]
void CSDdgiRelocate(uint3 dtid : SV_DispatchThreadID)
{
    uint probeIdx = dtid.x;
    if (probeIdx >= 864u) return;

    int3 dims = int3(gDdgiGridDimsAndSpacingY.xyz + 0.5);
    int3 logical = PhysicalProbeToLogical(probeIdx, dims, gDdgiScrollOffset.xyz);
    bool freshCell = IsFreshToroidalBoundary(logical, dims, gDdgiScrollDelta.xyz);
    if (gDdgiRelocationParams.w < 0.5 || gDdgiRelocationParams.x < 0.5 || freshCell)
    {
        gProbeOffsetsOut[probeIdx] = float4(0.0, 0.0, 0.0, 1.0);
        return;
    }

    float3x3 rotMat = BuildFrameRotation(gDdgiSunColAndFrame.w);
    uint   backfaceCount = 0u;
    float  minBackDist   = 1e6;
    float3 minBackDir    = float3(0.0, 1.0, 0.0);
    float  minFrontDist  = 1e6;
    float3 minFrontDir   = float3(0.0, 1.0, 0.0);
    float  maxFrontDist  = 0.0;
    float3 maxFrontDir   = float3(0.0, 1.0, 0.0);

    [unroll]
    for (uint r = 0u; r < 32u; ++r)
    {
        float4 raySample = gRayDataIn[uint2(probeIdx, r)];
        float3 rayDir    = SphericalFibonacci(r, 32u, rotMat);
        if (raySample.a < 0.0)
        {
            ++backfaceCount;
            float backD = -raySample.a * 4.0;
            if (backD < minBackDist)
            {
                minBackDist = backD;
                minBackDir  = rayDir;
            }
        }
        else
        {
            float frontD = raySample.a;
            if (frontD < minFrontDist)
            {
                minFrontDist = frontD;
                minFrontDir  = rayDir;
            }
            if (frontD > maxFrontDist)
            {
                maxFrontDist = frontD;
                maxFrontDir  = rayDir;
            }
        }
    }

    float3 curOff         = gProbeOffsetsOut[probeIdx].xyz;
    float3 spacing        = float3(gDdgiOriginAndSpacingX.w, gDdgiGridDimsAndSpacingY.w, gDdgiOriginAndSpacingX.w);
    float  minSpacing     = min(spacing.x, spacing.y);
    float  minFrontThresh = max(gDdgiRelocationParams.z, 0.15) * minSpacing;

    float3 delta = float3(0.0, 0.0, 0.0);
    if (backfaceCount > 8u)
    {
        delta = minBackDir * (min(minBackDist, minSpacing * 0.5) + 0.22);
    }
    else if (minFrontDist < minFrontThresh)
    {
        float3 pushDir = -minFrontDir + maxFrontDir * 0.35;
        float  lenSq   = dot(pushDir, pushDir);
        delta = ((lenSq > 1e-6) ? (pushDir * rsqrt(lenSq)) : float3(0.0, 1.0, 0.0)) *
                ((minFrontThresh - minFrontDist) * 0.35);
    }
    else if (minFrontDist > minFrontThresh * 1.6)
    {
        delta = -curOff * 0.04;
    }

    float3 maxOff = spacing * gDdgiRelocationParams.y;
    float3 newOff = clamp(curOff + delta * 0.35, -maxOff, maxOff);
    float  active = (backfaceCount > 18u) ? 0.0 : 1.0;
    gProbeOffsetsOut[probeIdx] = float4(newOff, active);
}
