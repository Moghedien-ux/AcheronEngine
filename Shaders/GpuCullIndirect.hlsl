// Acheron Engine 11.0 — GPU-Driven Frustum + Hi-Z Occlusion Culling & ExecuteIndirect Writer (cs_6_0)
// Evaluates world AABB frustum planes + previous-frame 5-mip Hi-Z max-depth test and emits
// hardware D3D12_DRAW_INDEXED_ARGUMENTS directly on the GPU.

struct GpuCullBatch
{
    float4 aabbMin;  // xyz: world min, w: pad
    float4 aabbMax;  // xyz: world max, w: pad
    uint4  drawMeta; // x: indexCount, y: instanceCount, z: startIndex, w: baseVertex
};

struct DrawIndexedArgs
{
    uint IndexCountPerInstance;
    uint InstanceCount;
    uint StartIndexLocation;
    int  BaseVertexLocation;
    uint StartInstanceLocation;
};

cbuffer GpuCullCB : register(b0)
{
    row_major float4x4 gPrevViewProj;
    float4 gFrustumPlanes[6];
    float4 gHiZParams;  // x: mip0Width, y: mip0Height, z: enableHiZ (0/1), w: depthBias
    uint4  gBatchMeta;  // x: batchCount, y: enableFrustum (0/1), z: unused, w: unused
};

StructuredBuffer<GpuCullBatch>    gBatches      : register(t0);
Texture2D<float>                  gHiZ0         : register(t1);
Texture2D<float>                  gHiZ1         : register(t2);
Texture2D<float>                  gHiZ2         : register(t3);
Texture2D<float>                  gHiZ3         : register(t4);
Texture2D<float>                  gHiZ4         : register(t5);
RWStructuredBuffer<DrawIndexedArgs> gOutArgs       : register(u0);
RWStructuredBuffer<uint>          gCullCounters  : register(u1); // 0: visible, 1: frustumCulled, 2: hiZOccluded
RWStructuredBuffer<uint>          gOccludedFlags : register(u2); // 1 if passed frustum in Pass 1 but occluded by prev-frame Hi-Z

float SampleHiZMip(uint mip, uint2 coord)
{
    uint w = max(1u, (uint)(gHiZParams.x + 0.5) >> mip);
    uint h = max(1u, (uint)(gHiZParams.y + 0.5) >> mip);
    int3 ic = int3(min(coord.x, w - 1u), min(coord.y, h - 1u), 0);
    if (mip == 0u) return gHiZ0.Load(ic);
    if (mip == 1u) return gHiZ1.Load(ic);
    if (mip == 2u) return gHiZ2.Load(ic);
    if (mip == 3u) return gHiZ3.Load(ic);
    return gHiZ4.Load(ic);
}

bool IsAabbOccludedHiZ(float3 bmin, float3 bmax, bool isPass2)
{
    float2 uvMin = float2(1e9, 1e9);
    float2 uvMax = float2(-1e9, -1e9);
    float  boxMinZ = 1.0;

    [unroll]
    for (int c = 0; c < 8; ++c)
    {
        float3 corner = float3(
            ((c & 1) != 0) ? bmax.x : bmin.x,
            ((c & 2) != 0) ? bmax.y : bmin.y,
            ((c & 4) != 0) ? bmax.z : bmin.z);
        float4 clip = mul(float4(corner, 1.0), gPrevViewProj);
        if (clip.w <= 0.25) return false;
        float3 ndc = clip.xyz / clip.w;
        float2 uv  = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
        uvMin   = min(uvMin, uv);
        uvMax   = max(uvMax, uv);
        boxMinZ = min(boxMinZ, ndc.z);
    }

    if (boxMinZ <= 0.0) return false;

    const float uvPad = isPass2 ? 0.002 : 0.012;
    uvMin -= uvPad;
    uvMax += uvPad;
    if (uvMin.x < 0.01 || uvMax.x > 0.99 || uvMin.y < 0.01 || uvMax.y > 0.99)
        return false;

    float rectW   = (uvMax.x - uvMin.x) * gHiZParams.x;
    float rectH   = (uvMax.y - uvMin.y) * gHiZParams.y;
    float maxSpan = max(max(rectW, rectH), 1.0);
    uint  mip     = min((uint)ceil(log2(maxSpan)), 4u);

    uint  mipW = max(1u, (uint)(gHiZParams.x + 0.5) >> mip);
    uint  mipH = max(1u, (uint)(gHiZParams.y + 0.5) >> mip);
    uint2 c0   = uint2(floor(uvMin * float2(float(mipW), float(mipH))));
    uint2 c1   = uint2(floor(uvMax * float2(float(mipW), float(mipH))));
    if ((c1.x - c0.x) > 1u || (c1.y - c0.y) > 1u)
        return false;

    float hz0 = SampleHiZMip(mip, uint2(c0.x, c0.y));
    float hz1 = SampleHiZMip(mip, uint2(c1.x, c0.y));
    float hz2 = SampleHiZMip(mip, uint2(c0.x, c1.y));
    float hz3 = SampleHiZMip(mip, uint2(c1.x, c1.y));
    float hiZMax = max(max(hz0, hz1), max(hz2, hz3));

    return (boxMinZ > hiZMax + gHiZParams.w);
}

