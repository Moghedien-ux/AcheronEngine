// Acheron Engine 27.0 — Visibility Buffer Cluster Culling, SW Micro-Triangle Rasterizer & HW Raster (SM 6.6)
// Dispatches 64-bit InterlockedMin (depth + visClusterIdx + triIdx) into a unified uint64 Visibility Buffer
// via dual Software Micro-Triangle Compute Rasterization (CSVisSwRaster) and Hardware VS/PS (VisHwRaster).

#include "Common.hlsli"

struct GpuVertex
{
    float3 position;
    float3 normal;
    float4 tangent;
    float2 texCoord;
    float4 color;
    uint4  boneIndices;
    float4 boneWeights;
};

struct GpuMeshlet
{
    uint vertexOffset;
    uint triangleOffset;
    uint vertexCount;
    uint triangleCount;
    uint lodLevel;
    uint submeshIndex;
    uint pad0;
    uint pad1;
};

struct GpuMeshletCullData
{
    float4 boundSphere; // xyz: local center, w: radius
    float4 normalCone;  // xyz: cone axis, w: sin(halfAngle)
    float4 lodMetrics;  // x: lodError, y: parentError, z: radius, w: hash
};

struct VisDrawDesc
{
    row_major float4x4 world;
    row_major float4x4 normalMatrix;
    float4 baseColor;
    float4 pbrParams;
    float4 emissiveAndStrength;
    float4 uvAndSelection;
    float4 clearcoatAndUvOffset;
    float4 specialParams;
    uint4  textureIndices;
    float4 styleParams0;
    float4 styleParams1;
    row_major float4x4 prevWorld;
    float4 heroBrdfParams;
    uint4  visMeta;  // x: isInstanced, y: instanceBase, z: doubleSided, w: reserved
    float4 visExtra; // x: maxWorldScale, yzw: reserved
};

struct VisClusterJob
{
    uint drawIndex;
    uint meshletIndex;
    uint instanceIndex;
    uint pad;
};

struct VisibleClusterRecord
{
    uint drawIndex;
    uint meshletIndex;
    uint instanceIndex;
    uint flags; // bit 0: SW rasterized, bit 1: doubleSided, bits 8..15: lodLevel
};

cbuffer VisCullCB : register(b2)
{
    float4             gFrustumPlanes[6];
    row_major float4x4 gHiZViewProj;
    float4             gLodParams;   // x: projScaleY, y: lodErrorThresholdPx, z: swTriThresholdPx, w: swRasterEnable
    float4             gHiZMipDims;  // x: mip0W, y: mip0H, z: hizBias, w: unused
    uint4              gCullMeta;    // x: totalJobs, y: screenW, z: screenH, w: cullFlagsMask (bit0=frust, bit1=cone, bit2=hiz)
};

StructuredBuffer<GpuVertex>            gVisVertices        : register(t0, space0);
StructuredBuffer<GpuMeshlet>           gVisMeshlets        : register(t1, space0);
StructuredBuffer<GpuMeshletCullData>   gVisMeshletCull     : register(t2, space0);
StructuredBuffer<uint>                 gVisMeshletVerts    : register(t3, space0);
StructuredBuffer<uint>                 gVisMeshletTris     : register(t4, space0);
StructuredBuffer<VisDrawDesc>          gVisDraws           : register(t5, space0);
StructuredBuffer<VisClusterJob>        gVisClusterJobs     : register(t6, space0);
StructuredBuffer<GpuInstanceData>      gInstances          : register(t7, space0);
Texture2D<float>                       gHiZMip0            : register(t8, space0);
Texture2D<float>                       gHiZMip1            : register(t9, space0);
Texture2D<float>                       gHiZMip2            : register(t10, space0);
Texture2D<float>                       gHiZMip3            : register(t11, space0);
Texture2D<float>                       gHiZMip4            : register(t12, space0);
Texture2D<float4>                      gWindField          : register(t13, space0);
StructuredBuffer<VisibleClusterRecord> gVisibleClustersRo  : register(t14, space0);
StructuredBuffer<uint>                 gSwClusterListRo    : register(t15, space0);
StructuredBuffer<uint>                 gHwClusterListRo    : register(t16, space0);

