// Acheron Engine 12.0 — Virtual Shadow Map Page Request Compute (cs_6_0)
// A caster's light-space rect requests every overlapping shadow page; the
// overlapping page coords are appended to a buffer via an atomic counter,
// mirroring the GPU VSM request pass that feeds the CPU page allocator.

cbuffer VsmCB : register(b0)
{
    float4 gRect;   // u0, v0, u1, v1 in normalized light space
    uint4  gTiles;  // tilesX, tilesY, unused, unused
};

RWByteAddressBuffer gPageOut : register(u0); // 3 uints per page: tileX, tileY, level
RWByteAddressBuffer gCounter : register(u1); // atomic page counter at offset 0

[numthreads(8, 8, 1)]
void CSMain(uint3 tid : SV_DispatchThreadID)
{
    const uint tilesX = gTiles.x;
    const uint tilesY = gTiles.y;
    if (tid.x >= tilesX || tid.y >= tilesY) return;

    const float u = (float(tid.x) + 0.5f) / float(tilesX);
    const float v = (float(tid.y) + 0.5f) / float(tilesY);
    if (u < gRect.x || u > gRect.z || v < gRect.y || v > gRect.w) return;

    uint idx;
    gCounter.InterlockedAdd(0u, 1u, idx);
    gPageOut.Store(idx * 12u + 0u, tid.x);
    gPageOut.Store(idx * 12u + 4u, tid.y);
    gPageOut.Store(idx * 12u + 8u, 0u);
}