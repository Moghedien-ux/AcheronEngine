// =====================================================================================
// T14.4 — Physical Bokeh Depth of Field (SM 6.6 bindless compute).
// Ported from v15 Shaders/BokehDof.hlsl (thin-lens optics, foreground protection,
// cat's-eye vignetting, anamorphic squeeze) and upgraded to Jimenez 2014 style:
//   * Reversed-Z infinite-far exact linear CoC: CoC(d) = d * slope + bias (sky d==0 -> +bias)
//   * Premultiplied separate near/far fields + premultiplied CoC at half & quarter resolution
//     (hardware bilinear everywhere with zero silhouette halos, zero tile seams, zero dot gaps)
//   * 16x16 tile min/max CoC reduction + 3x3 (normal) / 5x5 (cinematic) dilation
//   * Concentric hexagonal-lattice gather (37 taps normal / 61 taps cinematic) with
//     N-blade polygonal diaphragm shaping (default 6 = hexagon), rotation, anamorphic
//     squeeze and corner cat's-eye optical vignetting
//   * Bokeh-preserving 3x3 tent post-filter + full-res front-to-back composite (near bleeds
//     smoothly over the in-focus area; zero halos around in-focus silhouettes)
//
// References:
//   * Jimenez, "Next Generation Post Processing in Call of Duty: Advanced Warfare", SIGGRAPH 2014
//   * Potmesil & Chakravarty, "A Lens and Aperture Camera Model for Synthetic Image Generation", SIGGRAPH 1981
// =====================================================================================
#include "WorldShared.hlsli"

static const float kPi    = 3.14159265;
static const float kTwoPi = 6.28318530;
static const float kMinActiveCoCHalf = 0.20;  // 0.40 full-res px

float3 SanitizeDof(float3 c)
{
    if (any(isnan(c)) || any(isinf(c))) return 0.0;
    c = max(c, 0.0);
    // Soft-cap extreme fireflies while keeping bright HDR highlights (3..48) vivid for bokeh discs.
    const float peak = max(c.r, max(c.g, c.b));
    if (peak > 48.0) c *= (48.0 / peak);
    return c;
}

float ComputeSignedCoC(float reversedZDepth, float slope, float bias, float maxRadius)
{
    // Infinite-far reversed-Z: d = near / z (sky: d == 0 -> coc = +bias, exact infinity limit).
    return clamp(reversedZDepth * slope + bias, -maxRadius, maxRadius);
}

// Polar radius multiplier for a regular N-blade diaphragm (inscribed in unit circle, vertex = 1).
float PolygonRadius(float angle, uint blades, float rotRad)
{
    const float sector = kTwoPi / float(blades);
    const float halfS  = sector * 0.5;
    float a = angle - rotRad + halfS;
    a = a - sector * floor(a / sector) - halfS;
    return cos(halfS) / max(cos(a), 0.25);
}

// Bounded, temporally smooth perceptual weight so bright HDR specular/emissive highlights form
// vivid hexagonal bokeh discs without shifting uniform-background energy or flickering.
float BokehHighlightWeight(float3 rgb)
{
    const float luma = dot(rgb, float3(0.2126, 0.7152, 0.0722));
    return 1.0 + 2.0 * smoothstep(0.8, 6.0, luma);
}

// =====================================================================================
// Pass 1: Half-res premultiplied near/far downsample + premultiplied CoC + 16x16 tile min/max.
// Dispatched with (tileW, tileH, 1) groups of [8, 8, 1] threads.
// push: [1] fullColor SRV  [2] depth SRV (render-res)
//       [3] halfFar UAV  (RGBA16F: rgb = farColor * farMask, a = farMask)
//       [4] halfNear UAV (RGBA16F: rgb = nearColor * nearMask, a = nearMask)
//       [5] halfCoC UAV  (RG16F: x = farCoC * farMask, y = nearCoC * nearMask)
//       [6] tileMinMax UAV (RGBA16F: x=minFar, y=maxFar, z=maxNear, w=minNear)
//       [7] packedOutDims (outW | outH<<16)   [8] packedHalfDims (hw | hh<<16)
//       [9] cocSlopeHalf  [10] cocBiasHalf    [11] maxRadiusHalf
// =====================================================================================
groupshared float4 s_TileCoC[64];