RWStructuredBuffer<uint64_t>             gVisBuffer        : register(u0, space0);
RWStructuredBuffer<VisibleClusterRecord> gVisibleClusters  : register(u1, space0);
RWStructuredBuffer<uint>                 gSwClusterList    : register(u2, space0);
RWStructuredBuffer<uint>                 gHwClusterList    : register(u3, space0);
RWByteAddressBuffer                      gVisIndirectArgs  : register(u4, space0); // 0: SW Dispatch, 16: HW Draw, 32: Tile Dispatch
RWByteAddressBuffer                      gVisStats         : register(u5, space0); // 8 uints at 0..28

SamplerState gLinearClamp : register(s0);

int2 LoadHiZDimsVis(uint mip)
{
    uint2 d = uint2(1u, 1u);
    switch (mip)
    {
        case 0: gHiZMip0.GetDimensions(d.x, d.y); break;
        case 1: gHiZMip1.GetDimensions(d.x, d.y); break;
        case 2: gHiZMip2.GetDimensions(d.x, d.y); break;
        case 3: gHiZMip3.GetDimensions(d.x, d.y); break;
        default: gHiZMip4.GetDimensions(d.x, d.y); break;
    }
    return int2(max(d, uint2(1u, 1u)));
}

float LoadHiZMipTexelVis(uint mip, int2 coord, int2 mipDim)
{
    int3 ic = int3(clamp(coord, int2(0, 0), mipDim - 1), 0);
    switch (mip)
    {
        case 0: return gHiZMip0.Load(ic);
        case 1: return gHiZMip1.Load(ic);
        case 2: return gHiZMip2.Load(ic);
        case 3: return gHiZMip3.Load(ic);
        default: return gHiZMip4.Load(ic);
    }
}

bool IsSphereOccludedHiZVis(float3 centerWS, float radiusWS)
{
    static const float3 kCorners[8] = {
        float3(-1, -1, -1), float3( 1, -1, -1),
        float3(-1,  1, -1), float3( 1,  1, -1),
        float3(-1, -1,  1), float3( 1, -1,  1),
        float3(-1,  1,  1), float3( 1,  1,  1)
    };

    float2 minUv = float2(1e9, 1e9);
    float2 maxUv = float2(-1e9, -1e9);
    float  minZ  = 1.0;
    [unroll]
    for (int i = 0; i < 8; ++i)
    {
        float4 cp = mul(float4(centerWS + kCorners[i] * radiusWS, 1.0), gHiZViewProj);
        if (cp.w <= 0.25) return false;
        float3 ndc = cp.xyz / cp.w;
        float2 uv  = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
        minUv = min(minUv, uv);
        maxUv = max(maxUv, uv);
        minZ  = min(minZ, ndc.z);
    }
    if (minZ <= 0.0) return false;

    const float uvPad = 0.012;
    minUv -= uvPad;
    maxUv += uvPad;
    if (minUv.x < 0.01 || maxUv.x > 0.99 || minUv.y < 0.01 || maxUv.y > 0.99) return false;

    float2 rectPx = (maxUv - minUv) * gHiZMipDims.xy;
    float  maxDim = max(rectPx.x, rectPx.y);
    if (maxDim > 16.0) return false;

    uint   mip    = (uint)clamp(ceil(log2(max(maxDim, 1.0))), 0.0, 4.0);
    int2   mipDim = LoadHiZDimsVis(mip);
    int2   c0     = int2(floor(minUv * float2(mipDim)));
    int2   c1     = int2(floor(maxUv * float2(mipDim)));
    if ((c1.x - c0.x) > 1 || (c1.y - c0.y) > 1) return false;

    float d0 = LoadHiZMipTexelVis(mip, int2(c0.x, c0.y), mipDim);
    float d1 = LoadHiZMipTexelVis(mip, int2(c1.x, c0.y), mipDim);
    float d2 = LoadHiZMipTexelVis(mip, int2(c0.x, c1.y), mipDim);
    float d3 = LoadHiZMipTexelVis(mip, int2(c1.x, c1.y), mipDim);
    float occluderMax = max(max(d0, d1), max(d2, d3));

    return (minZ > occluderMax + gHiZMipDims.z);
}

