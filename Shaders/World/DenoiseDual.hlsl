// =====================================================================================
// T9.7: the SVGF-style denoiser of Denoise.hlsl for two full-resolution signals that share one guide
// (direct diffuse + specular of the ReSTIR passes). The guide is the packed surface (ReStir.hlsl) and depth;
// last frame's depth sits in the reservoirs. Variance travels in each signal's alpha and is filtered
// along with it (Schied et al. 2017), so later a-trous levels blur less where the noise is gone.
// =====================================================================================
#include "GiCommon.hlsli"
#include "ReStirCommon.hlsli"

static const float kDdMaxDiffuse = 40.0, kDdMaxSpecular = 32.0;  // history length in frames

// push: [1] raw diffuse SRV  [2] raw specular SRV  [3] surface SRV  [4] depth SRV  [5] velocity SRV
//       [6] previous surface SRV  [7] previous reservoir SRV  [8] diffuse history SRV  [9] specular history SRV
//       [10] length history SRV  [11] diffuse UAV  [12] specular UAV  [13] length UAV  [14] 1 = history valid
[numthreads(8, 8, 1)]
void DualTemporalCS(uint3 id : SV_DispatchThreadID)
{
    const int2 q = int2(id.xy);
    const int2 size = int2(g_View.viewport);
    if (any(q >= size)) return;
    Texture2D<float4> rawD    = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float4> rawS    = ResourceDescriptorHeap[PushU(2)];
    Texture2D<uint2> surfTex  = ResourceDescriptorHeap[PushU(3)];
    Texture2D<float> depth    = ResourceDescriptorHeap[PushU(4)];
    RWTexture2D<float4> outD  = ResourceDescriptorHeap[PushU(11)];
    RWTexture2D<float4> outS  = ResourceDescriptorHeap[PushU(12)];
    RWTexture2D<float> outLen = ResourceDescriptorHeap[PushU(13)];
    const float d = depth.Load(int3(q, 0));
    if (d <= 0.0)
    {
        outD[q]   = 0.0;
        outS[q]   = 0.0;
        outLen[q] = 0.0;
        return;
    }
    const float z = GiViewZ(d);
    const float3 N = RsNormal(surfTex.Load(int3(q, 0)).x);
    float3 curD = rawD.Load(int3(q, 0)).rgb, curS = rawS.Load(int3(q, 0)).rgb;

    float4 histD = 0.0, histS = 0.0;
    float histLen = 0.0, wSum = 0.0;
    if (PushU(14) != 0u)
    {
        Texture2D<float2> velocity = ResourceDescriptorHeap[PushU(5)];
        Texture2D<uint2> prevSurf  = ResourceDescriptorHeap[PushU(6)];
        Texture2D<uint2> prevRes   = ResourceDescriptorHeap[PushU(7)];
        Texture2D<float4> histDTex = ResourceDescriptorHeap[PushU(8)];
        Texture2D<float4> histSTex = ResourceDescriptorHeap[PushU(9)];
        Texture2D<float> histLTex  = ResourceDescriptorHeap[PushU(10)];
        const float3 P = GiRay(float2(q) + 0.5) * z + g_View.cameraPos.xyz;
        const float zPrev = mul(float4(P, 1.0), g_View.prevViewProj).w;
        const float2 pos = float2(q) + velocity.Load(int3(q, 0)) * g_View.viewport;
        const int2 base = int2(floor(pos));
        const float2 f = pos - float2(base);
        [unroll]
        for (uint i = 0; i < 4u; ++i)
        {
            const int2 o = int2(i & 1u, i >> 1);
            const int2 p = base + o;
            if (any(p < 0) || any(p >= size)) continue;
            const float pz = RsUnpackZ(prevRes.Load(int3(p, 0)).y);
            if (pz <= 0.0 || abs(pz - zPrev) > 0.05 * zPrev + 0.03 || dot(RsNormal(prevSurf.Load(int3(p, 0)).x), N) < 0.8) continue;
            const float w = (o.x != 0 ? f.x : 1.0 - f.x) * (o.y != 0 ? f.y : 1.0 - f.y);
            histD   += histDTex.Load(int3(p, 0)) * w;
            histS   += histSTex.Load(int3(p, 0)) * w;
            histLen += histLTex.Load(int3(p, 0)) * w;
            wSum    += w;
        }
    }

    // Neighbourhood of the raw signals on the same surface: 5x5 checkerboard, 13 taps.
    float3 d1 = 0.0, d2 = 0.0, s1 = 0.0, s2 = 0.0;
    float2 l1 = 0.0, l2 = 0.0;
    float2 lMax = 0.0;
    float count = 0.0;
    [unroll]
    for (int y = -2; y <= 2; ++y)
    {
        [unroll]
        for (int x = -2; x <= 2; ++x)
        {
            if (((x + y) & 1) != 0) continue;
            const int2 p = clamp(q + int2(x, y), 0, size - 1);
            if (abs(GiViewZ(depth.Load(int3(p, 0))) - z) > 0.05 * z) continue;
            const float3 a = rawD.Load(int3(p, 0)).rgb, b = rawS.Load(int3(p, 0)).rgb;
            const float2 l = float2(GiLuma(a), GiLuma(b));
            d1 += a; d2 += a * a;
            s1 += b; s2 += b * b;
            l1 += l; l2 += l * l;
            if (x != 0 || y != 0) lMax = max(lMax, l);
            count += 1.0;
        }
    }
    d1 /= count; d2 /= count; s1 /= count; s2 /= count; l1 /= count; l2 /= count;
    // Fireflies: no pixel may outshine all its neighbours.
    curD *= min(1.0, (lMax.x + 1e-5) / max(GiLuma(curD), 1e-5));
    curS *= min(1.0, (lMax.y + 1e-5) / max(GiLuma(curS), 1e-5));
    const float2 spatialVar = max(l2 - l1 * l1, 0.0);
    if (wSum < 0.05)
    {
        const float2 var = max(spatialVar, 0.01 * l1 * l1);
        outD[q]   = float4(curD, var.x);
        outS[q]   = float4(curS, var.y);
        outLen[q] = 1.0 / 255.0;
        return;
    }
    histD /= wSum;
    histS /= wSum;
    const float len = histLen / wSum * 255.0;
    const float3 sigD = sqrt(max(d2 - d1 * d1, 0.0)), sigS = sqrt(max(s2 - s1 * s1, 0.0));
    const float3 clD = clamp(histD.rgb, d1 - 1.5 * sigD, d1 + 1.5 * sigD);
    const float3 clS = clamp(histS.rgb, s1 - 1.5 * sigS, s1 + 1.5 * sigS);
    // Clamped history is stale: forget part of it, so a light that moved or was switched comes through.
    const float drift = abs(GiLuma(clD) - GiLuma(histD.rgb)) / max(sqrt(spatialVar.x), 0.02 * l1.x + 1e-5);
    const float newLen = min(len / (1.0 + drift) + 1.0, kDdMaxDiffuse);
    const float2 alpha = float2(1.0 / newLen, 1.0 / min(newLen, kDdMaxSpecular));
    const float2 dl = float2(GiLuma(curD) - GiLuma(clD), GiLuma(curS) - GiLuma(clS));
    const float2 temporalVar = (1.0 - alpha) * (float2(histD.a, histS.a) + alpha * dl * dl);
    const float2 var = lerp(spatialVar, temporalVar, saturate((newLen - 1.0) / 6.0));
    outD[q]   = float4(lerp(clD, curD, alpha.x), var.x);
    outS[q]   = float4(lerp(clS, curS, alpha.y), var.y);
    outLen[q] = newLen / 255.0;
}

