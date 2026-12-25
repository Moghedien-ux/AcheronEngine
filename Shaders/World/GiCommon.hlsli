#ifndef ACHERON_GI_COMMON_HLSLI
#define ACHERON_GI_COMMON_HLSLI
// =====================================================================================
// T9.6 helpers shared by the short-range GI trace (Ssgi.hlsl) and the denoiser (Denoise.hlsl).
// Half-res texel q covers the full-res 2x2 block at 2q and stands for its pixel 2q + 1.
// Positions are world space relative to the camera.
//   guide:  xy octahedral world normal, z view depth (m, 0 = sky), w 1 = screen radiance valid
//   motion: xy previous uv - current uv, z view depth in the previous frame, w 1 = the object itself moved
// =====================================================================================
#include "WorldShared.hlsli"

float GiLuma(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }

int2 GiFullPixel(int2 q)
{
    return min(q * 2 + 1, int2(g_View.viewport) - 1);
}

float GiViewZ(float d)
{
    return g_View.cameraForward.w / max(d, 1e-7);  // reversed-Z, infinite far
}

// World-space ray through a full-res pixel position with view depth 1.
float3 GiRay(float2 pixel)
{
    const float2 ndc = pixel * g_View.invViewport * float2(2.0, -2.0) + float2(-1.0, 1.0) - g_View.jitter.xy;
    return mul((float3x3)g_View.view, float3(ndc / g_View.jitter.zw, 1.0));
}

float3 GiPosition(int2 q, float z)
{
    return GiRay(float2(GiFullPixel(q)) + 0.5) * z;
}

#endif