[numthreads(8, 8, 1)]
void CSVisClear(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x == 0u && tid.y == 0u)
    {
        // SW Dispatch Indirect Args (ThreadGroupCountX, Y=1, Z=1)
        gVisIndirectArgs.Store(0u, 0u);
        gVisIndirectArgs.Store(4u, 1u);
        gVisIndirectArgs.Store(8u, 1u);
        gVisIndirectArgs.Store(12u, 0u);

        // HW Draw Indirect Args (VertexCountPerInstance=372, InstanceCount, StartVertex=0, StartInstance=0)
        gVisIndirectArgs.Store(16u, 372u);
        gVisIndirectArgs.Store(20u, 0u);
        gVisIndirectArgs.Store(24u, 0u);
        gVisIndirectArgs.Store(28u, 0u);

        // Tile Shade Dispatch Indirect Args (ThreadGroupCountX, Y=1, Z=1)
        gVisIndirectArgs.Store(32u, 0u);
        gVisIndirectArgs.Store(36u, 1u);
        gVisIndirectArgs.Store(40u, 1u);
        gVisIndirectArgs.Store(44u, 0u);

        [unroll]
        for (uint s = 0u; s < 8u; ++s)
        {
            gVisStats.Store(s * 4u, 0u);
        }
    }

    const uint w = gCullMeta.y;
    const uint h = gCullMeta.z;
    if (tid.x < w && tid.y < h)
    {
        gVisBuffer[tid.y * w + tid.x] = 0x3F800000FFFFFFFFull; // depth = 1.0f, invalid payload
    }
}

[numthreads(64, 1, 1)]
void CSVisClusterCull(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= gCullMeta.x) return;

    const VisClusterJob job     = gVisClusterJobs[tid.x];
    const VisDrawDesc   draw    = gVisDraws[job.drawIndex];
    const GpuMeshlet    meshlet = gVisMeshlets[job.meshletIndex];
    const GpuMeshletCullData cull = gVisMeshletCull[job.meshletIndex];

    row_major float4x4 instWorld     = draw.world;
    row_major float4x4 instNormalMat = draw.normalMatrix;
    if (draw.visMeta.x != 0u)
    {
        GpuInstanceData inst = gInstances[job.instanceIndex];
        instWorld     = inst.world;
        instNormalMat = inst.normalMatrix;
    }

    float sx = length(instWorld[0].xyz);
    float sy = length(instWorld[1].xyz);
    float sz = length(instWorld[2].xyz);
    float maxScale = max(max(sx, sy), max(sz, 0.001));
    if (draw.visMeta.x == 0u) maxScale = max(maxScale, draw.visExtra.x);
    float minScale = max(min(min(sx, sy), sz), 0.001);
    bool  isUniformScale = (maxScale <= minScale * 1.05);

    float3 objCenterWS = instWorld[3].xyz;
    float  objDist     = max(length(objCenterWS - gCameraPosAndTime.xyz), 0.25);

    float3 worldCenter  = mul(float4(cull.boundSphere.xyz, 1.0), instWorld).xyz;
    float  worldRadius  = max(cull.boundSphere.w * maxScale, 0.005);
    float3 viewToCenter = worldCenter - gCameraPosAndTime.xyz;
    float  centerDist   = length(viewToCenter);

    gVisStats.InterlockedAdd(0u, 1u); // totalClusters evaluated

    // 1. Continuous Screen-Space Error LOD Cut (clean crack-free threshold)
    float errPx = (cull.lodMetrics.x * maxScale / objDist) * gLodParams.x;
    float parentErrPx = (cull.lodMetrics.y >= 1e20)
        ? 1e20
        : (cull.lodMetrics.y * maxScale / objDist) * gLodParams.x;
    float threshold = gLodParams.y;
    bool visible = ((errPx <= threshold) && (parentErrPx > threshold));

    // 2. 6-Plane View Frustum Sphere Test
    if (visible && (gCullMeta.w & 1u) != 0u)
    {
        [unroll]
        for (int p = 0; p < 6; ++p)
        {
            if (dot(gFrustumPlanes[p].xyz, worldCenter) + gFrustumPlanes[p].w < -worldRadius)
            {
                visible = false;
                break;
            }
        }
    }

    // 3. Conservative Backface Normal-Cone Test (skip double-sided / foliage wind / non-uniform scale)
    if (visible && (gCullMeta.w & 2u) != 0u && isUniformScale && draw.visMeta.z == 0u &&
        cull.normalCone.w < 0.99 && ((draw.textureIndices.w & MAT_FLAG_FOLIAGE_WIND) == 0u))
    {
        float3 axisRaw = mul(float4(cull.normalCone.xyz, 0.0), instNormalMat).xyz;
        float  axisLenSq = dot(axisRaw, axisRaw);
        if (axisLenSq > 1e-6)
        {
            float3 axis = axisRaw * rsqrt(axisLenSq);
            if (dot(viewToCenter, axis) > cull.normalCone.w * centerDist + worldRadius)
            {
                visible = false;
            }
        }
    }

    // 4. 5-Mip Hi-Z Occlusion Culling
    if (visible && (gCullMeta.w & 4u) != 0u && centerDist > worldRadius * 1.45)
    {
        if (IsSphereOccludedHiZVis(worldCenter, worldRadius))
        {
            visible = false;
        }
    }

    if (!visible) return;

    uint visClusterIdx = 0u;
    gVisStats.InterlockedAdd(28u, 1u, visClusterIdx);
    if (visClusterIdx >= 65536u) return;

    const float viewZ     = mul(float4(worldCenter, 1.0), gView).z;
    const float nearViewZ = viewZ - worldRadius;
    const float diamPx    = (2.0 * worldRadius / max(nearViewZ, 0.25)) * gLodParams.x;
    const float estTriPx  = diamPx / sqrt(max((float)meshlet.triangleCount, 1.0));
    const bool  routeSw   = (gLodParams.w > 0.5) && (estTriPx <= gLodParams.z) &&
                            (diamPx <= 64.0) && (nearViewZ > 1.5);

    uint flags = (draw.visMeta.z != 0u ? 2u : 0u) | ((meshlet.lodLevel & 0xFFu) << 8u);
    if (routeSw)
    {
        uint swSlot = 0u;
        gVisIndirectArgs.InterlockedAdd(0u, 1u, swSlot);
        gSwClusterList[swSlot] = visClusterIdx;
        gVisStats.InterlockedAdd(4u, 1u);
        gVisStats.InterlockedAdd(12u, meshlet.triangleCount);
        flags |= 1u;
    }
    else
    {
        uint hwSlot = 0u;
        gVisIndirectArgs.InterlockedAdd(20u, 1u, hwSlot);
        gHwClusterList[hwSlot] = visClusterIdx;
        gVisStats.InterlockedAdd(8u, 1u);
        gVisStats.InterlockedAdd(16u, meshlet.triangleCount);
    }

    VisibleClusterRecord rec;
    rec.drawIndex     = job.drawIndex;
    rec.meshletIndex  = job.meshletIndex;
    rec.instanceIndex = job.instanceIndex;
    rec.flags         = flags;
    gVisibleClusters[visClusterIdx] = rec;
}