// push: [1] diffuse SRV  [2] specular SRV  [3] surface SRV  [4] depth SRV  [5] diffuse UAV  [6] specular UAV  [7] step (pixels)
[numthreads(8, 8, 1)]
void DualAtrousCS(uint3 id : SV_DispatchThreadID)
{
    const int2 q = int2(id.xy);
    const int2 size = int2(g_View.viewport);
    if (any(q >= size)) return;
    Texture2D<float4> inD    = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float4> inS    = ResourceDescriptorHeap[PushU(2)];
    Texture2D<uint2> surfTex = ResourceDescriptorHeap[PushU(3)];
    Texture2D<float> depth   = ResourceDescriptorHeap[PushU(4)];
    RWTexture2D<float4> outD = ResourceDescriptorHeap[PushU(5)];
    RWTexture2D<float4> outS = ResourceDescriptorHeap[PushU(6)];
    const int stepPx = int(PushU(7));
    const float d = depth.Load(int3(q, 0));
    const float4 cD = inD.Load(int3(q, 0)), cS = inS.Load(int3(q, 0));
    if (d <= 0.0)
    {
        outD[q] = cD;
        outS[q] = cS;
        return;
    }
    const float z = GiViewZ(d);
    const uint2 surf = surfTex.Load(int3(q, 0));
    const float3 N = RsNormal(surf.x), Ng = RsFaceNormal(surf.y);
    const float3 P = GiRay(float2(q) + 0.5) * z;
    const float2 lc = float2(GiLuma(cD.rgb), GiLuma(cS.rgb));

    // Average the variance with the direct neighbours: one pixel's estimate is too noisy to steer the filter.
    static const int2 cross4[4] = { int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1) };
    float2 var = float2(cD.a, cS.a) * 0.5;
    [unroll]
    for (uint k = 0; k < 4u; ++k)
    {
        const int2 p = clamp(q + cross4[k], 0, size - 1);
        var += float2(inD.Load(int3(p, 0)).a, inS.Load(int3(p, 0)).a) * 0.125;
    }
    const float2 invL = rcp(3.0 * sqrt(var) + 0.01 * lc + 1e-5);
    const float invPlane = rcp(z * float(stepPx) * 2.0 * g_View.invViewport.y / g_View.jitter.w + 0.002);
    // Smooth surfaces keep a sharp highlight: the specular filter narrows with roughness.
    const float specWidth = saturate(RsRoughness(surf.y) * 3.0);

    float4 sumD = cD, sumS = cS;
    float2 wSum = 1.0;
    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            if (x == 0 && y == 0) continue;
            const int2 p = q + int2(x, y) * stepPx;
            if (any(p < 0) || any(p >= size)) continue;
            const float pd = depth.Load(int3(p, 0));
            if (pd <= 0.0) continue;
            const float plane = abs(dot(Ng, GiRay(float2(p) + 0.5) * GiViewZ(pd) - P)) * invPlane;
            const float nn = pow(saturate(dot(N, RsNormal(surfTex.Load(int3(p, 0)).x))), 64.0);
            const float4 a = inD.Load(int3(p, 0)), b = inS.Load(int3(p, 0));
            const float base = (x == 0 || y == 0 ? 0.6667 : 0.4444) * nn * exp(-plane);
            const float2 w = base * exp(-abs(float2(GiLuma(a.rgb), GiLuma(b.rgb)) - lc) * invL) * float2(1.0, specWidth);
            sumD += float4(a.rgb * w.x, a.a * w.x * w.x);
            sumS += float4(b.rgb * w.y, b.a * w.y * w.y);
            wSum += w;
        }
    }
    outD[q] = float4(sumD.rgb / wSum.x, sumD.a / (wSum.x * wSum.x));
    outS[q] = float4(sumS.rgb / wSum.y, sumS.a / (wSum.y * wSum.y));
}
