// Acheron Engine 25.0 — Large-World GPU CDLOD Quadtree Terrain Culler (cs_6_0)
// Evaluates a single-pass non-overlapping CDLOD cut over a 6-level quadtree (1,365 nodes),
// performs 6-plane world frustum + 5-mip Hi-Z occlusion culling, and writes ExecuteIndirect
// DrawIndexedArguments + patch instance streams for G-Buffer and Shadow Cascades.

struct TerrainQuadNode
{
    float2 minXZ;
    float2 sizeXZ;
    float  minY;
    float  maxY;
    uint   lodLevel;
    uint   parentIndex;
};

struct TerrainPatchInstance
{
    float2 minXZ;
    float2 sizeXZ;
    float  lodLevel;
    float  morphStart;
    float  morphEnd;
    float  pad;
};

struct DrawIndexedArgs
{
    uint IndexCountPerInstance;
    uint InstanceCount;
    uint StartIndexLocation;
    int  BaseVertexLocation;
    uint StartInstanceLocation;
};

cbuffer TerrainCullCB : register(b0)
{
    row_major float4x4 gPrevViewProj;
    float4 gFrustumPlanes[6];
    float4 gCameraPosAndNodeCount; // xyz: camera world pos, w: nodeCount
    float4 gLodRanges0;            // split distances for LOD levels 0..3
    float4 gLodRanges1;            // x: lod4, y: lod5 (0), z: maxLodLevel (5), w: frustumCullEnable
    float4 gHizParams;             // x: hizW, y: hizH, z: hizEnable, w: depthBias
};

StructuredBuffer<TerrainQuadNode>         gNodes             : register(t0);
Texture2D<float>                          gHiZ0              : register(t1);
Texture2D<float>                          gHiZ1              : register(t2);
Texture2D<float>                          gHiZ2              : register(t3);
Texture2D<float>                          gHiZ3              : register(t4);
Texture2D<float>                          gHiZ4              : register(t5);

RWStructuredBuffer<TerrainPatchInstance>  gOutVisiblePatches : register(u0);
RWStructuredBuffer<TerrainPatchInstance>  gOutShadowPatches  : register(u1);
RWByteAddressBuffer                       gIndirectArgs      : register(u2); // 0..19: visible, 20..39: shadow
RWByteAddressBuffer                       gStatsBuf          : register(u3); // 0: vis, 4: shadow, 8: frustCull, 12: hizCull

SamplerState                              gLinearClamp       : register(s0);

static const uint kTerrainPatchIndexCount = 1536u; // 16x16 quads * 6 indices
static const uint kMaxTerrainPatches      = 1024u;

float GetLodRange(uint level)
{
    if (level == 0u) return gLodRanges0.x;
    if (level == 1u) return gLodRanges0.y;
    if (level == 2u) return gLodRanges0.z;
    if (level == 3u) return gLodRanges0.w;
    if (level == 4u) return gLodRanges1.x;
    return gLodRanges1.y;
}

float DistPointToAABB(float3 p, float3 bMin, float3 bMax)
{
    float3 cl = clamp(p, bMin, bMax);
    return length(p - cl);
}

bool NeedsSubdivide(TerrainQuadNode node)
{
    uint maxLod = (uint)(gLodRanges1.z + 0.5);
    if (node.lodLevel >= maxLod) return false;
    float3 bMin = float3(node.minXZ.x, node.minY - 0.6, node.minXZ.y);
    float3 bMax = float3(node.minXZ.x + node.sizeXZ.x, node.maxY + 0.6, node.minXZ.y + node.sizeXZ.y);
    float d = DistPointToAABB(gCameraPosAndNodeCount.xyz, bMin, bMax);
    return d < GetLodRange(node.lodLevel);
}

float SampleHiZMip(uint mip, uint2 coord)
{
    uint w = max(1u, (uint)(gHizParams.x + 0.5) >> mip);
    uint h = max(1u, (uint)(gHizParams.y + 0.5) >> mip);
    int3 ic = int3(min(coord.x, w - 1u), min(coord.y, h - 1u), 0);
    if (mip == 0u) return gHiZ0.Load(ic);
    if (mip == 1u) return gHiZ1.Load(ic);
    if (mip == 2u) return gHiZ2.Load(ic);
    if (mip == 3u) return gHiZ3.Load(ic);
    return gHiZ4.Load(ic);
}

[numthreads(1, 1, 1)]
void CSTerrainCdlodReset()
{
    // Visible DrawIndexedArguments (byte offset 0)
    gIndirectArgs.Store4(0u,  uint4(kTerrainPatchIndexCount, 0u, 0u, 0u));
    gIndirectArgs.Store(16u,  0u);
    // Shadow DrawIndexedArguments (byte offset 20)
    gIndirectArgs.Store4(20u, uint4(kTerrainPatchIndexCount, 0u, 0u, 0u));
    gIndirectArgs.Store(36u,  0u);
    // Readback stats (visible, shadow, frustumCulled, hizCulled)
    gStatsBuf.Store4(0u, uint4(0u, 0u, 0u, 0u));
}

