// Acheron Engine 12.0 — Virtual Texture Feedback (cs_6_0)
// Reads per-texel virtual-tile feedback (tileX, tileY) and appends the
// (textureId, mip, tileX, tileY) page requests the streaming system consumes.

cbuffer VtFbCB : register(b0)
{
    uint4 gParams; // feedbackCount, textureId, mip, unused
};

StructuredBuffer<uint2> gFeedback : register(t0); // tileX, tileY per feedback entry
RWByteAddressBuffer     gPageOut  : register(u0); // 4 uints per page request
RWByteAddressBuffer     gCounter  : register(u1); // atomic request counter at offset 0

[numthreads(64, 1, 1)]
void CSMain(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= gParams.x) return;

    const uint2 tile = gFeedback[tid.x];
    uint idx;
    gCounter.InterlockedAdd(0u, 1u, idx);
    gPageOut.Store(idx * 16u + 0u, gParams.y); // textureId
    gPageOut.Store(idx * 16u + 4u, gParams.z); // mip
    gPageOut.Store(idx * 16u + 8u, tile.x);    // tileX
    gPageOut.Store(idx * 16u + 12u, tile.y);   // tileY
}