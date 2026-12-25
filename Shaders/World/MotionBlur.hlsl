// =====================================================================================
// T14.3 — Per-object + camera motion blur (SM 6.6 bindless compute).
// Ported from v15 Shaders/MotionBlur.hlsl and upgraded to:
//   * Reversed-Z infinite-far depth (d = near / z, sky d == 0)
//   * Separate camera vs per-object velocity scaling + physical shutter-angle control
//   * Half-resolution 12-tap IGN-jittered gather + full-resolution depth-aware reconstruction
//
// References:
//   * McGuire et al., "A Reconstruction Filter for Plausible Motion Blur", I3D 2012
//   * Guertin, McGuire, Nowrouzezahrai, "A Fast and Stable Feature-Aware Motion Blur Filter", HPG 2014
//
// Passes:
//   1) MotionPrepTileMaxCS : half-res color + closest-depth tuned velocity radius (output px) + 16x16 tile max
//   2) MotionNeighborMaxCS : 3x3 tile neighborhood dilation
//   3) MotionGatherHalfCS  : 12-tap (6 symmetric pairs) IGN-jittered depth-aware gather at half resolution
//   4) MotionReconstructCS : full-resolution joint-bilateral depth-aware reconstruction
// =====================================================================================
#include "WorldShared.hlsli"

static const float kSkyLinearZ = 60000.0;  // fits comfortably inside FP16 (max 65504)
static const float kMinBlurRadiusPx = 0.375;  // half-radius threshold (0.75 px full streak)

float3 SanitizeColorMb(float3 c)
{
    return (any(isnan(c)) || any(isinf(c))) ? 0.0 : max(c, 0.0);
}

float LinearDepthMb(float d)
{
    return (d > 0.0) ? min(g_View.cameraForward.w / max(d, 1e-7), kSkyLinearZ) : kSkyLinearZ;
}

// Positive linear view depth (closer = smaller z):
// returns 1 when zb is in front of (or equal to) za (zb <= za), 0 when zb is behind za.
float SoftDepthCompareMb(float za, float zb)
{
    return saturate(1.0 - (zb - za) / max(0.05 * min(za, zb), 0.12));
}

float ConeMb(float distPx, float radiusPx)
{
    if (radiusPx < 0.25) return 0.0;
    return saturate(1.0 - distPx / radiusPx);
}

float CylinderMb(float distPx, float radiusPx)
{
    if (radiusPx < 0.25) return 0.0;
    return 1.0 - smoothstep(0.95 * radiusPx, 1.05 * radiusPx, distPx);
}

// Separates camera and per-object motion from the engine's unjittered UV velocity (prevUv - curUv)
// and returns the half-streak blur radius vector in output pixels, clamped to maxRadiusPx.
float2 ComputeBlurRadiusPx(int2 rpx, float depth, float2 rawVel, float2 outSize, float camMul, float objMul, float maxRadiusPx)
{
    float2 velUv;
    if (depth <= 0.0)
    {
        // Sky velocity is purely camera rotation (no object motion).
        velUv = rawVel * camMul;
    }
    else if (abs(camMul - objMul) < 1e-4)
    {
        // Fast path when camera and object scales match: cam * s + (raw - cam) * s == raw * s.
        velUv = rawVel * camMul;
    }
    else
    {
        // Reconstruct world position at the exact render-res pixel where `depth` was rasterized.
        const float2 renderUv = (float2(rpx) + 0.5) * g_View.invViewport;
        const float2 ndc = float2(renderUv.x * 2.0 - 1.0, 1.0 - renderUv.y * 2.0);
        const float4 wpH = mul(float4(ndc, depth, 1.0), g_View.invViewProj);
        const float3 worldPos = wpH.xyz / max(wpH.w, 1e-9);
        const float4 curClip  = mul(float4(worldPos, 1.0), g_View.viewProjNoJitter);
        const float4 prevClip = mul(float4(worldPos, 1.0), g_View.prevViewProj);
        const float2 camVel   = (prevClip.xy / max(prevClip.w, 1e-5) - curClip.xy / max(curClip.w, 1e-5)) * float2(0.5, -0.5);
        const float2 objVel   = rawVel - camVel;
        velUv = camVel * camMul + objVel * objMul;
    }

    // Half-streak radius in output pixels (total symmetric streak spans [-radius, +radius]).
    float2 radiusPx = velUv * outSize * 0.5;
    if (any(isnan(radiusPx)) || any(isinf(radiusPx))) return 0.0;
    const float lenSq = dot(radiusPx, radiusPx);
    if (lenSq > maxRadiusPx * maxRadiusPx)
    {
        radiusPx *= maxRadiusPx * rsqrt(lenSq);
    }
    return radiusPx;
}

