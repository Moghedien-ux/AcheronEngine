// =====================================================================================
// Spatiotemporal denoiser for half-resolution lighting signals (T9.6; meant for T9.7 / T9.8 too).
// From SVGF (Schied et al. 2017): temporal accumulation with a per-pixel history length, a
// luminance variance estimate, and an edge-stopping a-trous wavelet filter guided by it. The
// first filter level is the next frame's history. History is clamped to the neighbourhood's
// mean +- k sigma (the idea of Acheron v15's RaytracedGIDenoise).
//   signal: rgb + a scalar in a (GI: near irradiance + open share of the hemisphere)
//   stats:  x variance of the signal's luminance, y history length in frames
// Guide / motion layout: GiCommon.hlsli.
// =====================================================================================
#include "GiCommon.hlsli"

static const float kDnMaxHistory = 32.0;
static const float kDnMovingHistory = 8.0;  // a turning surface faces other light every frame: long history lags

// Scalar the variance and the luminance edge stop work on. The open share is worth the sky light it lets in.
float DnLuma(float4 s, float aWeight)
{
    return GiLuma(s.rgb) + s.a * aWeight;
}

float DnAlphaWeight()
{
    return max(GiLuma(SkyIrradiance(float3(0.0, 1.0, 0.0))) * g_View.skyZenith.w, 1e-3);
}

// push: [1] raw signal SRV  [2] guide SRV  [3] motion SRV  [4] previous guide SRV  [5] signal history SRV
//       [6] stats history SRV  [7] signal UAV  [8] stats UAV  [9] 1 = history valid  [10] clamp width k
//       [11] 1 = suppress fireflies (T9.7: ray hits lit by one resampled light)
[numthreads(8, 8, 1)]
void DenoiseTemporalCS(uint3 id : SV_DispatchThreadID)
{
    const int2 q = int2(id.xy);
    const int2 size = (int2(g_View.viewport) + 1) / 2;
    if (any(q >= size)) return;
    Texture2D<float4> raw       = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float4> guide     = ResourceDescriptorHeap[PushU(2)];
    RWTexture2D<float4> outSig  = ResourceDescriptorHeap[PushU(7)];
    RWTexture2D<float2> outStat = ResourceDescriptorHeap[PushU(8)];
    const float4 g = guide.Load(int3(q, 0));
    float4 cur = raw.Load(int3(q, 0));
    if (g.z <= 0.0)
    {
        outSig[q]  = cur;
        outStat[q] = 0.0;
        return;
    }
    const float3 N = OctDecode(g.xy);
    const float aWeight = DnAlphaWeight();

    // History: bilinear, each tap checked against the depth and normal the surface had last frame.
    float4 hist = 0.0;
    float2 stat = 0.0;
    float wSum = 0.0;
    float maxHistory = kDnMaxHistory;
    if (PushU(9) != 0u)
    {
        Texture2D<float4> motionTex = ResourceDescriptorHeap[PushU(3)];
        Texture2D<float4> prevGuide = ResourceDescriptorHeap[PushU(4)];
        Texture2D<float4> histSig   = ResourceDescriptorHeap[PushU(5)];
        Texture2D<float2> histStat  = ResourceDescriptorHeap[PushU(6)];
        const float4 motion = motionTex.Load(int3(q, 0));
        if (motion.w > 0.0) maxHistory = kDnMovingHistory;
        const float2 pos = float2(q) + motion.xy * g_View.viewport * 0.5;
        const int2 base = int2(floor(pos));
        const float2 f = pos - float2(base);
        [unroll]
        for (uint i = 0; i < 4u; ++i)
        {
            const int2 o = int2(i & 1u, i >> 1);
            const int2 p = base + o;
            if (any(p < 0) || any(p >= size)) continue;
            const float4 pg = prevGuide.Load(int3(p, 0));
            if (pg.z <= 0.0 || abs(pg.z - motion.z) > 0.04 * motion.z + 0.02 || dot(OctDecode(pg.xy), N) < 0.75) continue;
            const float w = (o.x != 0 ? f.x : 1.0 - f.x) * (o.y != 0 ? f.y : 1.0 - f.y);
            hist += histSig.Load(int3(p, 0)) * w;
            stat += histStat.Load(int3(p, 0)) * w;
            wSum += w;
        }
    }

    // Neighbourhood mean and variance of the raw signal on the same surface (5x5).
    float4 m1 = 0.0, m2 = 0.0;
    float l1 = 0.0, l2 = 0.0, count = 0.0, lMax = 0.0;
    [unroll]
    for (int y = -2; y <= 2; ++y)
    {
        [unroll]
        for (int x = -2; x <= 2; ++x)
        {
            const int2 p = clamp(q + int2(x, y), 0, size - 1);
            const float zp = guide.Load(int3(p, 0)).z;
            if (abs(zp - g.z) > 0.05 * g.z) continue;
            const float4 s = raw.Load(int3(p, 0));
            const float l = DnLuma(s, aWeight);
            m1 += s; m2 += s * s;
            l1 += l; l2 += l * l;
            if (max(abs(x), abs(y)) == 1) lMax = max(lMax, GiLuma(s.rgb));
            count += 1.0;
        }
    }
    m1 /= count; m2 /= count; l1 /= count; l2 /= count;
    if (PushU(11) != 0u) cur.rgb *= min(1.0, (lMax + 1e-5) / max(GiLuma(cur.rgb), 1e-5));
    const float spatialVar = max(l2 - l1 * l1, 0.0);

    if (wSum < 0.05)
    {
        outSig[q]  = cur;
        outStat[q] = float2(max(spatialVar, 0.01 * l1 * l1), 1.0);
        return;
    }
    hist /= wSum;
    stat /= wSum;
    const float4 sigma = sqrt(max(m2 - m1 * m1, 0.0));
    const float4 clamped = clamp(hist, m1 - PushF(10) * sigma, m1 + PushF(10) * sigma);
    // History that had to be clamped is stale: forget part of it so the lighting change comes through.
    const float drift = abs(DnLuma(clamped, aWeight) - DnLuma(hist, aWeight)) / max(sqrt(spatialVar), 0.02 * l1 + 1e-4);
    const float len = min(stat.y * rcp(1.0 + drift) + 1.0, maxHistory);
    const float alpha = 1.0 / len;
    const float4 sig = lerp(clamped, cur, alpha);
    const float dl = DnLuma(cur, aWeight) - DnLuma(clamped, aWeight);
    const float temporalVar = (1.0 - alpha) * (stat.x + alpha * dl * dl);
    outSig[q]  = sig;
    outStat[q] = float2(lerp(spatialVar, temporalVar, saturate((len - 1.0) / 6.0)), len);
}

