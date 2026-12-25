// T15.4: which tiles may be shaded at quarter rate (CoarseShading.hlsl, Meshlet.hlsl).
#ifndef COARSE_SHADING_HLSLI
#define COARSE_SHADING_HLSLI
#include "WorldShared.hlsli"

// The highest contrast of the tiles a tile of this frame came from.
float ContrastBefore(Texture2D<float> contrast, float2 tile, int reach)
{
    int2 size;
    contrast.GetDimensions(size.x, size.y);
    const int2 from = int2(floor(tile - 0.5)) - reach;
    float most = 0.0;
    for (int y = 0; y < 2 + 2 * reach; ++y)
        for (int x = 0; x < 2 + 2 * reach; ++x)
            most = max(most, contrast[clamp(from + int2(x, y), 0, size - 1)]);
    return most;
}

// Where a pixel of this frame was in the last one (as if nothing but the camera moved), in pixels.
float2 PixelBefore(float2 pixel, float depth, float2 size)
{
    const float2 ndc = float2(pixel.x / size.x * 2.0 - 1.0, 1.0 - pixel.y / size.y * 2.0);
    const float4 p = mul(float4(ndc, max(depth, 1e-6), 1.0), g_View.invViewProj);
    const float4 clip = mul(float4(p.xyz / p.w, 1.0), g_View.prevViewProj);
    if (clip.w <= 0.0) return -1.0e6;
    return float2(clip.x / clip.w * 0.5 + 0.5, 0.5 - clip.y / clip.w * 0.5) * size;
}

// Motion blurs what the eye sees: up to twice the contrast is allowed from 8 pixels per frame on.
float AllowedContrast(float base, float2 moved) { return base * (1.0 + saturate(length(moved) / 8.0)); }
#endif
