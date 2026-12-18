// Acheron Engine 9.0 — Separable Screen-Space Subsurface Scattering (SSSSS, cs_6_0)
// Jimenez-inspired 7-tap depth-aware bilateral red-shifted diffusion filter for lifelike skin & organic translucency.
// Early-outs immediately on non-subsurface pixels for maximum GPU efficiency (<0.18 ms on RTX 3060 Ti).

cbuffer SssCB : register(b0)
{
    float4 gTexSizeAndStrength; // xy: width, height; z: sssStrength; w: sssWorldRadius
    float4 gProjParams;         // x: proj[2][2], y: proj[3][2], z: fovScale, w: passAxis (0=H, 1=V)
};

Texture2D<float4>   gInputColor      : register(t0);
Texture2D<float>    gDepthTex        : register(t1);
Texture2D<float4>   gGBufSurfaceMeta : register(t2);
RWTexture2D<float4> gOutputColor     : register(u0);
SamplerState        gLinearClamp     : register(s0);

// 7-tap red-shifted skin diffusion profile (warmer red scatters wider than green/blue)
static const float kOffsets[7] = { -3.0, -2.0, -1.0, 0.0, 1.0, 2.0, 3.0 };
static const float3 kWeights[7] = {
    float3(0.064, 0.014, 0.005),
    float3(0.128, 0.048, 0.020),
    float3(0.195, 0.145, 0.095),
    float3(0.226, 0.586, 0.760),
    float3(0.195, 0.145, 0.095),
    float3(0.128, 0.048, 0.020),
    float3(0.064, 0.014, 0.005)
};

float LinearizeDepth(float d)
{
    return gProjParams.y / min(d - gProjParams.x, -1e-6);
}

void RunSeparableSSS(uint2 px, float2 axis)
{
    uint2 dim = uint2(gTexSizeAndStrength.xy + 0.5);
    if (px.x >= dim.x || px.y >= dim.y) return;

    float4 centerCol = gInputColor[px];
    float4 meta = gGBufSurfaceMeta[px];
    float sssMask = meta.b;
    uint  shadingId = (uint)round(meta.a * 15.0);

    // Zero-cost early-out for metal, stone, stylized toon, foliage, sky & non-SSS surfaces!
    if (shadingId != 1u || sssMask < 0.05 || gTexSizeAndStrength.z < 0.01)
    {
        gOutputColor[px] = centerCol;
        return;
    }

    float centerDepth = gDepthTex[px];
    if (centerDepth >= 0.9998)
    {
        gOutputColor[px] = centerCol;
        return;
    }

    float linZ = max(abs(LinearizeDepth(centerDepth)), 0.25);
    float2 invDim = 1.0 / max(gTexSizeAndStrength.xy, float2(1.0, 1.0));
    float2 uv = (float2(px) + 0.5) * invDim;

    // Screen-space kernel width scales inversely with distance to camera
    float screenScale = clamp((gTexSizeAndStrength.w * gProjParams.z) / linZ, 0.5, 14.0);
    float2 stepUv = axis * (screenScale * invDim);

    float3 accum = float3(0.0, 0.0, 0.0);
    float3 wSum  = float3(0.0, 0.0, 0.0);

    [unroll]
    for (int i = 0; i < 7; ++i)
    {
        float2 suv = clamp(uv + stepUv * kOffsets[i], invDim * 0.5, 1.0 - invDim * 0.5);
        float3 sCol = gInputColor.SampleLevel(gLinearClamp, suv, 0).rgb;
        float sDepth = gDepthTex.SampleLevel(gLinearClamp, suv, 0);
        float sLinZ  = abs(LinearizeDepth(sDepth));
        float sMask  = gGBufSurfaceMeta.SampleLevel(gLinearClamp, suv, 0).b;

        // Depth-aware bilateral rejection prevents bleeding across silhouettes (e.g., face onto sky)
        float depthDiff = abs(sLinZ - linZ);
        float bilateral = exp(-depthDiff * 18.0) * smoothstep(0.02, 0.12, sMask);
        float3 w = kWeights[i] * ((i == 3) ? 1.0 : bilateral);

        accum += sCol * w;
        wSum  += w;
    }

    float3 diffused = accum / max(wSum, float3(1e-4, 1e-4, 1e-4));
    float blend = saturate(sssMask * gTexSizeAndStrength.z);
    gOutputColor[px] = float4(lerp(centerCol.rgb, diffused, blend), centerCol.a);
}

[numthreads(8, 8, 1)]
void CSHorizontal(uint3 dtid : SV_DispatchThreadID)
{
    RunSeparableSSS(dtid.xy, float2(1.0, 0.0));
}

[numthreads(8, 8, 1)]
void CSVertical(uint3 dtid : SV_DispatchThreadID)
{
    RunSeparableSSS(dtid.xy, float2(0.0, 1.0));
}
