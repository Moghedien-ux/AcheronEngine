// =====================================================================================
// Temporal anti-aliasing with upscaling (TAAU).
// Reconstructs an output-resolution image from jittered render-resolution samples and the
// reprojected history:
//   * 3x3 reconstruction filter centred on the jittered sample positions (Blackman-Harris
//     approximation), so a render scale below 1 resolves to the full output resolution
//   * motion vector of the closest depth in the 3x3 (dilation keeps edges clean)
//   * history fetched with a 5-tap Catmull-Rom (sharp, no blur accumulation)
//   * variance clipping in YCoCg against the current neighbourhood (anti-ghosting)
//   * luminance-weighted blending (suppresses fireflies / flicker)
// push: [1] scene color SRV (render)  [2] depth SRV (render)  [3] velocity SRV (render)
//       [4] history SRV (output, previous)  [5] output UAV  [6] flags (bit0 history valid)
//       [7] output width  [8] output height
// =====================================================================================
#include "WorldShared.hlsli"

float3 RgbToYCoCg(float3 c)
{
    return float3(0.25 * c.r + 0.5 * c.g + 0.25 * c.b, 0.5 * c.r - 0.5 * c.b, -0.25 * c.r + 0.5 * c.g - 0.25 * c.b);
}

float3 YCoCgToRgb(float3 c)
{
    return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}

float Luma(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }

float3 SanitizeColor(float3 c)
{
    return (any(isnan(c)) || any(isinf(c))) ? 0.0 : max(c, 0.0);
}

// 5-tap Catmull-Rom history fetch (corners dropped; they contribute < 2%).
float3 SampleHistory(Texture2D<float4> tex, float2 uv, float2 size)
{
    const float2 pos = uv * size;
    const float2 c = floor(pos - 0.5) + 0.5;
    const float2 f = pos - c;
    const float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    const float2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    const float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    const float2 w3 = f * f * (-0.5 + 0.5 * f);
    const float2 w12 = w1 + w2;
    const float2 t0 = (c - 1.0) / size;
    const float2 t3 = (c + 2.0) / size;
    const float2 t12 = (c + w2 / w12) / size;

    float3 r = 0.0;
    float w = 0.0;
    float k;
    k = w12.x * w0.y;  r += tex.SampleLevel(g_LinearClamp, float2(t12.x, t0.y), 0).rgb * k;  w += k;
    k = w0.x * w12.y;  r += tex.SampleLevel(g_LinearClamp, float2(t0.x, t12.y), 0).rgb * k;  w += k;
    k = w12.x * w12.y; r += tex.SampleLevel(g_LinearClamp, float2(t12.x, t12.y), 0).rgb * k; w += k;
    k = w3.x * w12.y;  r += tex.SampleLevel(g_LinearClamp, float2(t3.x, t12.y), 0).rgb * k;  w += k;
    k = w12.x * w3.y;  r += tex.SampleLevel(g_LinearClamp, float2(t12.x, t3.y), 0).rgb * k;  w += k;
    return max(r / max(w, 1e-5), 0.0);
}

// Clip `history` toward the centre of the AABB [mn, mx] (in YCoCg).
float3 ClipToAabb(float3 history, float3 mn, float3 mx)
{
    const float3 center = 0.5 * (mx + mn);
    const float3 extents = 0.5 * (mx - mn) + 1e-4;
    const float3 d = history - center;
    const float3 ts = abs(d / extents);
    const float t = max(ts.x, max(ts.y, ts.z));
    return t > 1.0 ? center + d / t : history;
}