// push: [1] signal SRV  [2] guide SRV  [3] stats SRV  [4] output UAV  [5] step (texels)  [6] luminance sigma scale
[numthreads(8, 8, 1)]
void DenoiseAtrousCS(uint3 id : SV_DispatchThreadID)
{
    const int2 q = int2(id.xy);
    const int2 size = (int2(g_View.viewport) + 1) / 2;
    if (any(q >= size)) return;
    Texture2D<float4> signal   = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float4> guide    = ResourceDescriptorHeap[PushU(2)];
    Texture2D<float2> stats    = ResourceDescriptorHeap[PushU(3)];
    RWTexture2D<float4> outSig = ResourceDescriptorHeap[PushU(4)];
    const int stepPx = int(PushU(5));
    const float4 g = guide.Load(int3(q, 0));
    const float4 c = signal.Load(int3(q, 0));
    if (g.z <= 0.0)
    {
        outSig[q] = c;
        return;
    }
    const float3 N = OctDecode(g.xy);
    const float3 P = GiPosition(q, g.z);
    const float aWeight = DnAlphaWeight();
    const float lc = DnLuma(c, aWeight);

    // Variance prefilter (3x3 Gaussian): single-pixel estimates are too noisy to steer the filter.
    float var = 0.0;
    [unroll]
    for (int vy = -1; vy <= 1; ++vy)
    {
        [unroll]
        for (int vx = -1; vx <= 1; ++vx)
            var += stats.Load(int3(clamp(q + int2(vx, vy), 0, size - 1), 0)).x * (vx == 0 ? 0.5 : 0.25) * (vy == 0 ? 0.5 : 0.25);
    }
    const float invL = rcp(PushF(6) * sqrt(var) + 0.01 * lc + 1e-4);
    // Plane distance tolerance: a fraction of the footprint of one step at this depth.
    const float invPlane = rcp(g.z * float(stepPx) * 2.0 * g_View.invViewport.y / g_View.jitter.w * 2.0 + 0.002);

    static const float kernel[3] = { 0.375, 0.25, 0.0625 };
    float4 sum = c * kernel[0] * kernel[0];
    float wSum = kernel[0] * kernel[0];
    [unroll]
    for (int y = -2; y <= 2; ++y)
    {
        [unroll]
        for (int x = -2; x <= 2; ++x)
        {
            if (x == 0 && y == 0) continue;
            const int2 p = q + int2(x, y) * stepPx;
            if (any(p < 0) || any(p >= size)) continue;
            const float4 pg = guide.Load(int3(p, 0));
            if (pg.z <= 0.0) continue;
            const float4 s = signal.Load(int3(p, 0));
            const float plane = abs(dot(N, GiPosition(p, pg.z) - P)) * invPlane;
            const float nn = saturate(dot(N, OctDecode(pg.xy)));
            const float n2 = nn * nn, n4 = n2 * n2, n8 = n4 * n4;
            const float w = kernel[abs(x)] * kernel[abs(y)] * n8 * n8 * exp(-plane - abs(DnLuma(s, aWeight) - lc) * invL);
            sum += s * w;
            wSum += w;
        }
    }
    outSig[q] = sum / wSum;
}

