// =====================================================================================
// T14.5 — Color Pipeline: 32^3 RGBA16F 3D LUT Baker & Screen-Space Lens Flare (SM 6.6).
//
//   BakeLutCS   : Bakes lift / gamma / gain, white balance (temperature + tint),
//                 contrast, saturation, and a 5-point Fritsch-Carlson monotone cubic
//                 tone curve into a 32x32x32 RGBA16F 3D LUT parameterized in a
//                 log2 shaper space ([-10, +6.5] EV, mid-gray 0.18 at u ~ 0.457).
//                 Only dispatched when a grading parameter actually changes.
//   LensFlareCS : Quarter-resolution screen-space lens flare (5 chromatic ghosts +
//                 chromatic diffraction halo) computed from the bloom downsample chain.
//                 Only dispatched when lensFlareIntensity > 0.
//
// References:
//   * Fritsch & Carlson, "Monotone Piecewise Cubic Interpolation", SIAM J. Numer. Anal. 1980
//   * Selan, "Using Lookup Tables to Accelerate Color Transformations", GPU Gems 2, 2005
//   * Chapman, "Pseudo Lens Flare", 2013
//   * Jimenez, "Next Generation Post Processing in Call of Duty: Advanced Warfare", SIGGRAPH 2014
// =====================================================================================
#include "WorldShared.hlsli"

static const uint  kLutSize        = 32u;
static const float kShaperLogMin   = -10.0;
static const float kShaperLogMax   = 6.5;
static const float kShaperLogRange = 16.5;
static const float kShaperBias     = 0.0009765625;  // exp2(-10.0)
static const float kMidGray        = 0.18;
static const float kMidGrayShaper  = 0.4566077;     // (log2(0.18 + 2^-10) + 10) / 16.5

struct ColorGradeBakeParams
{
    float4 liftAndTemp;     // xyz = lift (-0.5..+0.5), w = temperature (-1..+1)
    float4 gammaAndTint;    // xyz = gamma (0.2..3.0),  w = tint (-1..+1)
    float4 gainAndSat;      // xyz = gain (0..4),       w = saturation (0..2)
    float4 curve0123;       // x = black (0.00), y = shadow (0.25), z = mid (0.50), w = highlight (0.75)
    float4 curve4Contrast;  // x = white (1.00), y = contrast (0.5..2.0), zw = pad
};

float3 LinearToShaper(float3 c)
{
    return saturate((log2(max(c, 0.0) + kShaperBias) - kShaperLogMin) / kShaperLogRange);
}

float3 ShaperToLinear(float3 u)
{
    return max(exp2(u * kShaperLogRange + kShaperLogMin) - kShaperBias, 0.0);
}

// Smooth analytic white-balance chromatic adaptation in linear RGB (identity at temp=0, tint=0).
float3 ApplyWhiteBalance(float3 c, float temperature, float tint)
{
    if (abs(temperature) < 1e-5 && abs(tint) < 1e-5) return c;
    // Balanced warm/cool R-B opponent shift and green-magenta tint shift preserving Rec.709 luma.
    const float t = clamp(temperature, -1.0, 1.0) * 0.42;
    const float g = clamp(tint,        -1.0, 1.0) * 0.32;
    float3 wb = float3(exp2(t + g * 0.45), exp2(-g * 0.55), exp2(-t + g * 0.45));
    const float lumaNorm = dot(wb, float3(0.2126, 0.7152, 0.0722));
    wb /= max(lumaNorm, 1e-4);
    return max(c * wb, 0.0);
}