float4 EvalVisWorldPos(GpuVertex gv, VisDrawDesc draw, row_major float4x4 instWorld)
{
    float4 worldPos = mul(float4(gv.position, 1.0), instWorld);
    if ((draw.textureIndices.w & MAT_FLAG_FOLIAGE_WIND) != 0u)
    {
        float t = gCameraPosAndTime.w;
        float w = gv.color.a * draw.specialParams.y * gCloudAndWindParams.z;
        float2 wUv = (worldPos.xz - gSnowTrailBounds.xy) / 160.0 + 0.5;
        float4 wf = (wUv.x > 0.01 && wUv.x < 0.99 && wUv.y > 0.01 && wUv.y < 0.99)
            ? gWindField.SampleLevel(gLinearClamp, wUv, 0)
            : float4(0.86, 0.51, 0.5, 0.0);

        float wfAmp    = 0.35 + 0.65 * saturate(wf.z + wf.w);
        float trunkW   = saturate(gv.color.a) * w;
        float branchPh = worldPos.x * 0.45 + worldPos.z * 0.37;
        float leafPh   = dot(worldPos.xyz, float3(2.3, 1.7, 2.9));

        float2 pushXZ  = wf.xy * (wfAmp * 0.90)
                       + float2(sin(t * 2.1 + branchPh), cos(t * 1.7 + worldPos.z * 0.48)) * 0.38
                       + float2(sin(t * 6.4 + leafPh),   cos(t * 5.9 - leafPh * 0.8)) * 0.14;

        float2 toFol   = worldPos.xz - gPlayerPosAndRadius.xz;
        float  pDist   = length(toFol);
        float  pRad    = max(gPlayerPosAndRadius.w * 1.45, 0.5);
        float  rustle  = saturate(1.0 - pDist / pRad) * w;
        float2 rustleV = (pDist > 1e-4) ? (toFol / pDist) * (rustle * 0.42) : float2(0.0, 0.0);

        worldPos.x += pushXZ.x * trunkW * 0.24 + rustleV.x;
        worldPos.z += pushXZ.y * trunkW * 0.24 + rustleV.y;
        worldPos.y -= (abs(sin(t * 2.1 + branchPh)) * 0.035 + rustle * 0.10) * trunkW;
    }
    return worldPos;
}