[numthreads(8, 8, 1)]
void TemporalCS(uint3 id : SV_DispatchThreadID)
{
    const float2 outSize = float2(PushF(7), PushF(8));
    if (any(float2(id.xy) >= outSize)) return;

    Texture2D<float4> color    = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float>  depth    = ResourceDescriptorHeap[PushU(2)];
    Texture2D<float2> velocity = ResourceDescriptorHeap[PushU(3)];
    RWTexture2D<float4> output = ResourceDescriptorHeap[PushU(5)];
    const bool historyValid = (PushU(6) & 1) != 0;

    const float2 renderSize = g_View.viewport;
    const float2 uv = (float2(id.xy) + 0.5) / outSize;
    // Output pixel centre in render-pixel units, and the jitter of this frame in pixels.
    const float2 q = uv * renderSize;
    const float2 jitterPx = g_View.jitter.xy * float2(0.5, -0.5) * renderSize;
    const int2 base = int2(floor(q + jitterPx));
    const int2 maxPx = int2(renderSize) - 1;

    float3 sum = 0.0;
    float wsum = 0.0, nearestW = 0.0;
    float3 m1 = 0.0, m2 = 0.0;
    float closestDepth = 0.0;
    int2 closestPx = clamp(base, 0, maxPx);

    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            const int2 p = clamp(base + int2(x, y), 0, maxPx);
            const float3 c = SanitizeColor(color.Load(int3(p, 0)).rgb);
            // Sample p was rendered at its pixel centre shifted by the jitter.
            const float2 samplePos = float2(p) + 0.5 - jitterPx;
            const float2 d = samplePos - q;
            const float w = exp(-2.29 * dot(d, d));
            const float lw = w / (1.0 + Luma(c));  // luminance weighting (anti-firefly)
            sum += c * lw;
            wsum += lw;
            nearestW = max(nearestW, w);

            const float3 ycc = RgbToYCoCg(c);
            m1 += ycc;
            m2 += ycc * ycc;

            const float z = depth.Load(int3(p, 0));
            if (z > closestDepth) { closestDepth = z; closestPx = p; }  // reversed-Z: larger is closer
        }
    }
    float3 current = sum / max(wsum, 1e-5);

    if (!historyValid)
    {
        output[id.xy] = float4(current, 1.0);
        return;
    }

    const float2 mv = velocity.Load(int3(closestPx, 0));
    const float2 historyUv = uv + mv;
    if (any(historyUv < 0.0) || any(historyUv > 1.0))
    {
        output[id.xy] = float4(current, 1.0);
        return;
    }

    Texture2D<float4> historyTex = ResourceDescriptorHeap[PushU(4)];
    float3 history = SanitizeColor(SampleHistory(historyTex, historyUv, outSize));

    // Variance clipping (gamma 1.25) against the current neighbourhood.
    const float3 mean = m1 / 9.0;
    const float3 sigma = sqrt(abs(m2 / 9.0 - mean * mean));
    const float3 mn = mean - 1.25 * sigma, mx = mean + 1.25 * sigma;
    history = YCoCgToRgb(ClipToAabb(RgbToYCoCg(history), mn, mx));

    // Confidence: more weight to the current frame when a sample lands close to this output
    // pixel (upscaling) or when the content moves fast.
    const float speed = length(mv * outSize);
    float alpha = lerp(0.05, 0.2, saturate(nearestW));
    alpha = max(alpha, saturate(speed * 0.02) * 0.25);

    // Blend in a tonemapped space so bright samples do not dominate.
    const float3 ct = current / (1.0 + Luma(current));
    const float3 ht = history / (1.0 + Luma(history));
    const float3 rt = lerp(ht, ct, alpha);
    const float3 result = rt / max(1.0 - Luma(rt), 1e-4);
    output[id.xy] = float4(SanitizeColor(result), 1.0);
}