[numthreads(64, 1, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID)
{
    uint idx = dtid.x;
    if (idx >= gBatchMeta.x) return;

    GpuCullBatch b = gBatches[idx];
    float3 bmin = b.aabbMin.xyz;
    float3 bmax = b.aabbMax.xyz;

    bool visible = true;

    // 1. 6-Plane World-Space Frustum Test
    bool passedFrustum = true;
    if (gBatchMeta.y != 0u && any(bmax > bmin))
    {
        [unroll]
        for (int p = 0; p < 6; ++p)
        {
            float4 pl = gFrustumPlanes[p];
            float3 posVertex = float3(
                (pl.x >= 0.0) ? bmax.x : bmin.x,
                (pl.y >= 0.0) ? bmax.y : bmin.y,
                (pl.z >= 0.0) ? bmax.z : bmin.z);
            if (dot(pl.xyz, posVertex) + pl.w < 0.0)
            {
                visible = false;
                passedFrustum = false;
                InterlockedAdd(gCullCounters[1], 1u);
                break;
            }
        }
    }

    // 2. Conservative Screen-Space Hi-Z Pyramid Occlusion Test (using previous frame max-depth mip)
    if (visible && gHiZParams.z > 0.5 && any(bmax > bmin))
    {
        if (IsAabbOccludedHiZ(bmin, bmax, false))
        {
            visible = false;
            InterlockedAdd(gCullCounters[2], 1u);
        }
    }

    if (visible)
    {
        InterlockedAdd(gCullCounters[0], 1u);
    }

    gOccludedFlags[idx] = (!visible && passedFrustum) ? 1u : 0u;

    DrawIndexedArgs args;
    args.IndexCountPerInstance  = b.drawMeta.x;
    args.InstanceCount          = visible ? b.drawMeta.y : 0u;
    args.StartIndexLocation     = b.drawMeta.z;
    args.BaseVertexLocation     = (int)b.drawMeta.w;
    args.StartInstanceLocation  = 0u;
    gOutArgs[idx] = args;
}

// Pass 2 Disocclusion Rescue: re-tests only batches culled by previous-frame Hi-Z against current-frame Hi-Z
[numthreads(64, 1, 1)]
void CSPass2(uint3 dtid : SV_DispatchThreadID)
{
    uint idx = dtid.x;
    if (idx >= gBatchMeta.x) return;

    GpuCullBatch b = gBatches[idx];
    DrawIndexedArgs args;
    args.IndexCountPerInstance = b.drawMeta.x;
    args.InstanceCount         = 0u;
    args.StartIndexLocation    = b.drawMeta.z;
    args.BaseVertexLocation    = (int)b.drawMeta.w;
    args.StartInstanceLocation = 0u;

    if (gOccludedFlags[idx] == 0u)
    {
        gOutArgs[idx] = args;
        return;
    }

    float3 bmin = b.aabbMin.xyz;
    float3 bmax = b.aabbMax.xyz;
    bool visible = true;

    if (gHiZParams.z > 0.5 && any(bmax > bmin))
    {
        if (IsAabbOccludedHiZ(bmin, bmax, true))
            visible = false;
    }

    if (visible)
    {
        args.InstanceCount = b.drawMeta.y;
        InterlockedAdd(gCullCounters[0], 1u);
    }
    gOccludedFlags[idx] = 0u;
    gOutArgs[idx] = args;
}