// 5-point Fritsch-Carlson monotone cubic Hermite spline on uniform knots x = 0, 0.25, 0.50, 0.75, 1.00.
float EvalMonotoneCurve5(float x, float y[5])
{
    const float cx = saturate(x);
    float d[4];
    [unroll] for (uint k = 0u; k < 4u; ++k) d[k] = (y[k + 1u] - y[k]) * 4.0;

    float m[5];
    m[0] = d[0];
    m[4] = d[3];
    [unroll]
    for (uint k = 1u; k < 4u; ++k)
    {
        if (d[k - 1u] * d[k] <= 0.0)
            m[k] = 0.0;
        else
            m[k] = (2.0 * d[k - 1u] * d[k]) / (d[k - 1u] + d[k]);
    }

    // Enforce Fritsch-Carlson overshoot guard (|m_k / d_k| <= 3).
    [unroll]
    for (uint k = 0u; k < 4u; ++k)
    {
        if (abs(d[k]) < 1e-6)
        {
            m[k]      = 0.0;
            m[k + 1u] = 0.0;
        }
        else
        {
            const float a = m[k] / d[k];
            const float b = m[k + 1u] / d[k];
            const float s = a * a + b * b;
            if (s > 9.0)
            {
                const float tau = 3.0 / sqrt(s);
                m[k]      = tau * a * d[k];
                m[k + 1u] = tau * b * d[k];
            }
        }
    }

    const float scaled = cx * 4.0;
    const uint  seg    = min(uint(floor(scaled)), 3u);
    const float t      = scaled - float(seg);
    const float t2     = t * t;
    const float t3     = t2 * t;

    const float h00 =  2.0 * t3 - 3.0 * t2 + 1.0;
    const float h10 =        t3 - 2.0 * t2 + t;
    const float h01 = -2.0 * t3 + 3.0 * t2;
    const float h11 =        t3 -       t2;

    return saturate(h00 * y[seg] + h10 * (0.25 * m[seg]) + h01 * y[seg + 1u] + h11 * (0.25 * m[seg + 1u]));
}

// =====================================================================================
// Pass 1: Bake 32^3 RGBA16F scene-linear grading LUT (parameterized in log2 shaper space).
// Dispatched as (4, 4, 4) groups of [8, 8, 8] threads -> 32x32x32.
// push: [1] params StructuredBuffer SRV   [2] lut3D RWTexture3D<float4> UAV
// =====================================================================================
[numthreads(8, 8, 8)]
void BakeLutCS(uint3 dtid : SV_DispatchThreadID)
{
    if (any(dtid >= kLutSize)) return;

    StructuredBuffer<ColorGradeBakeParams> paramsBuf = ResourceDescriptorHeap[PushU(1)];
    RWTexture3D<float4>                    lutOut    = ResourceDescriptorHeap[PushU(2)];
    const ColorGradeBakeParams p = paramsBuf[0];

    const float3 u = float3(dtid) / float(kLutSize - 1u);
    float3 c = ShaperToLinear(u);

    // 1. White balance (scene-linear)
    c = ApplyWhiteBalance(c, p.liftAndTemp.w, p.gammaAndTint.w);

    // 2. Contrast + Lift + 5-point Master Tone Curve in log2 shaper space
    float3 s = LinearToShaper(c);
    const float contrast = max(p.curve4Contrast.y, 0.1);
    s = (s - kMidGrayShaper) * contrast + kMidGrayShaper;
    // Shadow-weighted lift: smoothly shifts shadows without clipping bright highlights.
    s = saturate(s + p.liftAndTemp.xyz * (0.24 * (1.0 - saturate(s))));

    float curveY[5] = { p.curve0123.x, p.curve0123.y, p.curve0123.z, p.curve0123.w, p.curve4Contrast.x };
    const bool curveActive =
        abs(curveY[0] - 0.00) > 1e-4 || abs(curveY[1] - 0.25) > 1e-4 ||
        abs(curveY[2] - 0.50) > 1e-4 || abs(curveY[3] - 0.75) > 1e-4 ||
        abs(curveY[4] - 1.00) > 1e-4;
    if (curveActive)
    {
        s.r = EvalMonotoneCurve5(s.r, curveY);
        s.g = EvalMonotoneCurve5(s.g, curveY);
        s.b = EvalMonotoneCurve5(s.b, curveY);
    }

    c = ShaperToLinear(s);

    // 3. Midtone Gamma (pivoted at 18% middle gray) + Highlight Gain (scene-linear)
    const float3 invGamma = rcp(max(p.gammaAndTint.xyz, 0.05));
    c = pow(max(c / kMidGray, 0.0), invGamma) * kMidGray;
    c = max(c * max(p.gainAndSat.xyz, 0.0), 0.0);

    // 4. Saturation in scene-linear Rec.709
    const float luma = dot(c, float3(0.2126, 0.7152, 0.0722));
    c = max(lerp(luma.xxx, c, max(p.gainAndSat.w, 0.0)), 0.0);

    lutOut[dtid] = float4(c, 1.0);
}