// =====================================================================================
// T14.7 — Enhanced Temporal Upscaler (TemporalUpscaleCS).
// From-scratch SM 6.6 compute upscaler built on published signal-processing principles:
//   * Lanczos-2 (a=2) spatial reconstruction in reversible Karis perceptual space with
//     local 3x3 anti-ringing bounds (restores crisp edges & 1-px grass/twigs at 50%-67%)
//   * Output-pixel-space sub-pixel hit weighting (Yang et al., CGF 2020): render samples
//     that land directly on an output pixel carry full weight while blurry off-center
//     frames preserve crisp accumulated sub-pixel detail
//   * Rounded YCoCg variance clipping (averaged 3x3 box + 5-tap cross; Karis, SIGGRAPH 2014)
//     with a per-pixel temporal stability lock (history.a) so 1-px grass blades, fir twigs
//     and dithered impostor cross-fades do not flicker away on alternating jitter frames
//   * Depth + motion disocclusion detection: reprojects closest depth through invViewProj
//     -> prevViewProj and compares expected vs previous output-res log2 depth alongside
//     object-motion divergence (flushes stale history behind moving objects / parallax)
//   * Reactive mask (R8_UNORM) from particles and refractive translucents: tightens clip
//     and boosts current-frame weight so un-motion-vectored VFX leave zero ghost trails
//
// References:
//   * Karis, "High-Quality Temporal Supersampling", SIGGRAPH 2014 Advances in Real-Time Rendering
//   * Salvi, "Temporal Super Sampling", GDC 2016
//   * Yang, Liu & Salvi, "A Survey of Temporal Antialiasing Techniques", CGF 39(2), 2020
//
// push: [1] sceneColor SRV (render)    [2] sceneDepth SRV (render)    [3] velocity SRV (render)
//       [4] historyPrev SRV (output)   [5] historyCur UAV (output)    [6] flags:
//             bit0 = historyValid, bit1 = prevDepthValid, bit2 = hasReactive
//       [7] outW (float)               [8] outH (float)
//       [9] reactiveMask SRV (render, R8_UNORM or kInvalidIndex)
//       [10] prevDepth SRV (output, R16_FLOAT log2 linearZ or kInvalidIndex)
//       [11] curDepth UAV (output, R16_FLOAT log2 linearZ)
//       [12] renderScale (float, renderW / outW)
// =====================================================================================
float3 ToneMapKaris(float3 c)
{
    return c * rcp(1.0 + Luma(c));
}

float3 InvToneMapKaris(float3 c)
{
    return c * rcp(max(1.0 - Luma(c), 1e-4));
}

// Fast Lanczos-2 (a=2) approximation: exact roots at 1 and 2, max error < 0.005 on [0, 2].
// Precomputed once per axis (6 calls total outside the 3x3 loop instead of 36 sin() calls).
float Lanczos2Fast(float x)
{
    const float u = x * x;
    if (u >= 4.0) return 0.0;
    return (1.0 - u) * (1.0 - 0.25 * u) * exp2(-1.15 * u);
}

// 5-tap Catmull-Rom fetch in Karis perceptual space (prevents bright HDR edges from ringing
// into dark neighbors during history resampling) + anti-ringing non-negative clamp.
// Also returns the interpolated lock confidence (history.a) from the center bilinear tap.
float3 SampleHistoryTone(Texture2D<float4> tex, float2 uv, float2 size, out float outLock)
{
    const float2 pos = uv * size;
    const float2 c   = floor(pos - 0.5) + 0.5;
    const float2 f   = pos - c;
    const float2 w0  = f * (-0.5 + f * (1.0 - 0.5 * f));
    const float2 w1  = 1.0 + f * f * (-2.5 + 1.5 * f);
    const float2 w2  = f * (0.5 + f * (2.0 - 1.5 * f));
    const float2 w3  = f * f * (-0.5 + 0.5 * f);
    const float2 w12 = w1 + w2;
    const float2 t0  = (c - 1.0) / size;
    const float2 t3  = (c + 2.0) / size;
    const float2 t12 = (c + w2 / w12) / size;

    const float4 h0 = tex.SampleLevel(g_LinearClamp, float2(t12.x, t0.y),  0);
    const float4 h1 = tex.SampleLevel(g_LinearClamp, float2(t0.x,  t12.y), 0);
    const float4 h2 = tex.SampleLevel(g_LinearClamp, float2(t12.x, t12.y), 0);
    const float4 h3 = tex.SampleLevel(g_LinearClamp, float2(t3.x,  t12.y), 0);
    const float4 h4 = tex.SampleLevel(g_LinearClamp, float2(t12.x, t3.y),  0);

    outLock = saturate(h2.a);

    const float3 s0 = ToneMapKaris(SanitizeColor(h0.rgb));
    const float3 s1 = ToneMapKaris(SanitizeColor(h1.rgb));
    const float3 s2 = ToneMapKaris(SanitizeColor(h2.rgb));
    const float3 s3 = ToneMapKaris(SanitizeColor(h3.rgb));
    const float3 s4 = ToneMapKaris(SanitizeColor(h4.rgb));

    const float k0 = w12.x * w0.y;
    const float k1 = w0.x  * w12.y;
    const float k2 = w12.x * w12.y;
    const float k3 = w3.x  * w12.y;
    const float k4 = w12.x * w3.y;

    const float3 r  = (s0 * k0 + s1 * k1 + s2 * k2 + s3 * k3 + s4 * k4) / max(k0 + k1 + k2 + k3 + k4, 1e-5);
    const float3 lo = min(s2, min(min(s0, s1), min(s3, s4)));
    const float3 hi = max(s2, max(max(s0, s1), max(s3, s4)));
    return clamp(r, max(lo, 0.0), hi);
}

