// Acheron Engine 13.0 — 5-Mip Progressive Karis Bloom Pyramid (cs_6_0)
// Performs firefly-free 13-tap dual-box downsampling with Karis luma weighting on mip 0
// and energy-conserving 9-tap 3x3 tent-filter additive upsampling across 5 mip levels.

cbuffer BloomCB : register(b0)
{
    float2 gInvDstSize;
    float  gThreshold;
    float  gSoftKnee;
    float  gIsFirstMip;
    float  gUpsampleRadius;
    float  gBloomMix;
    float  gPad;
};

Texture2D<float4>   gSrcTex      : register(t0);
Texture2D<float4>   gAddTex      : register(t1);
RWTexture2D<float4> gDstTex      : register(u0);
SamplerState        gLinearClamp : register(s0);

float LuminanceRec709(float3 c)
{
    return max(dot(c, float3(0.2126, 0.7152, 0.0722)), 0.0);
}

float3 ApplySoftThreshold(float3 hdr)
{
    hdr = clamp(hdr, 0.0, 64.0);
    float lum = LuminanceRec709(hdr);
    float knee = max(gThreshold * gSoftKnee, 1e-4);
    float soft = clamp(lum - gThreshold + knee, 0.0, 2.0 * knee);
    soft = (soft * soft) / (4.0 * knee);
    float contrib = max(soft, lum - gThreshold) / max(lum, 1e-4);
    return hdr * max(contrib, 0.0);
}

float KarisLumaWeight(float3 avgCol)
{
    return 1.0 / (1.0 + LuminanceRec709(avgCol));
}

[numthreads(8, 8, 1)]
void CSDownsampleKaris(uint3 dtid : SV_DispatchThreadID)
{
    uint dw, dh;
    gDstTex.GetDimensions(dw, dh);
    if (dtid.x >= dw || dtid.y >= dh) return;

    uint sw, sh;
    gSrcTex.GetDimensions(sw, sh);
    float2 srcTexel = 1.0 / float2(max(sw, 1u), max(sh, 1u));
    float2 uv = (float2(dtid.xy) + 0.5) * gInvDstSize;

    // 13-tap dual-box filter pattern (a..m)
    float3 a = gSrcTex.SampleLevel(gLinearClamp, uv + float2(-2.0, -2.0) * srcTexel, 0).rgb;
    float3 b = gSrcTex.SampleLevel(gLinearClamp, uv + float2( 0.0, -2.0) * srcTexel, 0).rgb;
    float3 c = gSrcTex.SampleLevel(gLinearClamp, uv + float2( 2.0, -2.0) * srcTexel, 0).rgb;

    float3 d = gSrcTex.SampleLevel(gLinearClamp, uv + float2(-1.0, -1.0) * srcTexel, 0).rgb;
    float3 e = gSrcTex.SampleLevel(gLinearClamp, uv + float2( 1.0, -1.0) * srcTexel, 0).rgb;

    float3 f = gSrcTex.SampleLevel(gLinearClamp, uv + float2(-2.0,  0.0) * srcTexel, 0).rgb;
    float3 g = gSrcTex.SampleLevel(gLinearClamp, uv,                                   0).rgb;
    float3 h = gSrcTex.SampleLevel(gLinearClamp, uv + float2( 2.0,  0.0) * srcTexel, 0).rgb;

    float3 i = gSrcTex.SampleLevel(gLinearClamp, uv + float2(-1.0,  1.0) * srcTexel, 0).rgb;
    float3 j = gSrcTex.SampleLevel(gLinearClamp, uv + float2( 1.0,  1.0) * srcTexel, 0).rgb;

    float3 k = gSrcTex.SampleLevel(gLinearClamp, uv + float2(-2.0,  2.0) * srcTexel, 0).rgb;
    float3 l = gSrcTex.SampleLevel(gLinearClamp, uv + float2( 0.0,  2.0) * srcTexel, 0).rgb;
    float3 m = gSrcTex.SampleLevel(gLinearClamp, uv + float2( 2.0,  2.0) * srcTexel, 0).rgb;

    if (gIsFirstMip > 0.5)
    {
        a = ApplySoftThreshold(a); b = ApplySoftThreshold(b); c = ApplySoftThreshold(c);
        d = ApplySoftThreshold(d); e = ApplySoftThreshold(e); f = ApplySoftThreshold(f);
        g = ApplySoftThreshold(g); h = ApplySoftThreshold(h); i = ApplySoftThreshold(i);
        j = ApplySoftThreshold(j); k = ApplySoftThreshold(k); l = ApplySoftThreshold(l);
        m = ApplySoftThreshold(m);

        // Karis average over the 5 overlapping sub-quads eliminates sub-pixel HDR fireflies
        float3 g0 = (a + b + g + f) * 0.25;
        float3 g1 = (b + c + h + g) * 0.25;
        float3 g2 = (f + g + l + k) * 0.25;
        float3 g3 = (g + h + m + l) * 0.25;
        float3 g4 = (d + e + j + i) * 0.25;

        float w0 = KarisLumaWeight(g0) * 0.125;
        float w1 = KarisLumaWeight(g1) * 0.125;
        float w2 = KarisLumaWeight(g2) * 0.125;
        float w3 = KarisLumaWeight(g3) * 0.125;
        float w4 = KarisLumaWeight(g4) * 0.5;
        float wSum = max(w0 + w1 + w2 + w3 + w4, 1e-5);
        float3 outCol = (g0 * w0 + g1 * w1 + g2 * w2 + g3 * w3 + g4 * w4) / wSum;
        gDstTex[dtid.xy] = float4(clamp(outCol, 0.0, 64.0), 1.0);
        return;
    }

    float3 outCol =
        g * 0.125 +
        (d + e + i + j) * (0.5 * 0.25) +
        (a + b + g + f) * (0.125 * 0.25) +
        (b + c + h + g) * (0.125 * 0.25) +
        (f + g + l + k) * (0.125 * 0.25) +
        (g + h + m + l) * (0.125 * 0.25);

    gDstTex[dtid.xy] = float4(clamp(outCol, 0.0, 64.0), 1.0);
}