[numthreads(8, 8, 1)]
void DofPrepTileCS(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID)
{
    const uint  outW = PushU(7) & 0xFFFFu, outH = PushU(7) >> 16u;
    const uint  hw   = PushU(8) & 0xFFFFu, hh   = PushU(8) >> 16u;
    const float cocSlopeHalf  = PushF(9);
    const float cocBiasHalf   = PushF(10);
    const float maxRadiusHalf = PushF(11);

    const uint2 hpx = gid.xy * 8u + gtid.xy;
    const bool  inBounds = (hpx.x < hw && hpx.y < hh);

    float4 localMinMax = float4(maxRadiusHalf, 0.0, 0.0, maxRadiusHalf);

    if (inBounds)
    {
        Texture2D<float4>   fullColor = ResourceDescriptorHeap[PushU(1)];
        Texture2D<float>    depthTex  = ResourceDescriptorHeap[PushU(2)];
        RWTexture2D<float4> outFar    = ResourceDescriptorHeap[PushU(3)];
        RWTexture2D<float4> outNear   = ResourceDescriptorHeap[PushU(4)];
        RWTexture2D<float2> outCoC    = ResourceDescriptorHeap[PushU(5)];

        const float2 invOutSize = rcp(float2(outW, outH));
        const int2   maxRPx     = int2(g_View.viewport) - 1;

        float3 farColSum  = 0.0;
        float  farCocSum  = 0.0;
        float  farMaskSum = 0.0;
        float  farMin     = maxRadiusHalf;
        float  farMax     = 0.0;

        float3 nearColSum  = 0.0;
        float  nearCocSum  = 0.0;
        float  nearMaskSum = 0.0;
        float  nearMin     = maxRadiusHalf;
        float  nearMax     = 0.0;

        [unroll]
        for (uint oy = 0u; oy < 2u; ++oy)
        {
            [unroll]
            for (uint ox = 0u; ox < 2u; ++ox)
            {
                const uint2  opx = min(hpx * 2u + uint2(ox, oy), uint2(outW - 1u, outH - 1u));
                const int2   rpx = clamp(int2((float2(opx) + 0.5) * invOutSize * g_View.viewport), int2(0, 0), maxRPx);
                const float  d   = depthTex.Load(int3(rpx, 0));
                const float3 col = SanitizeDof(fullColor.Load(int3(opx, 0)).rgb);

                const float coc   = ComputeSignedCoC(d, cocSlopeHalf, cocBiasHalf, maxRadiusHalf);
                const float farR  = max(coc, 0.0);
                const float nearR = max(-coc, 0.0);

                farMin  = min(farMin, farR);
                farMax  = max(farMax, farR);
                nearMin = min(nearMin, nearR);
                nearMax = max(nearMax, nearR);

                // Only pixels genuinely behind the focus plane enter halfFar (zero foreground bleed).
                const float fM = smoothstep(0.10, 0.75, farR);
                farColSum  += col  * fM;
                farCocSum  += farR * fM;
                farMaskSum += fM;

                // Near-field pixels enter halfNear.
                const float nM = smoothstep(0.10, 0.75, nearR);
                nearColSum  += col   * nM;
                nearCocSum  += nearR * nM;
                nearMaskSum += nM;
            }
        }

        // Premultiplied 2x2 averages: exact energy conservation and zero silhouette darkening under bilinear filtering.
        outFar[hpx]  = float4(farColSum  * 0.25, farMaskSum  * 0.25);
        outNear[hpx] = float4(nearColSum * 0.25, nearMaskSum * 0.25);
        outCoC[hpx]  = float2(farCocSum  * 0.25, nearCocSum  * 0.25);

        localMinMax = float4(farMin, farMax, nearMax, nearMin);
    }

    const uint flat = gtid.y * 8u + gtid.x;
    s_TileCoC[flat] = localMinMax;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = 32u; stride > 0u; stride >>= 1u)
    {
        if (flat < stride)
        {
            const float4 a = s_TileCoC[flat];
            const float4 b = s_TileCoC[flat + stride];
            s_TileCoC[flat] = float4(min(a.x, b.x), max(a.y, b.y), max(a.z, b.z), min(a.w, b.w));
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (flat == 0u)
    {
        RWTexture2D<float4> outTile = ResourceDescriptorHeap[PushU(6)];
        outTile[gid.xy] = s_TileCoC[0];
    }
}

// =====================================================================================
// Pass 2: Tile min/max CoC dilation (3x3 for normal <= 16 full px, 5x5 for cinematic <= 32 full px).
// push: [1] tileMinMax SRV  [2] tileDilated UAV  [3] tileW  [4] tileH  [5] dilateRadius (1 or 2)
// =====================================================================================
[numthreads(8, 8, 1)]
void DofTileDilateCS(uint3 dtid : SV_DispatchThreadID)
{
    const int tileW = int(PushU(3)), tileH = int(PushU(4));
    if (int(dtid.x) >= tileW || int(dtid.y) >= tileH) return;

    Texture2D<float4>   tileIn  = ResourceDescriptorHeap[PushU(1)];
    RWTexture2D<float4> tileOut = ResourceDescriptorHeap[PushU(2)];
    const int R = int(PushU(5));

    float4 acc = tileIn.Load(int3(dtid.xy, 0));
    for (int oy = -R; oy <= R; ++oy)
    {
        for (int ox = -R; ox <= R; ++ox)
        {
            const int2 c = clamp(int2(dtid.xy) + int2(ox, oy), int2(0, 0), int2(tileW - 1, tileH - 1));
            const float4 t = tileIn.Load(int3(c, 0));
            acc.x = min(acc.x, t.x);
            acc.y = max(acc.y, t.y);
            acc.z = max(acc.z, t.z);
            acc.w = min(acc.w, t.w);
        }
    }
    tileOut[dtid.xy] = acc;
}

// =====================================================================================
// Pass 3: Premultiplied quarter-resolution box downsample of halfFar, halfNear and halfCoC.
// Because inputs are already premultiplied by coverage mask, a plain 2x2 average is exact
// and energy-conserving even right across sharp foreground silhouettes!
// push: [1] halfFar SRV  [2] halfNear SRV  [3] halfCoC SRV
//       [4] quarterFar UAV  [5] quarterNear UAV  [6] quarterCoC UAV
//       [7] packedHalfDims (hw | hh<<16)  [8] packedQuarterDims (qw | qh<<16)
// =====================================================================================
[numthreads(8, 8, 1)]
void DofDownsampleQuarterCS(uint3 dtid : SV_DispatchThreadID)
{
    const uint hw = PushU(7) & 0xFFFFu, hh = PushU(7) >> 16u;
    const uint qw = PushU(8) & 0xFFFFu, qh = PushU(8) >> 16u;
    if (dtid.x >= qw || dtid.y >= qh) return;

    Texture2D<float4>   halfFar     = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float4>   halfNear    = ResourceDescriptorHeap[PushU(2)];
    Texture2D<float2>   halfCoC     = ResourceDescriptorHeap[PushU(3)];
    RWTexture2D<float4> quarterFar  = ResourceDescriptorHeap[PushU(4)];
    RWTexture2D<float4> quarterNear = ResourceDescriptorHeap[PushU(5)];
    RWTexture2D<float2> quarterCoC  = ResourceDescriptorHeap[PushU(6)];

    float4 farSum  = 0.0;
    float4 nearSum = 0.0;
    float2 cocSum  = 0.0;

    [unroll]
    for (uint oy = 0u; oy < 2u; ++oy)
    {
        [unroll]
        for (uint ox = 0u; ox < 2u; ++ox)
        {
            const uint2 hp = min(dtid.xy * 2u + uint2(ox, oy), uint2(hw - 1u, hh - 1u));
            farSum  += halfFar.Load(int3(hp, 0));
            nearSum += halfNear.Load(int3(hp, 0));
            cocSum  += halfCoC.Load(int3(hp, 0));
        }
    }

    quarterFar[dtid.xy]  = farSum  * 0.25;
    quarterNear[dtid.xy] = nearSum * 0.25;
    quarterCoC[dtid.xy]  = cocSum  * 0.25;
}

// =====================================================================================
// Pass 4: Half-resolution separated near & far bokeh gather on a concentric hex lattice.
// Always uses hardware bilinear on premultiplied half/quarter layers: zero tile seams,
// zero silhouette halos, solid gap-free hexagonal bokeh discs.
// push: [1] halfFar SRV     [2] halfNear SRV    [3] halfCoC SRV
//       [4] quarterFar SRV  [5] quarterNear SRV [6] quarterCoC SRV
//       [7] tileDilated SRV [8] gatherFar UAV   [9] gatherNear UAV
//       [10] packedDims (hw | hh<<16)           [11] packedTiles (tileW | tileH<<16)
//       [12] packedOptics (numRings | bladeCount<<8)
//       [13] bladeRotationRad   [14] invAnamorphic   [15] catsEyeStrength
// =====================================================================================
float4 SamplePremul4(Texture2D<float4> halfTex, Texture2D<float4> quarterTex, float2 uv, float mipBlend)
{
    if (mipBlend <= 0.001) return halfTex.SampleLevel(g_LinearClamp, uv, 0);
    if (mipBlend >= 0.999) return quarterTex.SampleLevel(g_LinearClamp, uv, 0);
    return lerp(halfTex.SampleLevel(g_LinearClamp, uv, 0), quarterTex.SampleLevel(g_LinearClamp, uv, 0), mipBlend);
}

float2 SamplePremul2(Texture2D<float2> halfTex, Texture2D<float2> quarterTex, float2 uv, float mipBlend)
{
    if (mipBlend <= 0.001) return halfTex.SampleLevel(g_LinearClamp, uv, 0);
    if (mipBlend >= 0.999) return quarterTex.SampleLevel(g_LinearClamp, uv, 0);
    return lerp(halfTex.SampleLevel(g_LinearClamp, uv, 0), quarterTex.SampleLevel(g_LinearClamp, uv, 0), mipBlend);
}

[numthreads(8, 8, 1)]
void DofGatherCS(uint3 dtid : SV_DispatchThreadID)
{
    const uint hw = PushU(10) & 0xFFFFu;
    const uint hh = PushU(10) >> 16u;
    if (dtid.x >= hw || dtid.y >= hh) return;

    const uint tileW = PushU(11) & 0xFFFFu;
    const uint tileH = PushU(11) >> 16u;
    const uint2 tileCoord = min(dtid.xy / 8u, uint2(tileW - 1u, tileH - 1u));

    Texture2D<float4>   tileDilated = ResourceDescriptorHeap[PushU(7)];
    RWTexture2D<float4> outFar      = ResourceDescriptorHeap[PushU(8)];
    RWTexture2D<float4> outNear     = ResourceDescriptorHeap[PushU(9)];

    const float4 tileInfo    = tileDilated.Load(int3(tileCoord, 0));
    const float  tileMinFar  = tileInfo.x;
    const float  tileMaxFar  = tileInfo.y;
    const float  tileMaxNear = tileInfo.z;

    if (tileMaxFar < kMinActiveCoCHalf && tileMaxNear < kMinActiveCoCHalf)
    {
        outFar[dtid.xy]  = 0.0;
        outNear[dtid.xy] = 0.0;
        return;
    }

    Texture2D<float4> halfFar     = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float4> halfNear    = ResourceDescriptorHeap[PushU(2)];
    Texture2D<float2> halfCoC     = ResourceDescriptorHeap[PushU(3)];
    Texture2D<float4> quarterFar  = ResourceDescriptorHeap[PushU(4)];
    Texture2D<float4> quarterNear = ResourceDescriptorHeap[PushU(5)];
    Texture2D<float2> quarterCoC  = ResourceDescriptorHeap[PushU(6)];

    const uint  numRings      = clamp(PushU(12) & 0xFFu, 2u, 4u);
    const uint  bladeCount    = (PushU(12) >> 8u) & 0xFFu;
    const float bladeRotRad   = PushF(13);
    const float invAnamorphic = PushF(14);
    const float catsEyeStr    = PushF(15);

    const float2 invHalfSize = rcp(float2(hw, hh));
    const float2 uv          = (float2(dtid.xy) + 0.5) * invHalfSize;
    const float2 uvMin       = 0.5 * invHalfSize;
    const float2 uvMax       = 1.0 - uvMin;

    // Cat's-eye optical pupil offset vector toward the screen edge (v15 optics).
    const float2 centeredUv = uv - 0.5;
    const float  edgeDist   = length(centeredUv);
    const float2 radialDir  = (edgeDist > 1e-4) ? (centeredUv / edgeDist) : float2(0.0, 0.0);
    const float2 catsEyeOff = radialDir * (edgeDist * catsEyeStr * 0.95);

    // Precompute the 6 rotated unit hexagon vertices (1 sincos per thread, 0 trig in inner loops).
    float s0, c0;
    sincos(bladeRotRad, s0, c0);
    static const float kCos60 = 0.5;
    static const float kSin60 = 0.86602540;
    float2 hexV[6];
    hexV[0] = float2(c0, s0);
    hexV[1] = float2(c0 * kCos60 - s0 * kSin60, s0 * kCos60 + c0 * kSin60);
    hexV[2] = float2(-c0 * kCos60 - s0 * kSin60, -s0 * kCos60 + c0 * kSin60);
    hexV[3] = -hexV[0];
    hexV[4] = -hexV[1];
    hexV[5] = -hexV[2];

    const float invRings = rcp(float(numRings));
    const float2 centerCoCPremul = halfCoC.Load(int3(dtid.xy, 0));

    // ---- 1. Far-field gather ------------------------------------------------------------
    float4 farResult = 0.0;
    if (tileMaxFar >= kMinActiveCoCHalf)
    {
        const float4 centerFar = halfFar.Load(int3(dtid.xy, 0));
        if (centerFar.a > 0.01)
        {
            const float  centerR     = centerCoCPremul.x / centerFar.a;
            const float3 centerCol   = centerFar.rgb / centerFar.a;
            const float  tapSpacing  = centerR * invRings;
            const float  mipBlend    = saturate((tapSpacing - 0.85) / 0.85);
            // Fast path on uniform background/sky tiles: skip CoC texture fetches & occlusion checks.
            const bool   uniformFar  = (tileMinFar > 0.75) && ((tileMaxFar - tileMinFar) < 0.75);

            const float cw = BokehHighlightWeight(centerCol);
            float3 farAcc  = centerFar.rgb * cw;
            float  farWSum = centerFar.a   * cw;

            for (uint k = 1u; k <= numRings; ++k)
            {
                const float ringFrac = float(k) * invRings;
                const float tapR     = ringFrac * centerR;
                const float invK     = rcp(float(k));

                [unroll]
                for (uint e = 0u; e < 6u; ++e)
                {
                    const float2 v0 = hexV[e];
                    const float2 v1 = hexV[(e + 1u) % 6u];
                    for (uint j = 0u; j < k; ++j)
                    {
                        float2 p = lerp(v0, v1, float(j) * invK) * ringFrac;

                        if (bladeCount != 6u)
                        {
                            const float  lenP = max(length(p), 1e-6);
                            const float2 dir  = p / lenP;
                            if (bladeCount < 3u)
                                p = dir * ringFrac;
                            else
                                p = dir * (ringFrac * PolygonRadius(atan2(dir.y, dir.x), bladeCount, bladeRotRad));
                        }

                        const float catsEyeW = (catsEyeStr > 0.001)
                            ? (1.0 - smoothstep(0.85, 1.15, length(p + catsEyeOff)))
                            : 1.0;
                        if (catsEyeW <= 0.01) continue;

                        const float2 pOpt = float2(p.x * invAnamorphic, p.y);
                        const float2 suv  = clamp(uv + pOpt * (centerR * invHalfSize), uvMin, uvMax);
                        const float4 s    = SamplePremul4(halfFar, quarterFar, suv, mipBlend);
                        if (s.a <= 0.005) continue;

                        float occW = 1.0;
                        if (!uniformFar)
                        {
                            const float sCoC = SamplePremul2(halfCoC, quarterCoC, suv, mipBlend).x / s.a;
                            if (sCoC < centerR)
                            {
                                occW = saturate((sCoC - tapR) * 1.5 + 0.5) * saturate(sCoC / max(centerR, 0.01));
                            }
                        }

                        const float3 sCol = s.rgb / s.a;
                        const float  w    = occW * catsEyeW * BokehHighlightWeight(sCol);
                        // Premultiplied accumulation: s.rgb already includes s.a coverage!
                        farAcc  += s.rgb * w;
                        farWSum += s.a   * w;
                    }
                }
            }

            if (farWSum > 1e-4)
            {
                farResult = float4(SanitizeDof(farAcc / farWSum), centerFar.a);
            }
        }
    }
    outFar[dtid.xy] = farResult;

    // ---- 2. Near-field gather (bleeds smoothly over in-focus area!) ---------------------
    float4 nearResult = 0.0;
    if (tileMaxNear >= kMinActiveCoCHalf)
    {
        const float  Rnear      = tileMaxNear;
        const float  tapSpacing = Rnear * invRings;
        const float  mipBlend   = saturate((tapSpacing - 0.85) / 0.85);
        const float4 centerNear = halfNear.Load(int3(dtid.xy, 0));

        float3 nearAcc      = 0.0;
        float  nearWSum     = 0.0;
        float  nearAlphaAcc = 0.0;
        float  totalValid   = 1.0;

        if (centerNear.a > 0.01)
        {
            const float  cCoC   = centerCoCPremul.y / centerNear.a;
            const float3 cCol   = centerNear.rgb / centerNear.a;
            const float  cArea  = clamp((Rnear / max(cCoC, 1.0)) * (Rnear / max(cCoC, 1.0)), 1.0, 16.0);
            const float  alphaW = centerNear.a * cArea;
            const float  colW   = alphaW * BokehHighlightWeight(cCol);
            nearAcc      += cCol * colW;
            nearWSum     += colW;
            nearAlphaAcc += alphaW;
        }

        for (uint k = 1u; k <= numRings; ++k)
        {
            const float ringFrac = float(k) * invRings;
            const float tapR     = ringFrac * Rnear;
            const float invK     = rcp(float(k));

            [unroll]
            for (uint e = 0u; e < 6u; ++e)
            {
                const float2 v0 = hexV[e];
                const float2 v1 = hexV[(e + 1u) % 6u];
                for (uint j = 0u; j < k; ++j)
                {
                    float2 p = lerp(v0, v1, float(j) * invK) * ringFrac;
                    if (bladeCount != 6u)
                    {
                        const float  lenP = max(length(p), 1e-6);
                        const float2 dir  = p / lenP;
                        if (bladeCount < 3u)
                            p = dir * ringFrac;
                        else
                            p = dir * (ringFrac * PolygonRadius(atan2(dir.y, dir.x), bladeCount, bladeRotRad));
                    }

                    const float catsEyeW = (catsEyeStr > 0.001)
                        ? (1.0 - smoothstep(0.85, 1.15, length(p + catsEyeOff)))
                        : 1.0;
                    totalValid += catsEyeW;
                    if (catsEyeW <= 0.01) continue;

                    const float2 pOpt = float2(p.x * invAnamorphic, p.y);
                    const float2 suv  = clamp(uv + pOpt * (Rnear * invHalfSize), uvMin, uvMax);
                    const float4 s    = SamplePremul4(halfNear, quarterNear, suv, mipBlend);
                    if (s.a <= 0.005) continue;

                    const float sCoC = SamplePremul2(halfCoC, quarterCoC, suv, mipBlend).y / s.a;
                    // Scatter-as-gather: tap S covers this pixel iff S's near CoC reaches across tapR.
                    // At tapR == sCoC coverage is 1.0 so a solid near object reaches exact alpha 1.0
                    // inside and smooth 0.5 across its silhouette (matching physical aperture area).
                    const float cov = saturate((sCoC - tapR) * 1.5 + 1.0);
                    if (cov <= 0.001) continue;

                    const float3 sCol      = s.rgb / s.a;
                    const float  areaScale = clamp((Rnear / max(sCoC, 1.0)) * (Rnear / max(sCoC, 1.0)), 1.0, 16.0);
                    const float  alphaW    = s.a * cov * catsEyeW * areaScale;
                    const float  colW      = alphaW * BokehHighlightWeight(sCol);
                    nearAcc      += sCol * colW;
                    nearWSum     += colW;
                    nearAlphaAcc += alphaW;
                }
            }
        }

        if (nearWSum > 1e-4)
        {
            const float nearAlpha = saturate(nearAlphaAcc / max(totalValid, 1.0));
            nearResult = float4(SanitizeDof(nearAcc / nearWSum), nearAlpha);
        }
    }
    outNear[dtid.xy] = nearResult;
}

// =====================================================================================
// Pass 5: Bokeh-preserving alpha-aware 3x3 tent post-filter at half resolution.
// Light center-weighted kernel keeps the 6 hexagonal edges crisp while smoothing any
// minor ring quantization and guaranteeing temporal stability under camera motion.
// push: [1] gatherFar SRV  [2] gatherNear SRV  [3] tileDilated SRV
//       [4] filteredFar UAV  [5] filteredNear UAV
//       [6] hw  [7] hh  [8] tileW  [9] tileH
// =====================================================================================
[numthreads(8, 8, 1)]
void DofPostFilterCS(uint3 dtid : SV_DispatchThreadID)
{
    const int hw = int(PushU(6)), hh = int(PushU(7));
    if (int(dtid.x) >= hw || int(dtid.y) >= hh) return;

    const uint tileW = PushU(8), tileH = PushU(9);
    const uint2 tileCoord = min(dtid.xy / 8u, uint2(tileW - 1u, tileH - 1u));

    Texture2D<float4>   tileDilated = ResourceDescriptorHeap[PushU(3)];
    RWTexture2D<float4> outFar      = ResourceDescriptorHeap[PushU(4)];
    RWTexture2D<float4> outNear     = ResourceDescriptorHeap[PushU(5)];

    const float4 tileInfo = tileDilated.Load(int3(tileCoord, 0));
    if (tileInfo.y < kMinActiveCoCHalf && tileInfo.z < kMinActiveCoCHalf)
    {
        outFar[dtid.xy]  = 0.0;
        outNear[dtid.xy] = 0.0;
        return;
    }

    Texture2D<float4> gatherFar  = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float4> gatherNear = ResourceDescriptorHeap[PushU(2)];

    // Center=4, cardinals=1, diagonals=0.5 (sum=10): preserves crisp hexagonal corners.
    static const float kW[3][3] = {
        { 0.5, 1.0, 0.5 },
        { 1.0, 4.0, 1.0 },
        { 0.5, 1.0, 0.5 }
    };

    float4 farOut = 0.0;
    if (tileInfo.y >= kMinActiveCoCHalf)
    {
        const float4 cFar = gatherFar.Load(int3(dtid.xy, 0));
        if (cFar.a > 0.005)
        {
            float3 colSum = 0.0;
            float  wSum   = 0.0;
            [unroll]
            for (int oy = -1; oy <= 1; ++oy)
            {
                [unroll]
                for (int ox = -1; ox <= 1; ++ox)
                {
                    const int2   p = clamp(int2(dtid.xy) + int2(ox, oy), int2(0, 0), int2(hw - 1, hh - 1));
                    const float4 s = gatherFar.Load(int3(p, 0));
                    if (s.a > 0.005)
                    {
                        const float w = kW[oy + 1][ox + 1] * s.a;
                        colSum += s.rgb * w;
                        wSum   += w;
                    }
                }
            }
            farOut = (wSum > 1e-4) ? float4(colSum / wSum, cFar.a) : cFar;
        }
    }
    outFar[dtid.xy] = farOut;

    float4 nearOut = 0.0;
    if (tileInfo.z >= kMinActiveCoCHalf)
    {
        float3 colSum   = 0.0;
        float  alphaSum = 0.0;
        float  colW     = 0.0;
        [unroll]
        for (int oy = -1; oy <= 1; ++oy)
        {
            [unroll]
            for (int ox = -1; ox <= 1; ++ox)
            {
                const int2   p  = clamp(int2(dtid.xy) + int2(ox, oy), int2(0, 0), int2(hw - 1, hh - 1));
                const float4 s  = gatherNear.Load(int3(p, 0));
                const float  tw = kW[oy + 1][ox + 1];
                colSum   += s.rgb * (tw * s.a);
                colW     += tw * s.a;
                alphaSum += tw * s.a;
            }
        }
        if (colW > 1e-4)
        {
            nearOut = float4(colSum / colW, saturate(alphaSum * 0.1));
        }
    }
    outNear[dtid.xy] = nearOut;
}

// =====================================================================================
// Pass 6: Full-resolution front-to-back composite (sharp -> far -> near over sharp/far).
// push: [1] fullColor SRV  [2] depth SRV (render-res)
//       [3] filteredFar SRV  [4] filteredNear SRV  [5] tileDilated SRV  [6] outColor UAV
//       [7] packedOutDims (outW | outH<<16)
//       [8] packedHalfDims (hw | hh<<16)
//       [9] packedTileDims (tileW | tileH<<16)
//       [10] cocSlopeFull  [11] cocBiasFull  [12] maxRadiusFull  [13] halfCoC SRV
// =====================================================================================
[numthreads(8, 8, 1)]
void DofCompositeCS(uint3 dtid : SV_DispatchThreadID)
{
    const uint outW = PushU(7) & 0xFFFFu;
    const uint outH = PushU(7) >> 16u;
    if (dtid.x >= outW || dtid.y >= outH) return;

    Texture2D<float4>   fullColor   = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float4>   tileDilated = ResourceDescriptorHeap[PushU(5)];
    RWTexture2D<float4> outColor    = ResourceDescriptorHeap[PushU(6)];

    const float4 centerFull = fullColor.Load(int3(dtid.xy, 0));
    const uint   tileW = PushU(9) & 0xFFFFu;
    const uint   tileH = PushU(9) >> 16u;
    const uint2  tileCoord = min(dtid.xy / 16u, uint2(tileW - 1u, tileH - 1u));
    const float4 tileInfo  = tileDilated.Load(int3(tileCoord, 0));

    if (tileInfo.y < kMinActiveCoCHalf && tileInfo.z < kMinActiveCoCHalf)
    {
        outColor[dtid.xy] = centerFull;
        return;
    }

    Texture2D<float>  depthTex     = ResourceDescriptorHeap[PushU(2)];
    Texture2D<float4> filteredFar  = ResourceDescriptorHeap[PushU(3)];
    Texture2D<float4> filteredNear = ResourceDescriptorHeap[PushU(4)];
    Texture2D<float2> halfCoC      = ResourceDescriptorHeap[PushU(13)];

    const uint hw = PushU(8) & 0xFFFFu;
    const uint hh = PushU(8) >> 16u;
    const float2 uv  = (float2(dtid.xy) + 0.5) / float2(outW, outH);
    const int2   maxRPx = int2(g_View.viewport) - 1;
    const int2   rpx = clamp(int2(uv * g_View.viewport), int2(0, 0), maxRPx);
    const float  d   = depthTex.Load(int3(rpx, 0));
    const float  cocFull = ComputeSignedCoC(d, PushF(10), PushF(11), PushF(12));

    // 2x2 half-res bilinear footprint centered at (px + 0.5) * 0.5 - 0.5.
    const float2 hCoord = float2(dtid.xy) * 0.5 - 0.25;
    const int2   h0     = int2(floor(hCoord));
    const float2 f      = frac(hCoord);
    const int2   maxHPx = int2(hw - 1u, hh - 1u);

    const float wBilin[4] = { (1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y };
    const int2  offs[4]   = { int2(0, 0), int2(1, 0), int2(0, 1), int2(1, 1) };

    float3 result = SanitizeDof(centerFull.rgb);

    // 1. Far field: alpha-gated 4-tap bilinear so sharp foreground texels (a==0) never create silhouette halos.
    if (cocFull > 0.25 && tileInfo.y >= kMinActiveCoCHalf)
    {
        float3 farSum = 0.0;
        float  farW   = 0.0;
        [unroll]
        for (int k = 0; k < 4; ++k)
        {
            const int2   hc = clamp(h0 + offs[k], int2(0, 0), maxHPx);
            const float4 fs = filteredFar.Load(int3(hc, 0));
            const float  w  = wBilin[k] * step(0.01, fs.a);
            farSum += fs.rgb * w;
            farW   += w;
        }
        if (farW > 1e-4)
        {
            const float3 farRgb   = farSum / farW;
            const float  farBlend = smoothstep(0.35, 2.0, cocFull);
            result = lerp(result, farRgb, farBlend);
        }
    }

    // 2. Near field: premultiplied 4-tap bilinear bleeds smoothly OVER both in-focus subjects and far background.
    //    Inside an out-of-focus near object where nearAlpha < 1 (the translucent silhouette border), we must NOT
    //    composite the blurred near layer over the sharp foreground pixel itself (which creates a 50% opacity step
    //    right on the geometric silhouette). Instead, extrapolate the occluded background from outside the edge.
    //    We dilate center depth by 1 render pixel (3x3 cross) to catch 1-px TAA-antialiased foreground silhouettes
    //    whose jittered single-frame depth landed on the background, compare true reversed-Z depth (so near-field
    //    background behind a clamped foreground still passes cleanly), and guard each background tap with bilinear
    //    halfCoC so no tap on a TAA foreground edge ever contaminates the extrapolated background.
    if (tileInfo.z >= kMinActiveCoCHalf)
    {
        float3 nearColSum   = 0.0;
        float  nearAlphaSum = 0.0;
        [unroll]
        for (int k = 0; k < 4; ++k)
        {
            const int2   hc = clamp(h0 + offs[k], int2(0, 0), maxHPx);
            const float4 ns = filteredNear.Load(int3(hc, 0));
            const float  wa = wBilin[k] * ns.a;
            nearColSum   += ns.rgb * wa;
            nearAlphaSum += wa;
        }
        if (nearAlphaSum > 1e-4)
        {
            const float3 nearRgb   = nearColSum / nearAlphaSum;
            const float  nearAlpha = saturate(nearAlphaSum);

            if (nearAlpha < 0.995)
            {
                // Smooth bilinear halfCoC footprint catches 1-2 px TAA foreground fringes with a
                // continuous ramp (no binary step across local AO/shadow gradients beside the edge).
                const float centerNearHalf    = halfCoC.SampleLevel(g_LinearClamp, uv, 0).y;
                const float effectiveNearFull = max(-cocFull, centerNearHalf * 2.0);
                const float nearStrength      = smoothstep(0.45, 3.5, effectiveNearFull);

                if (nearStrength > 1e-4)
                {
                    // Closest depth in a +-2 render-pixel cross matches the 4x4 halfCoC bilinear
                    // footprint so dClosest always sees the foreground occluder depth whenever
                    // centerNearHalf > 0 (preventing background self-rejection on the 2-px fringe).
                    float dClosest = d;
                    dClosest = max(dClosest, depthTex.Load(int3(clamp(rpx + int2(-1,  0), int2(0, 0), maxRPx), 0)));
                    dClosest = max(dClosest, depthTex.Load(int3(clamp(rpx + int2( 1,  0), int2(0, 0), maxRPx), 0)));
                    dClosest = max(dClosest, depthTex.Load(int3(clamp(rpx + int2( 0, -1), int2(0, 0), maxRPx), 0)));
                    dClosest = max(dClosest, depthTex.Load(int3(clamp(rpx + int2( 0,  1), int2(0, 0), maxRPx), 0)));
                    dClosest = max(dClosest, depthTex.Load(int3(clamp(rpx + int2(-2,  0), int2(0, 0), maxRPx), 0)));
                    dClosest = max(dClosest, depthTex.Load(int3(clamp(rpx + int2( 2,  0), int2(0, 0), maxRPx), 0)));
                    dClosest = max(dClosest, depthTex.Load(int3(clamp(rpx + int2( 0, -2), int2(0, 0), maxRPx), 0)));
                    dClosest = max(dClosest, depthTex.Load(int3(clamp(rpx + int2( 0,  2), int2(0, 0), maxRPx), 0)));
                    const float cocClosest = ComputeSignedCoC(dClosest, PushF(10), PushF(11), PushF(12));

                    const float searchR      = clamp(max(-cocClosest, effectiveNearFull), 2.0, PushF(12)) * 1.25;
                    const float2 invOutSize  = rcp(float2(outW, outH));
                    const int2   maxOutPx    = int2(outW - 1u, outH - 1u);

                    static const float kRingFrac[4] = { 0.22, 0.45, 0.72, 1.00 };
                    static const float kDirCos[8]   = { 1.0, 0.70710678, 0.0, -0.70710678, -1.0, -0.70710678, 0.0, 0.70710678 };
                    static const float kDirSin[8]   = { 0.0, 0.70710678, 1.0,  0.70710678,  0.0, -0.70710678, -1.0, -0.70710678 };
                    static const float kRotCos[8]   = { 0.92387953, 0.38268343, -0.38268343, -0.92387953, -0.92387953, -0.38268343, 0.38268343, 0.92387953 };
                    static const float kRotSin[8]   = { 0.38268343, 0.92387953,  0.92387953,  0.38268343, -0.38268343, -0.92387953, -0.92387953, -0.38268343 };

                    float3 bgSum  = 0.0;
                    float  bgWSum = 0.0;

                    [unroll]
                    for (uint r = 0u; r < 4u; ++r)
                    {
                        const float tapR  = max(3.5, searchR * kRingFrac[r]);
                        const float distW = rcp(tapR + 6.0);
                        [unroll]
                        for (uint dir = 0u; dir < 8u; ++dir)
                        {
                            const float2 dVec = ((r & 1u) == 0u)
                                ? float2(kDirCos[dir], kDirSin[dir])
                                : float2(kRotCos[dir], kRotSin[dir]);
                            const float2 spxf = clamp(float2(dtid.xy) + dVec * tapR, float2(0.0, 0.0), float2(maxOutPx));
                            const int2   spx  = int2(round(spxf));
                            const float2 suv  = (spxf + 0.5) * invOutSize;
                            const int2   srpx = clamp(int2(suv * g_View.viewport), int2(0, 0), maxRPx);
                            const float  sd   = depthTex.Load(int3(srpx, 0));
                            // True reversed-Z occlusion test: smaller sd = strictly farther than the foreground.
                            const float  bgDepthW = smoothstep(dClosest * 0.94, dClosest * 0.84, sd);
                            if (bgDepthW > 1e-4)
                            {
                                const float sCoc          = ComputeSignedCoC(sd, PushF(10), PushF(11), PushF(12));
                                const float localNearHalf = max(-sCoc * 0.5, 0.0);
                                const float sNearHalf     = halfCoC.SampleLevel(g_LinearClamp, suv, 0).y;
                                // Reject taps whose 4x4 half-res footprint touches a closer near-field silhouette.
                                const float cleanW        = 1.0 - smoothstep(0.08, 0.55, sNearHalf - localNearHalf);
                                const float bgW           = bgDepthW * cleanW;
                                if (bgW > 1e-4)
                                {
                                    float3 sCol = SanitizeDof(fullColor.SampleLevel(g_LinearClamp, suv, 0).rgb);
                                    if (sCoc > 0.25 && tileInfo.y >= kMinActiveCoCHalf)
                                    {
                                        const int2   shc = clamp(spx / 2, int2(0, 0), maxHPx);
                                        const float4 fs  = filteredFar.Load(int3(shc, 0));
                                        if (fs.a > 0.05)
                                        {
                                            sCol = lerp(sCol, fs.rgb, smoothstep(0.35, 2.0, sCoc));
                                        }
                                    }
                                    const float w = distW * bgW;
                                    bgSum  += sCol * w;
                                    bgWSum += w;
                                }
                            }
                        }
                    }

                    const float  bgConf        = saturate(bgWSum * 16.0);
                    const float3 fallbackUnder = (cocFull < -0.35) ? nearRgb : result;
                    const float3 underCol      = lerp(fallbackUnder, bgSum / max(bgWSum, 1e-5), bgConf);
                    result = lerp(result, underCol, nearStrength);
                }
            }

            result = lerp(result, nearRgb, nearAlpha);
        }
    }

    outColor[dtid.xy] = float4(SanitizeDof(result), centerFull.a);
}
