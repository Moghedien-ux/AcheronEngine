// Acheron Engine 14.0 — 3D Frustum-Clustered Light Grid Culling (cs_6_0)
// Assigns up to 1,024 dynamic point/spot/directional lights into 16x9x24 exponential frustum clusters.

#define ACHERON_CUSTOM_B0
#include "Common.hlsli"

cbuffer ClusterCullCB : register(b0)
{
    row_major float4x4 gClusterView;
    row_major float4x4 gClusterInvProj;
    float4 gClusterZParams; // x: nearZ, y: farZ, z: lightCount, w: unused
    uint4  gClusterDims;    // x: 16, y: 9, z: 24, w: 64 (maxLightsPerCluster)
};

StructuredBuffer<GpuLight>  gLights             : register(t0);
RWStructuredBuffer<uint2>   gClusterGrid        : register(u0); // (offset, count)
RWStructuredBuffer<uint>    gClusterLightIndices: register(u1);

float3 ViewRayFromNdc(float2 ndc)
{
    float4 v = mul(float4(ndc, 1.0, 1.0), gClusterInvProj);
    v.xyz /= max(abs(v.w), 1e-5);
    return v.xyz / max(v.z, 1e-4);
}

[numthreads(4, 4, 4)]
void CSClusterCull(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gClusterDims.x || dtid.y >= gClusterDims.y || dtid.z >= gClusterDims.z) return;

    float2 uv0 = float2(dtid.xy) / float2(gClusterDims.xy);
    float2 uv1 = float2(dtid.xy + 1u) / float2(gClusterDims.xy);
    float2 ndcMin = float2(uv0.x * 2.0 - 1.0, 1.0 - uv1.y * 2.0);
    float2 ndcMax = float2(uv1.x * 2.0 - 1.0, 1.0 - uv0.y * 2.0);

    float nearZ = max(gClusterZParams.x, 0.05);
    float farZ  = max(gClusterZParams.y, 10.0);
    float z0 = FroxelDepthFromSlice(float(dtid.z) / float(gClusterDims.z), nearZ, farZ);
    float z1 = FroxelDepthFromSlice(float(dtid.z + 1u) / float(gClusterDims.z), nearZ, farZ);

    float3 r00 = ViewRayFromNdc(float2(ndcMin.x, ndcMin.y));
    float3 r10 = ViewRayFromNdc(float2(ndcMax.x, ndcMin.y));
    float3 r01 = ViewRayFromNdc(float2(ndcMin.x, ndcMax.y));
    float3 r11 = ViewRayFromNdc(float2(ndcMax.x, ndcMax.y));

    float3 aabbMin = min(min(r00 * z0, r10 * z0), min(r01 * z0, r11 * z0));
    float3 aabbMax = max(max(r00 * z0, r10 * z0), max(r01 * z0, r11 * z0));
    aabbMin = min(aabbMin, min(min(r00 * z1, r10 * z1), min(r01 * z1, r11 * z1)));
    aabbMax = max(aabbMax, max(max(r00 * z1, r10 * z1), max(r01 * z1, r11 * z1)));

    uint clusterIdx = (dtid.z * gClusterDims.y + dtid.y) * gClusterDims.x + dtid.x;
    uint maxPerCluster = gClusterDims.w;
    uint baseOffset = clusterIdx * maxPerCluster;
    uint lightCount = min((uint)(gClusterZParams.z + 0.5), 1024u);
    uint outCount = 0u;

    for (uint i = 0u; i < lightCount; ++i)
    {
        GpuLight lgt = gLights[i];
        uint lType = (uint)(lgt.positionAndType.w + 0.5);
        if (lType == LIGHT_DIRECTIONAL)
        {
            if (outCount < maxPerCluster)
                gClusterLightIndices[baseOffset + outCount++] = i;
            continue;
        }

        float rng = max(lgt.directionAndRange.w, 0.01);
        float3 centerVS = mul(float4(lgt.positionAndType.xyz, 1.0), gClusterView).xyz;
        float3 closest  = clamp(centerVS, aabbMin, aabbMax);
        float3 d = centerVS - closest;
        if (dot(d, d) <= (rng * rng) && outCount < maxPerCluster)
        {
            gClusterLightIndices[baseOffset + outCount++] = i;
        }
    }

    gClusterGrid[clusterIdx] = uint2(baseOffset, outCount);
}