[numthreads(8, 8, 1)]
void CSUpsampleTent(uint3 dtid : SV_DispatchThreadID)
{
    uint dw, dh;
    gDstTex.GetDimensions(dw, dh);
    if (dtid.x >= dw || dtid.y >= dh) return;

    uint sw, sh;
    gSrcTex.GetDimensions(sw, sh);
    float2 srcTexel = (1.0 / float2(max(sw, 1u), max(sh, 1u))) * max(gUpsampleRadius, 0.5);
    float2 uv = (float2(dtid.xy) + 0.5) * gInvDstSize;

    // 9-tap 3x3 Tent Filter from smaller mip
    float3 s0 = gSrcTex.SampleLevel(gLinearClamp, uv + float2(-srcTexel.x, -srcTexel.y), 0).rgb;
    float3 s1 = gSrcTex.SampleLevel(gLinearClamp, uv + float2(        0.0, -srcTexel.y), 0).rgb * 2.0;
    float3 s2 = gSrcTex.SampleLevel(gLinearClamp, uv + float2( srcTexel.x, -srcTexel.y), 0).rgb;

    float3 s3 = gSrcTex.SampleLevel(gLinearClamp, uv + float2(-srcTexel.x,         0.0), 0).rgb * 2.0;
    float3 s4 = gSrcTex.SampleLevel(gLinearClamp, uv,                                    0).rgb * 4.0;
    float3 s5 = gSrcTex.SampleLevel(gLinearClamp, uv + float2( srcTexel.x,         0.0), 0).rgb * 2.0;

    float3 s6 = gSrcTex.SampleLevel(gLinearClamp, uv + float2(-srcTexel.x,  srcTexel.y), 0).rgb;
    float3 s7 = gSrcTex.SampleLevel(gLinearClamp, uv + float2(        0.0,  srcTexel.y), 0).rgb * 2.0;
    float3 s8 = gSrcTex.SampleLevel(gLinearClamp, uv + float2( srcTexel.x,  srcTexel.y), 0).rgb;

    float3 tent = (s0 + s1 + s2 + s3 + s4 + s5 + s6 + s7 + s8) * (1.0 / 16.0);
    float3 base = gAddTex.SampleLevel(gLinearClamp, uv, 0).rgb;

    gDstTex[dtid.xy] = float4(clamp(lerp(base, tent, saturate(gBloomMix)), 0.0, 64.0), 1.0);
}
