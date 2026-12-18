// Acheron Engine 26.0 — Multi-Mip Streaming Virtual Texture GPU Tile Baker & Feedback Clear (cs_6_0)
// Evaluates heightfield terrain biome splats into 128x128 physical atlas pages with a 4-texel
// gutter (120x120 active inner texels) and clears the 5,440-slot VT feedback buffer.

#define ACHERON_CUSTOM_B0
#include "Common.hlsli"

struct VtBakeJob
{
    uint tileX;
    uint tileY;
    uint mip;
    uint physPage;
};

cbuffer VtBakeCB : register(b0)
{
    float4 gVtTerrainBounds; // xy: minXZ, z: invWidth, w: invDepth
    float4 gVtTerrainSize;   // x: worldWidth, y: worldDepth, z: snowCoverage, w: waterLevel
    uint4  gVtBakeMeta;      // x: jobCount, y: feedbackSlots (5440), z: matFlags, w: atlasPagesPerAxis (16)
};

StructuredBuffer<VtBakeJob> gBakeJobs         : register(t0);
Texture2D<float>            gTerrainHeightMap : register(t1);
Texture2D<float4>           gTerrainSplatMap  : register(t2);
RWTexture2D<float4>         gVtAtlasOut       : register(u0);
RWByteAddressBuffer       gVtFeedbackBuf    : register(u1);
SamplerState                gLinearClamp      : register(s0);

void EvaluateCobblestoneVt(float2 xz, out float3 col, out float rough)
{
    float2 p    = xz * 0.62;
    float  row  = floor(p.y);
    float2 st   = float2(p.x + frac(row * 0.5), p.y);
    float2 cell = floor(st);
    float2 f    = frac(st);

    float  warp = (ValueNoise2D(xz * 1.45) - 0.5) * 0.085;
    float2 fc   = saturate(f + warp);

    float edgeX = min(fc.x, 1.0 - fc.x);
    float edgeY = min(fc.y, 1.0 - fc.y);
    float joint = min(edgeX, edgeY);

    float stoneMask = smoothstep(0.045, 0.115, joint);
    float bevel     = smoothstep(0.045, 0.175, joint);
    float stoneRand = Hash21(cell + float2(13.7, 29.1));
    float micro     = Fbm2D(xz * 2.4);

    float3 stoneBase = lerp(float3(0.36, 0.34, 0.31), float3(0.55, 0.51, 0.44), stoneRand);
    stoneBase *= (0.84 + micro * 0.32) * (0.86 + bevel * 0.14);

    float  mossPatch = smoothstep(0.42, 0.72, Fbm2D(xz * 0.45));
    float3 mortarCol = lerp(float3(0.16, 0.14, 0.11), float3(0.14, 0.25, 0.10), mossPatch);

    col   = lerp(mortarCol, stoneBase, stoneMask);
    rough = lerp(0.94, 0.56 + micro * 0.22, stoneMask);
}

[numthreads(64, 1, 1)]
void CSVtFeedbackClear(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x < gVtBakeMeta.y)
    {
        gVtFeedbackBuf.Store(tid.x * 4u, 0u);
    }
}

