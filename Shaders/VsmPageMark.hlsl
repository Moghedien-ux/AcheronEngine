// Acheron Engine 26.0 — Multi-Clipmap VSM Depth-Buffer Page-Mark Compute (cs_6_0)
// Clears the 1,024-entry virtual shadow page mark buffer and marks visible shadow pages
// across 4 toroidal clipmaps from the full-resolution scene depth buffer.

#include "Common.hlsli"

cbuffer VsmMarkCB : register(b2)
{
    row_major float4x4 gVsmClipmapVP[4];
    float4 gVsmParams;            // x: enable, y: pagesPerAxis (16), z: atlasPagesPerAxis (16), w: pageTexels (128)
    float4 gVsmClipmapTexelWorld; // world texel size per clipmap 0..3
    int4   gVsmToroidalOrigin[4]; // x: originPageX, y: originPageY, z: screenW (in [0]), w: screenH (in [0])
    uint4  gVsmMarkMeta;          // x: frameIndex, y: totalPages (1024), z: unused, w: unused
};

Texture2D<float>    gDepthTex   : register(t0);
RWByteAddressBuffer gVsmMarkBuf : register(u0);

[numthreads(64, 1, 1)]
void CSVsmMarkClear(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x < gVsmMarkMeta.y)
    {
        gVsmMarkBuf.Store(tid.x * 4u, 0u);
    }
}

void MarkClipmapPage(uint clipIdx, float3 worldPos, out float outEdgeDist, out bool outHit)
{
    outHit = false;
    outEdgeDist = 0.0;

    float4 lp = mul(float4(worldPos, 1.0), gVsmClipmapVP[clipIdx]);
    float3 proj = lp.xyz / max(abs(lp.w), 1e-5);
    float2 luv = float2(proj.x * 0.5 + 0.5, 0.5 - proj.y * 0.5);
    if (luv.x <= 0.002 || luv.x >= 0.998 || luv.y <= 0.002 || luv.y >= 0.998 || proj.z <= 0.0 || proj.z >= 1.0)
        return;

    const uint lx = min((uint)(luv.x * 16.0), 15u);
    const uint ly = min((uint)(luv.y * 16.0), 15u);
    const uint torX = (uint)((gVsmToroidalOrigin[clipIdx].x + int(lx)) & 15);
    const uint torY = (uint)((gVsmToroidalOrigin[clipIdx].y + int(ly)) & 15);
    const uint pageIdx = clipIdx * 256u + torY * 16u + torX;
    uint dummy;
    gVsmMarkBuf.InterlockedOr(pageIdx * 4u, 1u, dummy);

    outEdgeDist = min(min(luv.x, 1.0 - luv.x), min(luv.y, 1.0 - luv.y));
    outHit = true;
}

[numthreads(8, 8, 1)]
void CSVsmPageMark(uint3 tid : SV_DispatchThreadID)
{
    const uint w = (uint)gVsmToroidalOrigin[0].z;
    const uint h = (uint)gVsmToroidalOrigin[0].w;
    if (w == 0u || h == 0u) return;

    const uint px = tid.x * 4u + (gVsmMarkMeta.x & 3u);
    const uint py = tid.y * 4u + ((gVsmMarkMeta.x >> 2u) & 3u);
    if (px >= w || py >= h) return;

    const float depth = gDepthTex.Load(int3(px, py, 0));
    if (depth >= 0.99999) return;

    const float2 uv = (float2((float)px, (float)py) + 0.5) / float2((float)w, (float)h);
    const float4 ndc = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0);
    const float4 wp4 = mul(ndc, gInvViewProj);
    const float3 worldPos = wp4.xyz / max(abs(wp4.w), 1e-5) * (wp4.w >= 0.0 ? 1.0 : -1.0);

    [unroll]
    for (uint c = 0u; c < 4u; ++c)
    {
        float edgeDist = 0.0;
        bool hit = false;
        MarkClipmapPage(c, worldPos, edgeDist, hit);
        if (hit)
        {
            if (edgeDist < 0.08 && c < 3u)
            {
                float dummyEdge;
                bool dummyHit;
                MarkClipmapPage(c + 1u, worldPos, dummyEdge, dummyHit);
            }
            break;
        }
    }
}