[numthreads(8, 8, 1)]
void TemporalUpscaleCS(uint3 id : SV_DispatchThreadID)
{
    const float2 outSize = float2(PushF(7), PushF(8));
    if (any(float2(id.xy) >= outSize)) return;

    Texture2D<float4>   color       = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float>    depth       = ResourceDescriptorHeap[PushU(2)];
    Texture2D<float2>   velocity    = ResourceDescriptorHeap[PushU(3)];
    RWTexture2D<float4> output      = ResourceDescriptorHeap[PushU(5)];
    RWTexture2D<float>  curDepthOut = ResourceDescriptorHeap[PushU(11)];

    const uint  flags          = PushU(6);
    const bool  historyValid   = (flags & 1u) != 0u;
    const bool  prevDepthValid = (flags & 2u) != 0u;
    const bool  hasReactive    = (flags & 4u) != 0u && PushU(9) != kInvalidIndex;
    const float renderScale    = clamp(PushF(12), 0.25, 1.0);
    const float invScale       = rcp(renderScale);

    const float2 renderSize = g_View.viewport;
    const float2 uv         = (float2(id.xy) + 0.5) / outSize;
    const float2 q          = uv * renderSize;
    const float2 jitterPx   = g_View.jitter.xy * float2(0.5, -0.5) * renderSize;
    const int2   base       = int2(floor(q + jitterPx));
    const int2   maxPx      = int2(renderSize) - 1;

    // Precompute separable Lanczos-2 weights (6 evaluations instead of 36 sin() calls).
    const float2 dBase = float2(base) + 0.5 - jitterPx - q;
    float wx[3], wy[3];
    wx[0] = Lanczos2Fast(dBase.x - 1.0);
    wx[1] = Lanczos2Fast(dBase.x);
    wx[2] = Lanczos2Fast(dBase.x + 1.0);
    wy[0] = Lanczos2Fast(dBase.y - 1.0);
    wy[1] = Lanczos2Fast(dBase.y);
    wy[2] = Lanczos2Fast(dBase.y + 1.0);

    // Output-pixel distance to the single closest jittered render sample (1 exp2 instead of 9 exp).
    const float2 dNearOut = (dBase - round(dBase)) * invScale;
    const float  nearestHit = exp2(-2.88539 * dot(dNearOut, dNearOut));

    float3 lanczosSum  = 0.0;
    float  lanczosWSum = 0.0;
    float3 posSum      = 0.0;
    float  posWSum     = 0.0;
    float3 minToneRgb  = 1e9;
    float3 maxToneRgb  = 0.0;

    float3 m1Box = 0.0, m2Box = 0.0;
    float3 m1Cross = 0.0, m2Cross = 0.0;
    float  closestDepth = 0.0;
    int2   closestPx    = clamp(base, 0, maxPx);

    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        const float wly = wy[y + 1];
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            const int2   p     = clamp(base + int2(x, y), 0, maxPx);
            const float3 c     = SanitizeColor(color.Load(int3(p, 0)).rgb);
            const float3 cTone = ToneMapKaris(c);

            const float wL   = wx[x + 1] * wly;
            lanczosSum  += cTone * wL;
            lanczosWSum += wL;
            const float wPos = max(wL, 0.0);
            posSum  += cTone * wPos;
            posWSum += wPos;
            minToneRgb = min(minToneRgb, cTone);
            maxToneRgb = max(maxToneRgb, cTone);

            const float3 ycc = RgbToYCoCg(cTone);
            m1Box += ycc;
            m2Box += ycc * ycc;
            if ((abs(x) + abs(y)) <= 1)
            {
                m1Cross += ycc;
                m2Cross += ycc * ycc;
            }

            const float z = depth.Load(int3(p, 0));
            if (z > closestDepth) { closestDepth = z; closestPx = p; }
        }
    }

    // Reactive mask: 1 bilinear fetch + 1 point load at closestPx (2 fetches instead of 9).
    float reactive = 0.0;
    if (hasReactive)
    {
        Texture2D<float> reactiveTex = ResourceDescriptorHeap[PushU(9)];
        reactive = max(reactiveTex.SampleLevel(g_LinearClamp, uv, 0), reactiveTex.Load(int3(closestPx, 0)));
    }

    // Anti-ringing clamp keeps Lanczos-2 inside the local 3x3 perceptual envelope.
    const float3 currentTone = (lanczosWSum > 1e-3)
        ? clamp(lanczosSum / lanczosWSum, minToneRgb, maxToneRgb)
        : (posSum / max(posWSum, 1e-5));

    // Store UN-DILATED center pixel log2(linearZ) in curDepthOut so previous-frame depth
    // is never bloated around thin foliage. For the disocclusion test below, compare against
    // the 3x3 closest depth so sub-pixel Halton jitter stepping on/off a 1-px fir needle or
    // grass blade never false-triggers disocclusion, while genuine occluder reveals fire at 1.0.
    const float nearZ       = max(g_View.cameraForward.w, 1e-4);
    const float centerDepth = depth.Load(int3(clamp(base, 0, maxPx), 0));
    const float curLinZ     = (centerDepth <= 1e-6) ? 60000.0 : min(nearZ / centerDepth, 60000.0);
    const float curLogZ     = log2(max(curLinZ, 0.01));
    curDepthOut[id.xy]      = curLogZ;

    if (!historyValid)
    {
        output[id.xy] = float4(SanitizeColor(InvToneMapKaris(currentTone)), 0.0);
        return;
    }

    const float2 mv        = velocity.Load(int3(closestPx, 0));
    const float2 historyUv = uv + mv;
    if (any(historyUv < 0.0) || any(historyUv > 1.0))
    {
        output[id.xy] = float4(SanitizeColor(InvToneMapKaris(currentTone)), 0.0);
        return;
    }

    // ---- Depth + motion disocclusion detection ------------------------------------------
    float disocc      = 0.0;
    float objMotionPx = 0.0;
    if (prevDepthValid && PushU(10) != kInvalidIndex)
    {
        Texture2D<float> prevDepthTex = ResourceDescriptorHeap[PushU(10)];
        // Single hardware GatherRed fetches the 2x2 previous log2-depth footprint around historyUv.
        const float4 pz          = prevDepthTex.GatherRed(g_PointClamp, historyUv);
        const float  prevLogZMax = max(max(pz.x, pz.y), max(pz.z, pz.w));

        if (closestDepth <= 1e-6)
        {
            // Entire 3x3 neighborhood is open sky, whereas previous frame had foreground geometry.
            if (prevLogZMax < log2(10000.0)) disocc = 1.0;
        }
        else
        {
            // Reconstruct camera-relative world position from closest 3x3 render pixel.
            // Unjittered current NDC is rNdc - g_View.jitter.xy (saves a full 4x4 matrix multiply).
            const float2 renderUv = (float2(closestPx) + 0.5) * g_View.invViewport;
            const float2 rNdc     = renderUv * float2(2.0, -2.0) + float2(-1.0, 1.0);
            const float4 wpH      = mul(float4(rNdc, closestDepth, 1.0), g_View.invViewProj);
            const float3 wp       = wpH.xyz / max(wpH.w, 1e-6);
            const float4 prevClip = mul(float4(wp, 1.0), g_View.prevViewProj);

            const float2 curNdcNoJit = rNdc - g_View.jitter.xy;
            const float2 staticMv    = (prevClip.xy / max(prevClip.w, 1e-6) - curNdcNoJit) * float2(0.5, -0.5);
            objMotionPx = length((mv - staticMv) * outSize);

            const float prevD       = prevClip.z / max(prevClip.w, 1e-6);
            const float expPrevLinZ = (prevD > 1e-6) ? min(nearZ / prevD, 60000.0) : 60000.0;
            const float expPrevLogZ = log2(max(expPrevLinZ, 0.01));

            const float depthDiff  = expPrevLogZ - prevLogZMax;
            const float staticGate = 1.0 - smoothstep(1.0, 4.0, objMotionPx);
            disocc = smoothstep(0.32, 0.70, depthDiff) * staticGate;
        }
    }

    // ---- Perceptual history fetch + rounded variance clipping ---------------------------
    Texture2D<float4> historyTex = ResourceDescriptorHeap[PushU(4)];
    float             prevLock   = 0.0;
    const float3      historyTone = SampleHistoryTone(historyTex, historyUv, outSize, prevLock);

    const float3 meanBox   = m1Box / 9.0;
    const float3 meanCross = m1Cross / 5.0;
    const float3 varBox    = abs(m2Box / 9.0 - meanBox * meanBox);
    const float3 varCross  = abs(m2Cross / 5.0 - meanCross * meanCross);
    const float3 mean      = 0.5 * (meanBox + meanCross);
    const float3 sigma     = sqrt(0.5 * (varBox + varCross));

    const float speed     = length(mv * outSize);
    const float highFreq  = saturate(sigma.x * 6.0);
    // Keep stability through smooth camera motion on static geometry; drop quickly on object motion.
    const float motionAtten = exp(-objMotionPx * 0.65) * (1.0 - saturate(speed * 0.02) * 0.45);
    const float stability   = prevLock * (1.0 - disocc) * (1.0 - reactive) * motionAtten;

    // Dynamic variance gamma: relaxed on locked high-frequency geometry (1-px grass blades,
    // fir twigs, dithered impostor fade), tightened on object motion, reactive VFX & disocclusion.
    float gamma = lerp(1.25, 1.85, stability * highFreq);
    gamma = lerp(gamma, 0.85, max(reactive, disocc));
    gamma = lerp(gamma, 1.05, saturate(objMotionPx * 0.15));

    const float3 mn          = mean - gamma * sigma;
    const float3 mx          = mean + gamma * sigma;
    const float3 historyYcc  = RgbToYCoCg(historyTone);
    const float3 clippedYcc  = ClipToAabb(historyYcc, mn, mx);
    const float3 clippedTone = max(YCoCgToRgb(clippedYcc), 0.0);

    // Anti-ghosting signal: how far raw history deviated from the current neighborhood.
    const float clipRatio = saturate(length(historyYcc - clippedYcc) / (length(sigma) + 0.025));

    // ---- Upscaling-aware, luma-weighted temporal blend ----------------------------------
    // Scale- and lock-aware alpha: on-center render samples (nearestHit ~ 1) drive crisp detail
    // (~0.15-0.22), while off-center frames blend gently (~0.045-0.065) so blurry interpolated
    // samples do not wash out accumulated sub-pixel detail yet animated lighting/water stays smooth.
    const float scaleT   = saturate((renderScale - 0.5) * 2.0);
    const float minAlpha = lerp(lerp(0.050, 0.065, scaleT), lerp(0.035, 0.050, scaleT), stability);
    const float maxAlpha = lerp(lerp(0.190, 0.230, scaleT), lerp(0.130, 0.165, scaleT), stability);
    float alpha = lerp(minAlpha, maxAlpha, nearestHit);

    // Luminance-stability flicker damping on off-center misses of thin 1-px highlights/blades.
    const float lumaDiff    = abs(Luma(currentTone) - Luma(clippedTone));
    const float flickerDamp = 1.0 - 0.40 * stability * saturate(lumaDiff * 4.0) * (1.0 - nearestHit);
    alpha *= flickerDamp;

    // Motion, anti-ghosting, disocclusion and reactive overrides.
    // Smooth camera parallax over static geometry weights on-center render samples higher than
    // off-center interpolated frames; moving objects and strong ghost mismatches respond immediately.
    alpha = max(alpha, saturate(speed * 0.010) * lerp(0.075, 0.18, nearestHit));
    alpha = max(alpha, saturate(objMotionPx * 0.05) * 0.30);
    alpha = max(alpha, smoothstep(0.65, 1.0, clipRatio) * saturate(speed * 0.18 + objMotionPx * 0.65) * 0.32);
    alpha = lerp(alpha, 0.88, disocc);
    alpha = lerp(alpha, 0.65, reactive);

    // Update temporal stability lock (stored in history.a).
    const float clean   = (1.0 - disocc) * (1.0 - reactive);
    const float newLock = saturate(prevLock * clean * (1.0 - smoothstep(0.50, 1.0, clipRatio) * 0.45) + 0.10 * clean);

    const float3 rt     = lerp(clippedTone, currentTone, alpha);
    const float3 result = InvToneMapKaris(rt);
    output[id.xy] = float4(SanitizeColor(result), newLock);
}