[numthreads(8, 8, 1)]
void CSVtTileBake(uint3 tid : SV_DispatchThreadID)
{
    if (tid.z >= gVtBakeMeta.x || tid.x >= 128u || tid.y >= 128u) return;

    const VtBakeJob job = gBakeJobs[tid.z];
    const uint tilesPerAxis = 64u >> min(job.mip, 3u);
    const float2 innerUv = (float2((float)tid.x, (float)tid.y) - 3.5) / 120.0;
    const float2 worldUv = (float2((float)job.tileX, (float)job.tileY) + innerUv) / (float)tilesPerAxis;
    const float2 clampedUv = saturate(worldUv);
    const float2 worldXZ = gVtTerrainBounds.xy + worldUv * gVtTerrainSize.xy;

    const float  h     = gTerrainHeightMap.SampleLevel(gLinearClamp, clampedUv, 0);
    const float4 rawSp = gTerrainSplatMap.SampleLevel(gLinearClamp, clampedUv, 0);

    const float epsUv = 1.0 / 512.0;
    const float stepX = max(gVtTerrainSize.x / 512.0, 0.25);
    const float stepZ = max(gVtTerrainSize.y / 512.0, 0.25);
    const float hL    = gTerrainHeightMap.SampleLevel(gLinearClamp, saturate(clampedUv - float2(epsUv, 0.0)), 0);
    const float hR    = gTerrainHeightMap.SampleLevel(gLinearClamp, saturate(clampedUv + float2(epsUv, 0.0)), 0);
    const float hD    = gTerrainHeightMap.SampleLevel(gLinearClamp, saturate(clampedUv - float2(0.0, epsUv)), 0);
    const float hU    = gTerrainHeightMap.SampleLevel(gLinearClamp, saturate(clampedUv + float2(0.0, epsUv)), 0);
    const float3 N    = normalize(float3((hL - hR) / (2.0 * stepX), 1.0, (hD - hU) / (2.0 * stepZ)));

    const float3 wp    = float3(worldXZ.x, h, worldXZ.y);
    const float  slope = 1.0 - saturate(N.y);

    float4 splat = max(rawSp, 0.0001);
    splat.b += smoothstep(0.20, 0.46, slope) * 2.5;
    splat.a += smoothstep(9.2, 14.2, wp.y) * saturate(1.0 - slope * 1.45) * 1.65;
    splat.a += gVtTerrainSize.z * saturate(1.0 - slope * 1.35) * 2.4;
    splat /= max(splat.r + splat.g + splat.b + splat.a, 1e-4);

    const float nMicro = Fbm2D(wp.xz * 0.52);
    const float nBlade = ValueNoise2D(wp.xz * 3.8);
    const float nMacro = Fbm2D(wp.xz * 0.062);

    const float  strata = 0.5 + 0.5 * sin(wp.y * 2.4 + Fbm2D(wp.xz * 0.25) * 4.5);
    const float  triX   = Fbm2D(float2(wp.z * 0.34, wp.y * 0.52));
    const float  triZ   = Fbm2D(float2(wp.x * 0.34, wp.y * 0.52));
    float3 triW = abs(N);
    triW = triW / max(triW.x + triW.y + triW.z, 1e-4);
    const float rockPattern = (triX * triW.x + nMicro * triW.y + triZ * triW.z) * 0.72 + strata * 0.28;

    float3 grassDeep = float3(0.11, 0.26, 0.08);
    float3 grassLush = float3(0.26, 0.44, 0.14);
    float3 grassWarm = float3(0.32, 0.40, 0.14);
    float3 grassCol  = lerp(grassDeep, grassLush, saturate(nMacro * 0.65 + nMicro * 0.45));
    grassCol = lerp(grassCol, grassWarm, smoothstep(0.62, 0.88, nMacro) * 0.45) * (0.85 + nBlade * 0.26);

    float3 cobbleCol;
    float  cobbleRough;
    EvaluateCobblestoneVt(wp.xz, cobbleCol, cobbleRough);

    float3 cliffCol    = lerp(float3(0.19, 0.20, 0.23), float3(0.50, 0.47, 0.42), rockPattern);
    const float mossCrevice = smoothstep(0.32, 0.72, N.y) * smoothstep(0.42, 0.74, nMacro) * splat.b;
    cliffCol = lerp(cliffCol, float3(0.15, 0.29, 0.09), mossCrevice * 0.55);

    if ((gVtBakeMeta.z & MAT_FLAG_SHADING_TOON) != 0u)
    {
        float3 stGrassDark = float3(0.14, 0.36, 0.08);
        float3 stGrassSun  = float3(0.32, 0.62, 0.14);
        float3 stGrassGold = float3(0.46, 0.66, 0.16);
        grassCol = lerp(stGrassDark, stGrassSun, saturate(nMacro * 0.60 + nMicro * 0.45));
        grassCol = lerp(grassCol, stGrassGold, smoothstep(0.58, 0.85, nMacro) * 0.48) * (0.90 + nBlade * 0.18);
        cliffCol = lerp(float3(0.36, 0.25, 0.14), float3(0.76, 0.62, 0.38), rockPattern);
    }

    const float3 snowCol  = lerp(float3(0.78, 0.87, 0.96), float3(0.99, 0.99, 1.00), nMicro);
    const float  shoreWet = 1.0 - smoothstep(gVtTerrainSize.w - 0.35, gVtTerrainSize.w + 1.45, wp.y);

    float3 albedo = grassCol * splat.r + cobbleCol * splat.g + cliffCol * splat.b + snowCol * splat.a;
    albedo = lerp(albedo, float3(0.38, 0.35, 0.28), shoreWet * 0.72);
    const float roughness = lerp(0.88 * splat.r + cobbleRough * splat.g + 0.90 * splat.b + 0.34 * splat.a, 0.16, shoreWet);

    const uint atlasPages = max(gVtBakeMeta.w, 1u);
    const uint px = (job.physPage % atlasPages) * 128u + tid.x;
    const uint py = (job.physPage / atlasPages) * 128u + tid.y;
    gVtAtlasOut[uint2(px, py)] = float4(sqrt(saturate(albedo)), saturate(roughness));
}