// Half -> full resolution: the four nearest texels, weighted by how well this pixel lies on their plane.
// push: [1] signal SRV  [2] guide SRV  [3] depth SRV (full res)  [4] output UAV (full res)
[numthreads(8, 8, 1)]
void DenoiseUpsampleCS(uint3 id : SV_DispatchThreadID)
{
    if (any(float2(id.xy) >= g_View.viewport)) return;
    Texture2D<float4> signal   = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float4> guide    = ResourceDescriptorHeap[PushU(2)];
    Texture2D<float> depth     = ResourceDescriptorHeap[PushU(3)];
    RWTexture2D<float4> outSig = ResourceDescriptorHeap[PushU(4)];
    const float d = depth.Load(int3(id.xy, 0));
    if (d <= 0.0)
    {
        outSig[id.xy] = float4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    const int2 size = (int2(g_View.viewport) + 1) / 2;
    const float z = GiViewZ(d);
    const float3 P = GiRay(float2(id.xy) + 0.5) * z;
    const float2 pos = (float2(id.xy) - 1.0) * 0.5;  // texel q sits on full-res pixel 2q + 1
    const int2 base = int2(floor(pos));
    const float2 f = pos - float2(base);
    const float invPlane = rcp(0.004 * z + 0.002);
    float4 sum = 0.0;
    float wSum = 0.0;
    [unroll]
    for (uint i = 0; i < 4u; ++i)
    {
        const int2 o = int2(i & 1u, i >> 1);
        const int2 p = clamp(base + o, 0, size - 1);
        const float4 pg = guide.Load(int3(p, 0));
        if (pg.z <= 0.0) continue;
        const float plane = abs(dot(OctDecode(pg.xy), GiPosition(p, pg.z) - P)) * invPlane;
        const float w = ((o.x != 0 ? f.x : 1.0 - f.x) * (o.y != 0 ? f.y : 1.0 - f.y) + 0.01) * (exp(-plane) + 1e-4 / (1.0 + abs(pg.z - z)));
        sum += signal.Load(int3(p, 0)) * w;
        wSum += w;
    }
    const float4 s = wSum > 0.0 ? sum / wSum : float4(0.0, 0.0, 0.0, 1.0);
    outSig[id.xy] = float4(max(s.rgb, 0.0), saturate(s.a));
}