groupshared float3 s_swScreenPos[64];
groupshared uint   s_swPxWritten;

[numthreads(64, 1, 1)]
void CSVisSwRaster(uint gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    if (gtid == 0u) s_swPxWritten = 0u;

    const uint visClusterIdx = gSwClusterListRo[gid.x];
    const VisibleClusterRecord vc = gVisibleClustersRo[visClusterIdx];
    const VisDrawDesc draw   = gVisDraws[vc.drawIndex];
    const GpuMeshlet  m      = gVisMeshlets[vc.meshletIndex];

    row_major float4x4 instWorld = (draw.visMeta.x != 0u) ? gInstances[vc.instanceIndex].world : draw.world;

    const float W = (float)gCullMeta.y;
    const float H = (float)gCullMeta.z;

    if (gtid < m.vertexCount)
    {
        const uint vIdx = gVisMeshletVerts[m.vertexOffset + gtid];
        const GpuVertex gv = gVisVertices[vIdx];
        const float4 worldPos = EvalVisWorldPos(gv, draw, instWorld);
        const float4 clip     = mul(worldPos, gViewProj);
        const float  invW     = 1.0 / max(clip.w, 1e-4);
        const float2 ndc      = clip.xy * invW;
        s_swScreenPos[gtid] = float3(
            (ndc.x * 0.5 + 0.5) * W,
            (0.5 - ndc.y * 0.5) * H,
            saturate(clip.z * invW));
    }
    GroupMemoryBarrierWithGroupSync();

    const bool doubleSided = ((vc.flags & 2u) != 0u);
    uint localPxCount = 0u;

    for (uint t = gtid; t < m.triangleCount; t += 64u)
    {
        const uint packedTri = gVisMeshletTris[m.triangleOffset + t];
        uint i0 = packedTri & 0xFFu;
        uint i1 = (packedTri >> 8u) & 0xFFu;
        uint i2 = (packedTri >> 16u) & 0xFFu;

        float3 p0 = s_swScreenPos[i0];
        float3 p1 = s_swScreenPos[i1];
        float3 p2 = s_swScreenPos[i2];

        // Screen-space (Y-down): CW front-face has positive 2x signed area
        float area2 = (p1.x - p0.x) * (p2.y - p0.y) - (p1.y - p0.y) * (p2.x - p0.x);
        if (!doubleSided && area2 <= 0.0) continue;
        if (doubleSided && area2 < 0.0)
        {
            float3 tmp = p1;
            p1 = p2;
            p2 = tmp;
            area2 = -area2;
        }
        if (area2 < 1e-6) continue;

        const float minXf = min(min(p0.x, p1.x), p2.x);
        const float maxXf = max(max(p0.x, p1.x), p2.x);
        const float minYf = min(min(p0.y, p1.y), p2.y);
        const float maxYf = max(max(p0.y, p1.y), p2.y);

        const int minX = max(int(ceil(minXf - 0.5)), 0);
        const int maxX = min(int(floor(maxXf - 0.5)), int(gCullMeta.y) - 1);
        const int minY = max(int(ceil(minYf - 0.5)), 0);
        const int maxY = min(int(floor(maxYf - 0.5)), int(gCullMeta.z) - 1);
        if (minX > maxX || minY > maxY) continue;
        if ((maxX - minX) > 96 || (maxY - minY) > 96) continue;

        const float invArea = 1.0 / area2;
        const float2 e0 = p2.xy - p1.xy;
        const float2 e1 = p0.xy - p2.xy;
        const float2 e2 = p1.xy - p0.xy;

        const bool tl0 = (e0.y < 0.0) || (e0.y == 0.0 && e0.x > 0.0);
        const bool tl1 = (e1.y < 0.0) || (e1.y == 0.0 && e1.x > 0.0);
        const bool tl2 = (e2.y < 0.0) || (e2.y == 0.0 && e2.x > 0.0);
        const float bias0 = tl0 ? 0.0 : -1e-6;
        const float bias1 = tl1 ? 0.0 : -1e-6;
        const float bias2 = tl2 ? 0.0 : -1e-6;

        const uint payloadLow = ((visClusterIdx & 0xFFFFFFu) << 8u) | (t & 0xFFu);

        for (int y = minY; y <= maxY; ++y)
        {
            const float py = (float)y + 0.5;
            for (int x = minX; x <= maxX; ++x)
            {
                const float px = (float)x + 0.5;
                const float w0 = e0.x * (py - p1.y) - e0.y * (px - p1.x);
                const float w1 = e1.x * (py - p2.y) - e1.y * (px - p2.x);
                const float w2 = e2.x * (py - p0.y) - e2.y * (px - p0.x);

                if (w0 >= bias0 && w1 >= bias1 && w2 >= bias2)
                {
                    const float z = saturate((w0 * p0.z + w1 * p1.z + w2 * p2.z) * invArea);
                    if (z > 0.0 && z < 1.0)
                    {
                        const uint64_t packed = (uint64_t(asuint(z)) << 32) | uint64_t(payloadLow);
                        InterlockedMin(gVisBuffer[uint(y) * gCullMeta.y + uint(x)], packed);
                        ++localPxCount;
                    }
                }
            }
        }
    }

    if (localPxCount > 0u)
    {
        InterlockedAdd(s_swPxWritten, localPxCount);
    }
    GroupMemoryBarrierWithGroupSync();
    if (gtid == 0u && s_swPxWritten > 0u)
    {
        gVisStats.InterlockedAdd(24u, s_swPxWritten);
    }
}

