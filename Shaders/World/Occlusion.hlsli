#ifndef ACHERON_WORLD_OCCLUSION_HLSLI
#define ACHERON_WORLD_OCCLUSION_HLSLI
#include "WorldShared.hlsli"

// Conservative Hi-Z test of a world-space sphere. Returns true when it is certainly hidden.
bool SphereOccluded(float3 center, float radius, Texture2D<float> hzb, uint mipCount)
{
    const float3 vc = mul(float4(center, 1.0), g_View.view).xyz;
    if (vc.z - radius < g_View.cameraForward.w) return false;  // touches the near plane

    float2 mn = 1e9, mx = -1e9;
    float nearest = 0.0;  // reversed-Z: larger = closer
    [unroll]
    for (uint c = 0; c < 8; ++c)
    {
        const float3 p = center + float3((c & 1) ? radius : -radius, (c & 2) ? radius : -radius, (c & 4) ? radius : -radius);
        const float4 clip = mul(float4(p, 1.0), g_View.viewProjNoJitter);
        const float3 ndc = clip.xyz / clip.w;
        mn = min(mn, ndc.xy);
        mx = max(mx, ndc.xy);
        nearest = max(nearest, ndc.z);
    }
    const float2 size = g_View.viewport;
    float2 pxMin = (float2(mn.x, -mx.y) * 0.5 + 0.5) * size - 1.0;  // 1 px margin for jitter
    float2 pxMax = (float2(mx.x, -mn.y) * 0.5 + 0.5) * size + 1.0;
    if (any(pxMax < 0.0) || any(pxMin > size)) return false;      // frustum test owns this case
    pxMin = clamp(pxMin, 0.0, size - 1.0);
    pxMax = clamp(pxMax, 0.0, size - 1.0);

    const float2 extent = max(pxMax - pxMin, 1.0);
    const uint level = min(uint(ceil(log2(max(extent.x, extent.y)))), mipCount - 1);
    uint w, h, levels;
    hzb.GetDimensions(level, w, h, levels);
    const int2 last = int2(w, h) - 1;
    const int2 a = min(int2(pxMin) >> level, last);
    const int2 b = min(int2(pxMax) >> level, last);
    const float far = min(min(hzb.Load(int3(a, level)), hzb.Load(int3(b.x, a.y, level))),
                          min(hzb.Load(int3(a.x, b.y, level)), hzb.Load(int3(b, level))));
    return nearest < far;
}

#endif
