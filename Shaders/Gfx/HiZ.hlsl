// =====================================================================================
// Hi-Z depth pyramid (reversed-Z => each texel keeps the MIN = farthest depth below it).
// Dispatched once per mip. Odd source sizes fold the extra row/column into the last
// texel so the pyramid stays conservative for occlusion culling.
// push: [1] source index (depth SRV for mip 0, else previous mip UAV)
//       [2] destination mip UAV
//       [3],[4] source width/height   [5],[6] destination width/height
//       [7] 1 if the source is a UAV (previous pyramid mip), 0 if it is the depth SRV
// =====================================================================================
#include "GfxBindless.hlsli"

float LoadSource(uint2 p)
{
    if (PushU(7) != 0)
    {
        RWTexture2D<float> src = ResourceDescriptorHeap[PushU(1)];
        return src[p];
    }
    Texture2D<float> depth = ResourceDescriptorHeap[PushU(1)];
    return depth.Load(int3(p, 0));
}

[numthreads(8, 8, 1)]
void BuildHiZCS(uint2 id : SV_DispatchThreadID)
{
    const uint2 srcSize = uint2(PushU(3), PushU(4));
    const uint2 dstSize = uint2(PushU(5), PushU(6));
    if (any(id >= dstSize)) return;

    uint2 extent = uint2(2, 2);
    if ((srcSize.x & 1) != 0 && id.x == dstSize.x - 1) extent.x = 3;
    if ((srcSize.y & 1) != 0 && id.y == dstSize.y - 1) extent.y = 3;

    const uint2 base = id * 2;
    float farthest = 1.0;
    for (uint y = 0; y < extent.y; ++y)
    {
        for (uint x = 0; x < extent.x; ++x)
        {
            const uint2 p = min(base + uint2(x, y), srcSize - 1);
            farthest = min(farthest, LoadSource(p));
        }
    }

    RWTexture2D<float> dst = ResourceDescriptorHeap[PushU(2)];
    dst[id] = farthest;
}