struct VisHwVSOut
{
    float4 svPos   : SV_Position;
    nointerpolation uint payload : TEXCOORD0;
};

VisHwVSOut VSMain_VisHw(uint vid : SV_VertexID, uint instId : SV_InstanceID)
{
    VisHwVSOut o;
    o.svPos   = float4(0.0, 0.0, 2.0, 1.0);
    o.payload = 0xFFFFFFFFu;

    const uint visClusterIdx = gHwClusterListRo[instId];
    const VisibleClusterRecord vc = gVisibleClustersRo[visClusterIdx];
    const GpuMeshlet m = gVisMeshlets[vc.meshletIndex];

    const uint triIdx = vid / 3u;
    const uint corner = vid % 3u;
    if (triIdx >= m.triangleCount) return o;

    const VisDrawDesc draw = gVisDraws[vc.drawIndex];
    row_major float4x4 instWorld = (draw.visMeta.x != 0u) ? gInstances[vc.instanceIndex].world : draw.world;

    const uint packedTri = gVisMeshletTris[m.triangleOffset + triIdx];
    const uint l0 = packedTri & 0xFFu;
    const uint l1 = (packedTri >> 8u) & 0xFFu;
    const uint l2 = (packedTri >> 16u) & 0xFFu;

    const float4 wp0 = EvalVisWorldPos(gVisVertices[gVisMeshletVerts[m.vertexOffset + l0]], draw, instWorld);
    const float4 wp1 = EvalVisWorldPos(gVisVertices[gVisMeshletVerts[m.vertexOffset + l1]], draw, instWorld);
    const float4 wp2 = EvalVisWorldPos(gVisVertices[gVisMeshletVerts[m.vertexOffset + l2]], draw, instWorld);

    const float4 c0 = mul(wp0, gViewProj);
    const float4 c1 = mul(wp1, gViewProj);
    const float4 c2 = mul(wp2, gViewProj);

    // Backface cull single-sided clusters in NDC (CW front-facing has det < 0)
    if ((vc.flags & 2u) == 0u && c0.w > 0.001 && c1.w > 0.001 && c2.w > 0.001)
    {
        const float2 n0 = c0.xy / c0.w;
        const float2 n1 = c1.xy / c1.w;
        const float2 n2 = c2.xy / c2.w;
        const float det = (n1.x - n0.x) * (n2.y - n0.y) - (n1.y - n0.y) * (n2.x - n0.x);
        if (det >= 0.0) return o;
    }

    o.svPos   = (corner == 0u) ? c0 : ((corner == 1u) ? c1 : c2);
    o.payload = ((visClusterIdx & 0xFFFFFFu) << 8u) | (triIdx & 0xFFu);
    return o;
}

void PSMain_VisHw(VisHwVSOut input)
{
    if (input.payload == 0xFFFFFFFFu) return;
    const uint2 px = uint2(input.svPos.xy);
    if (px.x >= gCullMeta.y || px.y >= gCullMeta.z) return;

    const float z = saturate(input.svPos.z);
    if (z <= 0.0 || z >= 1.0) return;

    const uint64_t packed = (uint64_t(asuint(z)) << 32) | uint64_t(input.payload);
    InterlockedMin(gVisBuffer[px.y * gCullMeta.y + px.x], packed);
}