// =====================================================================================
// Pass 2: Quarter-resolution screen-space lens flare (ghosts + chromatic halo) from
// the bloom downsample chain. Dispatched only when lensFlareIntensity > 0.
// push: [1] bloomSrc SRV (quarter/eighth-res bloom mip)  [2] flareOut UAV (quarter res)
//       [3] packedDstDims (w | h<<16)  [4] threshold  [5] dispersal  [6] haloRadius
// =====================================================================================
float3 SampleFlareBright(Texture2D<float4> src, float2 uv, float threshold)
{
    if (any(uv <= 0.0) || any(uv >= 1.0)) return 0.0;
    const float3 c = max(src.SampleLevel(g_LinearClamp, uv, 0).rgb, 0.0);
    const float  lum = dot(c, float3(0.2126, 0.7152, 0.0722));
    // Soft knee above threshold so only genuine HDR light sources cast ghosts and halos.
    const float  excess = max(lum - threshold, 0.0);
    const float  scale  = excess / max(lum, 1e-4);
    // Cap extreme fireflies while preserving vivid sun / emissive lamp color.
    return min(c * scale, 16.0);
}

float3 SampleFlareChromatic(Texture2D<float4> src, float2 uv, float2 dir, float chromaOff, float threshold)
{
    const float r = SampleFlareBright(src, uv + dir * chromaOff, threshold).r;
    const float g = SampleFlareBright(src, uv,                   threshold).g;
    const float b = SampleFlareBright(src, uv - dir * chromaOff, threshold).b;
    return float3(r, g, b);
}

[numthreads(8, 8, 1)]
void LensFlareCS(uint3 dtid : SV_DispatchThreadID)
{
    const uint dstW = PushU(3) & 0xFFFFu;
    const uint dstH = PushU(3) >> 16u;
    if (dtid.x >= dstW || dtid.y >= dstH) return;

    Texture2D<float4>   bloomSrc = ResourceDescriptorHeap[PushU(1)];
    RWTexture2D<float4> flareOut = ResourceDescriptorHeap[PushU(2)];

    const float threshold  = max(PushF(4), 0.05);
    const float dispersal  = clamp(PushF(5), 0.05, 1.0);
    const float haloRadius = clamp(PushF(6), 0.15, 0.75);

    const float2 uv     = (float2(dtid.xy) + 0.5) / float2(dstW, dstH);
    const float2 uvFlip = 1.0 - uv;
    const float2 toCenter = float2(0.5, 0.5) - uvFlip;
    const float2 ghostVec = toCenter * dispersal;
    const float  distLen  = max(length(toCenter), 1e-4);
    const float2 radial   = toCenter / distLen;
    const float  aspect   = float(dstW) / max(float(dstH), 1.0);

    // 1. Five chromatic optical ghosts spaced across the optical axis.
    static const float3 kGhostTint[5] = {
        float3(1.10, 0.92, 0.78),
        float3(0.82, 1.05, 1.12),
        float3(0.95, 1.08, 0.85),
        float3(1.12, 0.85, 1.02),
        float3(0.75, 0.95, 1.18)
    };
    float3 acc = 0.0;
    [unroll]
    for (int g = 0; g < 5; ++g)
    {
        const float2 suv = frac(uvFlip + ghostVec * float(g + 1));
        const float2 dC  = (suv - 0.5) * float2(aspect, 1.0);
        // Smooth radial falloff toward screen edges so ghosts enter/exit cleanly without popping.
        float w = saturate(1.0 - length(dC) / (0.65 * max(aspect, 1.0)));
        w = pow(w, 4.0);
        if (w > 1e-4)
        {
            const float chroma = 0.012 * (0.5 + 0.25 * float(g));
            acc += SampleFlareChromatic(bloomSrc, suv, radial, chroma, threshold) * kGhostTint[g] * (w * 0.42);
        }
    }

    // 2. Chromatic circular diffraction halo around screen center.
    const float2 aspectVec = float2(1.0, aspect);
    const float2 haloVec   = normalize(toCenter * float2(aspect, 1.0)) * float2(1.0 / aspect, 1.0) * haloRadius;
    const float2 haloUv    = uvFlip + haloVec;
    const float  haloDist  = length((0.5 - haloUv) * float2(aspect, 1.0));
    float haloW = saturate(1.0 - abs(haloDist - haloRadius) / 0.14);
    haloW = pow(haloW, 4.0);
    if (haloW > 1e-4)
    {
        // Subtle 6-blade diffraction shimmer on the halo ring.
        const float angle = atan2(toCenter.y, toCenter.x);
        const float star  = 0.80 + 0.20 * cos(angle * 6.0);
        acc += SampleFlareChromatic(bloomSrc, haloUv, radial, 0.018, threshold) * (haloW * star * 0.55);
    }

    (void)aspectVec;
    flareOut[dtid.xy] = float4(max(acc, 0.0), 1.0);
}