// =====================================================================================
// Pass 1: Half-res prep + 16x16 output-pixel (8x8 half-res) tile max reduction.
// Dispatched with (tileW, tileH, 1) groups of [8, 8, 1] threads.
// push: [1] color SRV (outW x outH)   [2] depth SRV (renderW x renderH)
//       [3] velocity SRV (renderW x renderH)
//       [4] halfColor UAV (hw x hh, R11G11B10F)
//       [5] halfVelDepth UAV (hw x hh, RGBA16F: xy = radiusPx, z = linearZ, w = radiusLen)
//       [6] tileMax UAV (tileW x tileH, RG16F)
//       [7] outW  [8] outH  [9] hw  [10] hh
//       [11] camMul (cameraScale * shutterScale)
//       [12] objMul (objectScale * shutterScale)
//       [13] maxRadiusPx
// =====================================================================================
groupshared float2 s_TileVel[64];

[numthreads(8, 8, 1)]
void MotionPrepTileMaxCS(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint outW = PushU(7), outH = PushU(8);
    const uint hw   = PushU(9), hh   = PushU(10);
    const uint2 hpx = gid.xy * 8u + gtid.xy;
    const bool inBounds = (hpx.x < hw && hpx.y < hh);

    float2 radiusPx = 0.0;
    if (inBounds)
    {
        Texture2D<float4> colorTex = ResourceDescriptorHeap[PushU(1)];
        Texture2D<float>  depthTex = ResourceDescriptorHeap[PushU(2)];
        Texture2D<float2> velTex   = ResourceDescriptorHeap[PushU(3)];
        RWTexture2D<float3> outHalfColor    = ResourceDescriptorHeap[PushU(4)];
        RWTexture2D<float4> outHalfVelDepth = ResourceDescriptorHeap[PushU(5)];

        const float2 outSize    = float2(outW, outH);
        const float2 invOutSize = rcp(outSize);
        const float2 uvCenter   = min((float2(hpx) * 2.0 + 1.0) * invOutSize, 1.0 - 0.5 * invOutSize);
        const float3 avgColor   = SanitizeColorMb(colorTex.SampleLevel(g_LinearClamp, uvCenter, 0).rgb);

        // Closest depth (largest reversed-Z) in the 2x2 output block so moving foreground
        // silhouettes are never lost when downsampling to half resolution.
        const int2 maxRPx = int2(g_View.viewport) - 1;
        int2  bestRPx   = 0;
        float bestDepth = -1.0;
        [unroll]
        for (uint oy = 0u; oy < 2u; ++oy)
        {
            [unroll]
            for (uint ox = 0u; ox < 2u; ++ox)
            {
                const uint2 opx = min(hpx * 2u + uint2(ox, oy), uint2(outW - 1u, outH - 1u));
                const int2  rpx = clamp(int2((float2(opx) + 0.5) * invOutSize * g_View.viewport), int2(0, 0), maxRPx);
                const float d   = depthTex.Load(int3(rpx, 0));
                if (d > bestDepth)
                {
                    bestDepth = d;
                    bestRPx   = rpx;
                }
            }
        }

        const float2 rawVel = velTex.Load(int3(bestRPx, 0));
        radiusPx = ComputeBlurRadiusPx(bestRPx, bestDepth, rawVel, outSize, PushF(11), PushF(12), PushF(13));
        const float linearZ = LinearDepthMb(bestDepth);
        const float radiusLen = length(radiusPx);

        outHalfColor[hpx]    = avgColor;
        outHalfVelDepth[hpx] = float4(radiusPx, linearZ, radiusLen);
    }

    const uint flat = gtid.y * 8u + gtid.x;
    s_TileVel[flat] = radiusPx;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = 32u; stride > 0u; stride >>= 1u)
    {
        if (flat < stride)
        {
            const float2 a = s_TileVel[flat];
            const float2 b = s_TileVel[flat + stride];
            if (dot(b, b) > dot(a, a)) s_TileVel[flat] = b;
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (flat == 0u)
    {
        RWTexture2D<float2> outTileMax = ResourceDescriptorHeap[PushU(6)];
        outTileMax[gid.xy] = s_TileVel[0];
    }
}

// =====================================================================================
// Pass 2: 3x3 neighborhood dilation of tile max velocity.
// push: [1] tileMax SRV  [2] neighborMax UAV  [3] tileW  [4] tileH
// =====================================================================================
[numthreads(8, 8, 1)]
void MotionNeighborMaxCS(uint3 dtid : SV_DispatchThreadID)
{
    const int tileW = int(PushU(3)), tileH = int(PushU(4));
    if (int(dtid.x) >= tileW || int(dtid.y) >= tileH) return;

    Texture2D<float2>   tileMaxIn   = ResourceDescriptorHeap[PushU(1)];
    RWTexture2D<float2> outNeighbor = ResourceDescriptorHeap[PushU(2)];

    float2 bestVel   = 0.0;
    float  bestLenSq = 0.0;
    [unroll]
    for (int oy = -1; oy <= 1; ++oy)
    {
        [unroll]
        for (int ox = -1; ox <= 1; ++ox)
        {
            const int2 tc = clamp(int2(dtid.xy) + int2(ox, oy), int2(0, 0), int2(tileW - 1, tileH - 1));
            const float2 v = tileMaxIn.Load(int3(tc, 0));
            const float lSq = dot(v, v);
            if (lSq > bestLenSq)
            {
                bestLenSq = lSq;
                bestVel   = v;
            }
        }
    }
    outNeighbor[dtid.xy] = bestVel;
}

// =====================================================================================
// Pass 3: Half-resolution 12-tap IGN-jittered depth-aware gather.
// Outputs (tapAvgColor.rgb, blurAlpha) so full-res reconstruction blends
// `lerp(fullResCenter, tapAvgColor, blurAlpha)` — preserving full-res sharpness on
// stationary pixels and backgrounds while smoothly compositing blurred movers.
// push: [1] halfColor SRV  [2] halfVelDepth SRV  [3] neighborMax SRV  [4] halfBlur UAV
//       [5] hw  [6] hh  [7] tileW  [8] tileH
// =====================================================================================
[numthreads(8, 8, 1)]
void MotionGatherHalfCS(uint3 dtid : SV_DispatchThreadID)
{
    const uint hw = PushU(5), hh = PushU(6);
    if (dtid.x >= hw || dtid.y >= hh) return;

    Texture2D<float3>   halfColor    = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float4>   halfVelDepth = ResourceDescriptorHeap[PushU(2)];
    Texture2D<float2>   neighborMax  = ResourceDescriptorHeap[PushU(3)];
    RWTexture2D<float4> outHalfBlur  = ResourceDescriptorHeap[PushU(4)];

    const uint2 tileCoord = min(dtid.xy / 8u, uint2(PushU(7) - 1u, PushU(8) - 1u));
    const float2 domVelR  = neighborMax.Load(int3(tileCoord, 0));
    const float  domR     = length(domVelR);

    const float3 centerCol = halfColor.Load(int3(dtid.xy, 0));
    if (domR < kMinBlurRadiusPx)
    {
        outHalfBlur[dtid.xy] = float4(centerCol, 0.0);
        return;
    }

    const float4 centerVD = halfVelDepth.Load(int3(dtid.xy, 0));
    const float2 velCR    = centerVD.xy;
    const float  zC       = centerVD.z;
    const float  speedCR  = centerVD.w;

    const float ign = frac(52.9829189 * frac(dot(float2(dtid.xy) + float(g_View.frameIndex & 255u) * 5.588238, float2(0.06711056, 0.00583715))));
    const float centerWeight = 1.0 / max(speedCR, 0.5);
    const int2  maxHPx = int2(hw - 1u, hh - 1u);

    float3 tapColSum    = 0.0;
    float  tapWeightSum = 0.0;

    static const int kPairs = 6;  // 12 taps total (6 symmetric pairs)
    const bool useLocal = (speedCR > 0.75);
    [unroll]
    for (int i = 0; i < kPairs; ++i)
    {
        const bool   localPair = useLocal && ((i & 1) != 0);
        const float2 stepVelR  = localPair ? velCR : domVelR;
        const float  stepR     = localPair ? speedCR : domR;
        const float  quadScale = localPair ? (stepR / max(domR, 0.5)) : 1.0;

        const float s      = (float(i) + ign) / float(kPairs);
        const float distPx = s * stepR;

        [unroll]
        for (int dir = -1; dir <= 1; dir += 2)
        {
            // Output-pixel offset -> half-res texel offset (* 0.5).
            const float2 offsetHalfPx = stepVelR * (float(dir) * s * 0.5);
            const int2   spx = clamp(int2(floor(float2(dtid.xy) + 0.5 + offsetHalfPx)), int2(0, 0), maxHPx);

            const float4 svd     = halfVelDepth.Load(int3(spx, 0));
            const float  zS      = svd.z;
            const float  speedSR = svd.w;

            const float fg = SoftDepthCompareMb(zC, zS);  // 1 when sample is in front of center
            const float bg = SoftDepthCompareMb(zS, zC);  // 1 when center is in front of sample

            const float wSample = (fg * ConeMb(distPx, speedSR)
                                +  bg * ConeMb(distPx, speedCR)
                                +  CylinderMb(distPx, speedSR) * CylinderMb(distPx, speedCR) * 2.0) * quadScale;

            if (wSample > 1e-5)
            {
                const float3 tapCol = halfColor.Load(int3(spx, 0));
                tapColSum    += tapCol * wSample;
                tapWeightSum += wSample;
            }
        }
    }

    if (tapWeightSum > 1e-5)
    {
        const float3 tapAvg = tapColSum / tapWeightSum;
        float alpha = tapWeightSum / (centerWeight + tapWeightSum);
        alpha *= smoothstep(kMinBlurRadiusPx, kMinBlurRadiusPx * 2.0, domR);
        outHalfBlur[dtid.xy] = float4(SanitizeColorMb(tapAvg), saturate(alpha));
    }
    else
    {
        outHalfBlur[dtid.xy] = float4(centerCol, 0.0);
    }
}

// =====================================================================================
// Pass 4: Full-resolution joint-bilateral depth-aware reconstruction.
// push: [1] fullColor SRV  [2] depth SRV (renderW x renderH)
//       [3] halfBlur SRV   [4] halfVelDepth SRV  [5] neighborMax SRV  [6] outColor UAV
//       [7] outW  [8] outH  [9] hw  [10] hh  [11] tileW  [12] tileH
// =====================================================================================
[numthreads(8, 8, 1)]
void MotionReconstructCS(uint3 dtid : SV_DispatchThreadID)
{
    const uint outW = PushU(7), outH = PushU(8);
    if (dtid.x >= outW || dtid.y >= outH) return;

    Texture2D<float4>   fullColor   = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float2>   neighborMax = ResourceDescriptorHeap[PushU(5)];
    RWTexture2D<float4> outColor    = ResourceDescriptorHeap[PushU(6)];

    const float4 centerFull = fullColor.Load(int3(dtid.xy, 0));
    const uint2  tileCoord  = min(dtid.xy / 16u, uint2(PushU(11) - 1u, PushU(12) - 1u));
    const float2 domVelR    = neighborMax.Load(int3(tileCoord, 0));
    if (dot(domVelR, domVelR) < kMinBlurRadiusPx * kMinBlurRadiusPx)
    {
        outColor[dtid.xy] = centerFull;
        return;
    }

    Texture2D<float>  depthTex     = ResourceDescriptorHeap[PushU(2)];
    Texture2D<float4> halfBlur     = ResourceDescriptorHeap[PushU(3)];
    Texture2D<float4> halfVelDepth = ResourceDescriptorHeap[PushU(4)];

    const float2 uv = (float2(dtid.xy) + 0.5) / float2(outW, outH);
    const int2 rpx = clamp(int2(uv * g_View.viewport), int2(0, 0), int2(g_View.viewport) - 1);
    const float zFull = LinearDepthMb(depthTex.Load(int3(rpx, 0)));

    // 2x2 half-res footprint centered at (px + 0.5) * 0.5 - 0.5.
    const float2 hCoord = float2(dtid.xy) * 0.5 - 0.25;
    const int2   h0     = int2(floor(hCoord));
    const float2 f      = frac(hCoord);
    const int2   maxHPx = int2(PushU(9) - 1u, PushU(10) - 1u);

    const float wBilin[4] = { (1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y };
    const int2  offs[4]   = { int2(0, 0), int2(1, 0), int2(0, 1), int2(1, 1) };

    float4 sumBlur = 0.0;
    float  wSum    = 0.0;
    float  bestZDiff = 1e9;
    float4 bestBlur  = 0.0;

    [unroll]
    for (int k = 0; k < 4; ++k)
    {
        const int2   hc    = clamp(h0 + offs[k], int2(0, 0), maxHPx);
        const float  zHalf = halfVelDepth.Load(int3(hc, 0)).z;
        const float4 hb    = halfBlur.Load(int3(hc, 0));

        const float zDiff  = abs(zFull - zHalf) / max(min(zFull, zHalf), 0.1);
        const float wDepth = exp(-zDiff * 12.0);
        const float w      = wBilin[k] * wDepth;
        sumBlur += hb * w;
        wSum    += w;

        if (zDiff < bestZDiff)
        {
            bestZDiff = zDiff;
            bestBlur  = hb;
        }
    }

    float4 upsampled;
    if (wSum > 1e-4)
    {
        upsampled = sumBlur / wSum;
    }
    else if (bestZDiff < 0.25)
    {
        upsampled = bestBlur;
    }
    else
    {
        // Thin depth outlier with no matching half-res neighbor: keep crisp full-res color.
        outColor[dtid.xy] = centerFull;
        return;
    }

    const float3 finalRgb = lerp(SanitizeColorMb(centerFull.rgb), upsampled.rgb, saturate(upsampled.a));
    outColor[dtid.xy] = float4(SanitizeColorMb(finalRgb), centerFull.a);
}