[numthreads(64, 1, 1)]
void CSTerrainCdlodCull(uint3 dtid : SV_DispatchThreadID)
{
    const uint idx = dtid.x;
    const uint nodeCount = (uint)(gCameraPosAndNodeCount.w + 0.5);
    if (idx >= nodeCount) return;

    TerrainQuadNode node = gNodes[idx];

    // Exact non-overlapping CDLOD cut: select node iff it does not need subdivision AND its parent did
    if (NeedsSubdivide(node)) return;
    if (node.parentIndex != 0xFFFFFFFFu && !NeedsSubdivide(gNodes[node.parentIndex])) return;

    float morphStart = (node.lodLevel > 0u) ? (GetLodRange(node.lodLevel - 1u) * 0.65) : 1e6;
    float morphEnd   = (node.lodLevel > 0u) ? (GetLodRange(node.lodLevel - 1u) * 0.96) : 2e6;

    TerrainPatchInstance inst;
    inst.minXZ      = node.minXZ;
    inst.sizeXZ     = node.sizeXZ;
    inst.lodLevel   = (float)node.lodLevel;
    inst.morphStart = morphStart;
    inst.morphEnd   = morphEnd;
    inst.pad        = 0.0;

    // Emit to shadow stream (unfrustumed cut covers sun cascades around camera)
    uint shSlot = 0u;
    gIndirectArgs.InterlockedAdd(24u, 1u, shSlot);
    if (shSlot < kMaxTerrainPatches)
    {
        gOutShadowPatches[shSlot] = inst;
        uint dummy;
        gStatsBuf.InterlockedAdd(4u, 1u, dummy);
    }

    // 6-plane world-space frustum cull
    float3 bMin = float3(node.minXZ.x, node.minY - 0.6, node.minXZ.y);
    float3 bMax = float3(node.minXZ.x + node.sizeXZ.x, node.maxY + 0.6, node.minXZ.y + node.sizeXZ.y);

    if (gLodRanges1.w > 0.5)
    {
        [unroll]
        for (int p = 0; p < 6; ++p)
        {
            float4 pl = gFrustumPlanes[p];
            float3 posV = float3(
                (pl.x >= 0.0) ? bMax.x : bMin.x,
                (pl.y >= 0.0) ? bMax.y : bMin.y,
                (pl.z >= 0.0) ? bMax.z : bMin.z);
            if (dot(pl.xyz, posV) + pl.w < 0.0)
            {
                uint dummy;
                gStatsBuf.InterlockedAdd(8u, 1u, dummy);
                return;
            }
        }
    }

    // Previous-frame 5-mip Hi-Z conservative occlusion test
    if (gHizParams.z > 0.5)
    {
        float2 uvMin = float2(1e9, 1e9);
        float2 uvMax = float2(-1e9, -1e9);
        float  boxMinZ = 1.0;
        bool   crossesNear = false;

        [unroll]
        for (int c = 0; c < 8; ++c)
        {
            float3 corner = float3(
                ((c & 1) != 0) ? bMax.x : bMin.x,
                ((c & 2) != 0) ? bMax.y : bMin.y,
                ((c & 4) != 0) ? bMax.z : bMin.z);
            float4 clip = mul(float4(corner, 1.0), gPrevViewProj);
            if (clip.w <= 0.25)
            {
                crossesNear = true;
                break;
            }
            float3 ndc = clip.xyz / clip.w;
            float2 uv  = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
            uvMin   = min(uvMin, uv);
            uvMax   = max(uvMax, uv);
            boxMinZ = min(boxMinZ, ndc.z);
        }

        // Conservative silhouette-motion padding for single-pass prev-frame Hi-Z
        const float uvPad = 0.015;
        uvMin -= uvPad;
        uvMax += uvPad;

        if (!crossesNear && boxMinZ > 0.0 &&
            uvMin.x >= 0.01 && uvMax.x <= 0.99 &&
            uvMin.y >= 0.01 && uvMax.y <= 0.99)
        {
            float rectW   = (uvMax.x - uvMin.x) * gHizParams.x;
            float rectH   = (uvMax.y - uvMin.y) * gHizParams.y;
            float maxSpan = max(max(rectW, rectH), 1.0);
            uint  mip     = min((uint)ceil(log2(maxSpan)), 4u);

            uint  mipW = max(1u, (uint)(gHizParams.x + 0.5) >> mip);
            uint  mipH = max(1u, (uint)(gHizParams.y + 0.5) >> mip);
            uint2 c0   = uint2(floor(uvMin * float2(float(mipW), float(mipH))));
            uint2 c1   = uint2(floor(uvMax * float2(float(mipW), float(mipH))));

            // Strict 2x2 coverage guard: only cull when the 4 corner taps cover the entire footprint
            if ((c1.x - c0.x) <= 1u && (c1.y - c0.y) <= 1u)
            {
                float hz0 = SampleHiZMip(mip, uint2(c0.x, c0.y));
                float hz1 = SampleHiZMip(mip, uint2(c1.x, c0.y));
                float hz2 = SampleHiZMip(mip, uint2(c0.x, c1.y));
                float hz3 = SampleHiZMip(mip, uint2(c1.x, c1.y));
                float hiZMax = max(max(hz0, hz1), max(hz2, hz3));

                if (boxMinZ > hiZMax + gHizParams.w)
                {
                    uint dummy;
                    gStatsBuf.InterlockedAdd(12u, 1u, dummy);
                    return;
                }
            }
        }
    }

    uint visSlot = 0u;
    gIndirectArgs.InterlockedAdd(4u, 1u, visSlot);
    if (visSlot < kMaxTerrainPatches)
    {
        gOutVisiblePatches[visSlot] = inst;
        uint dummy;
        gStatsBuf.InterlockedAdd(0u, 1u, dummy);
    }
}
