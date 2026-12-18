// Acheron Engine 17.0 — GPU-Driven Procedural World Scattering Compute (cs_6_0)
// Evaluates grid cells around the camera over the synced 2D terrain heightfield,
// filtering by slope, altitude, water level, distance, and camera frustum planes,
// writing packed GpuInstanceData + DrawIndexedArgs for zero-CPU GPU ExecuteIndirect.

#define ACHERON_CUSTOM_B0
#include "Common.hlsli"

struct DrawIndexedArgs
{
    uint IndexCountPerInstance;
    uint InstanceCount;
    uint StartIndexLocation;
    int  BaseVertexLocation;
    uint StartInstanceLocation;
};

cbuffer WorldScatterCB : register(b0)
{
    float4 gFrustumPlanes[6];
    float4 gCamPosAndMaxDist;   // xyz: cameraPos, w: maxScatterDist
    float4 gTerrainBounds;      // xy: minXZ, z: invWidth, w: invDepth
    float4 gGridOriginAndStep;  // xy: snappedGridOriginXZ, z: cellSpacing, w: gridDim
    float4 gScaleAndSlope;      // x: minScale, y: maxScale, z: cosMaxSlope, w: cosMinSlope
    float4 gAltWaterAlign;      // x: minAlt, y: maxAlt, z: waterLevelPlusClearance, w: alignToNormal
    uint4  gDrawAndSeed;        // x: indexCount, y: startIndex, z: seed, w: maxInstances
    float4 gJitterAndPad;       // x: jitter (0..1), yzw: unused
};

Texture2D<float>                    gTerrainHeightMap : register(t0);
RWStructuredBuffer<GpuInstanceData> gOutInstances     : register(u0);
RWStructuredBuffer<DrawIndexedArgs> gOutArgs          : register(u1);
SamplerState                        gLinearClamp      : register(s0);

float3 BuildOrthonormalUpBasis(float3 upVec, float yaw, float scale, out float3 outRight, out float3 outUp, out float3 outFwd)
{
    outUp = normalize(upVec);
    float3 refAxis = (abs(outUp.z) < 0.92) ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    float3 r0 = normalize(cross(outUp, refAxis));
    float3 f0 = cross(r0, outUp);

    float s = sin(yaw);
    float c = cos(yaw);
    outRight = (r0 * c + f0 * s) * scale;
    outFwd   = (-r0 * s + f0 * c) * scale;
    outUp   *= scale;
    return outUp;
}

[numthreads(8, 8, 1)]
void CSWorldScatterGen(uint3 dtid : SV_DispatchThreadID)
{
    uint gridDim = (uint)(gGridOriginAndStep.w + 0.5);
    if (dtid.x >= gridDim || dtid.y >= gridDim) return;
    if (gTerrainBounds.z <= 1e-6 || gTerrainBounds.w <= 1e-6) return;

    float cellSpacing = max(gGridOriginAndStep.z, 0.5);
    float2 baseXZ = gGridOriginAndStep.xy + float2(dtid.xy) * cellSpacing;
    int2 cellCoord = int2(floor((baseXZ + 0.5 * cellSpacing) / cellSpacing));

    float2 hSeed = float2(cellCoord) + float2(float(gDrawAndSeed.z) * 0.137, float(gDrawAndSeed.z) * 0.293);
    float r0 = Hash21(hSeed);
    float r1 = Hash21(hSeed + float2(19.3, 41.7));
    float r2 = Hash21(hSeed + float2(73.1, 11.9));
    float r3 = Hash21(hSeed + float2(97.3, 59.1));

    float jitterSpan = clamp(gJitterAndPad.x, 0.0, 0.95) * cellSpacing;
    float2 worldXZ = baseXZ + float2(r0 - 0.5, r1 - 0.5) * jitterSpan;

    float2 tUv = (worldXZ - gTerrainBounds.xy) * gTerrainBounds.zw;
    if (tUv.x <= 0.015 || tUv.x >= 0.985 || tUv.y <= 0.015 || tUv.y >= 0.985) return;

    float h = gTerrainHeightMap.SampleLevel(gLinearClamp, tUv, 0);
    if (h < gAltWaterAlign.x || h > gAltWaterAlign.y || h < gAltWaterAlign.z) return;

    float3 worldPos = float3(worldXZ.x, h, worldXZ.y);
    float distSq = dot(worldPos - gCamPosAndMaxDist.xyz, worldPos - gCamPosAndMaxDist.xyz);
    float maxD   = max(gCamPosAndMaxDist.w, 1.0);
    if (distSq > maxD * maxD) return;

    // Finite-difference terrain normal
    float stepUvX = gTerrainBounds.z * max(cellSpacing * 0.35, 1.0);
    float stepUvZ = gTerrainBounds.w * max(cellSpacing * 0.35, 1.0);
    float hR = gTerrainHeightMap.SampleLevel(gLinearClamp, tUv + float2(stepUvX, 0.0), 0);
    float hL = gTerrainHeightMap.SampleLevel(gLinearClamp, tUv - float2(stepUvX, 0.0), 0);
    float hU = gTerrainHeightMap.SampleLevel(gLinearClamp, tUv + float2(0.0, stepUvZ), 0);
    float hD = gTerrainHeightMap.SampleLevel(gLinearClamp, tUv - float2(0.0, stepUvZ), 0);
    float spanX = 2.0 * max(cellSpacing * 0.35, 1.0);
    float3 surfN = normalize(float3(hL - hR, spanX, hD - hU));

    if (surfN.y < gScaleAndSlope.z || surfN.y > gScaleAndSlope.w) return;

    float scale = lerp(gScaleAndSlope.x, gScaleAndSlope.y, r2);
    float boundR = max(1.8 * scale, 1.2);

    // 6-plane frustum sphere test
    [unroll]
    for (int p = 0; p < 6; ++p)
    {
        float4 pl = gFrustumPlanes[p];
        if (dot(pl.xyz, worldPos) + pl.w < -boundR) return;
    }

    uint slot = 0u;
    InterlockedAdd(gOutArgs[0].InstanceCount, 1u, slot);
    if (slot >= gDrawAndSeed.w) return;

    float3 alignedUp = normalize(lerp(float3(0.0, 1.0, 0.0), surfN, saturate(gAltWaterAlign.w)));
    float yaw = r3 * TWO_PI;
    float3 axisR, axisU, axisF;
    BuildOrthonormalUpBasis(alignedUp, yaw, scale, axisR, axisU, axisF);

    float4x4 wMat = float4x4(
        float4(axisR, 0.0),
        float4(axisU, 0.0),
        float4(axisF, 0.0),
        float4(worldPos.x, worldPos.y - 0.06 * scale, worldPos.z, 1.0));

    float invS = 1.0 / max(scale * scale, 1e-4);
    float4x4 nMat = float4x4(
        float4(axisR * invS, 0.0),
        float4(axisU * invS, 0.0),
        float4(axisF * invS, 0.0),
        float4(0.0, 0.0, 0.0, 1.0));

    float tintV = lerp(0.84, 1.12, Hash21(hSeed + float2(5.1, 88.3)));

    GpuInstanceData inst;
    inst.world        = wMat;
    inst.normalMatrix = nMat;
    inst.prevWorld    = wMat;
    inst.colorTint    = float4(tintV, tintV, tintV, 1.0);
    gOutInstances[slot] = inst;
}
