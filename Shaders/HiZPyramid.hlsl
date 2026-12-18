// Acheron Engine 11.0 — Hierarchical Max-Z Depth Pyramid Generator (cs_6_0)
// Downsamples scene D32F depth into a 5-mip conservative MAX-depth pyramid for
// single-pass GPU occlusion culling in GpuCullIndirect.hlsl.

cbuffer HiZCB : register(b0)
{
    uint4 gDims; // x: srcWidth, y: srcHeight, z: dstWidth, w: dstHeight
};

Texture2D<float>    gSrcDepth : register(t0);
RWTexture2D<float>  gDstMip   : register(u0);

[numthreads(8, 8, 1)]
void CSBuildMip0(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gDims.z || dtid.y >= gDims.w) return;
    uint2 sc = uint2(
        min(dtid.x * 2u, max(1u, gDims.x) - 1u),
        min(dtid.y * 2u, max(1u, gDims.y) - 1u));
    uint2 sc1 = uint2(min(sc.x + 1u, max(1u, gDims.x) - 1u), min(sc.y + 1u, max(1u, gDims.y) - 1u));

    float d0 = gSrcDepth.Load(int3(sc.x,  sc.y,  0));
    float d1 = gSrcDepth.Load(int3(sc1.x, sc.y,  0));
    float d2 = gSrcDepth.Load(int3(sc.x,  sc1.y, 0));
    float d3 = gSrcDepth.Load(int3(sc1.x, sc1.y, 0));
    float maxD = max(max(d0, d1), max(d2, d3));
    gDstMip[dtid.xy] = maxD;
}

[numthreads(8, 8, 1)]
void CSDownsample(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= gDims.z || dtid.y >= gDims.w) return;
    uint maxSX = max(1u, gDims.x) - 1u;
    uint maxSY = max(1u, gDims.y) - 1u;
    uint2 sc   = uint2(min(dtid.x * 2u, maxSX), min(dtid.y * 2u, maxSY));
    uint2 sc1  = uint2(min(sc.x + 1u, maxSX), min(sc.y + 1u, maxSY));

    float d0 = gSrcDepth.Load(int3(sc.x,  sc.y,  0));
    float d1 = gSrcDepth.Load(int3(sc1.x, sc.y,  0));
    float d2 = gSrcDepth.Load(int3(sc.x,  sc1.y, 0));
    float d3 = gSrcDepth.Load(int3(sc1.x, sc1.y, 0));
    float maxD = max(max(d0, d1), max(d2, d3));

    // Conservative extra border tap when parent mip dimension is odd
    if ((gDims.x & 1u) != 0u || (gDims.y & 1u) != 0u)
    {
        uint2 sc2 = uint2(min(sc.x + 2u, maxSX), min(sc.y + 2u, maxSY));
        float d4 = gSrcDepth.Load(int3(sc2.x, sc.y,  0));
        float d5 = gSrcDepth.Load(int3(sc.x,  sc2.y, 0));
        float d6 = gSrcDepth.Load(int3(sc2.x, sc2.y, 0));
        maxD = max(maxD, max(d4, max(d5, d6)));
    }

    gDstMip[dtid.xy] = maxD;
}
