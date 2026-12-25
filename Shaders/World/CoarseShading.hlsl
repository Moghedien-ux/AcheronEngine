// T15.4: adaptive shading. Where last frame's picture is calm, one pixel in four is shaded.
//   ShadingContrastCS : contrast of every 8x8 tile of last frame's upscaled picture
//   ShadingTilesCS    : (Meshlet.hlsl) sorts this frame's tiles into two lists: full rate and quarter rate (ResolveCS there)
//   ShadingRateCS     : the same decision as a hardware shading rate image, for the passes that rasterize
// After "Adaptive shading" (Yang et al., "Visually Lossless Content and Motion Adaptive Shading in Games", 2019): the
// error of shading at half resolution grows with the contrast between neighbouring pixels, compared with the brightness.
#include "CoarseShading.hlsli"

groupshared uint s_Max[4];    // contrast is reduced as sortable bits: positive floats keep their order as uints

// push: [1] last frame's picture SRV (output size)  [2] contrast UAV (one texel per tile)  [3] render width  [4] render height
// A group looks at 2x2 tiles, at 16 places in each: the four pixels there against each other.
[numthreads(8, 8, 1)]
void ShadingContrastCS(uint3 id : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID, uint gi : SV_GroupIndex)
{
    if (gi < 4) s_Max[gi] = 0;
    GroupMemoryBarrierWithGroupSync();
    Texture2D<float4> picture = ResourceDescriptorHeap[PushU(1)];
    const float2 uv = (float2(id.xy) * 2.0 + 1.0) / float2(PushU(3), PushU(4));
    const float4 luma = picture.GatherRed(g_LinearClamp, uv) * 0.2126 + picture.GatherGreen(g_LinearClamp, uv) * 0.7152 + picture.GatherBlue(g_LinearClamp, uv) * 0.0722;
    // Neighbours along the rows and columns (gather order: bottom left, bottom right, top right, top left), compared with their mean.
    const float4 next = luma.yzwx;
    const float4 step = 2.0 * abs(luma - next) / max(luma + next, 1e-4);
    const float most = max(max(step.x, step.y), max(step.z, step.w));
    InterlockedMax(s_Max[(tid.y >> 2) * 2 + (tid.x >> 2)], asuint(max(most, 0.0)));
    GroupMemoryBarrierWithGroupSync();
    if (gi >= 4) return;
    const uint2 tile = gid.xy * 2u + uint2(gi & 1u, gi >> 1);
    RWTexture2D<float> contrast = ResourceDescriptorHeap[PushU(2)];
    if (all(tile * 8u < uint2(PushU(3), PushU(4)))) contrast[tile] = min(asfloat(s_Max[gi]), 100.0);
}

// push: [1] dispatch arguments UAV  [2] list UAV
[numthreads(1, 1, 1)]
void ShadingTilesResetCS()
{
    RWByteAddressBuffer args = ResourceDescriptorHeap[PushU(1)];
    RWByteAddressBuffer list = ResourceDescriptorHeap[PushU(2)];
    args.Store3(0, uint3(0, 1, 1));
    args.Store3(12, uint3(0, 1, 1));
    list.Store4(0, 0u);
}

// push: [1] contrast SRV  [2] rate image UAV  [3] pixels per texel of the rate image  [4] allowed contrast
[numthreads(8, 8, 1)]
void ShadingRateCS(uint3 id : SV_DispatchThreadID)
{
    RWTexture2D<uint> image = ResourceDescriptorHeap[PushU(2)];
    uint2 size;
    image.GetDimensions(size.x, size.y);
    if (any(id.xy >= size)) return;
    Texture2D<float> contrast = ResourceDescriptorHeap[PushU(1)];
    // Without the depth of what will be drawn: turned with the camera, as something far away, and a tile more on every side.
    const float2 centre = (float2(id.xy) + 0.5) * float(PushU(3));
    const float2 before = PixelBefore(centre, 0.0, g_View.viewport);
    const bool inside = all(before > 0.0) && all(before < g_View.viewport);
    image[id.xy] = inside && ContrastBefore(contrast, before / 8.0, 1) < AllowedContrast(PushF(4), before - centre) ? 0x5u : 0x0u;  // 2x2 or 1x1
}
