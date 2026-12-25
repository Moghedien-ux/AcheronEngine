// =====================================================================================
// Screen-Space Subsurface Scattering (Phase 8, T8.2)
// Separable 2-pass compute filter using Burley's Normalized Diffusion profile:
//   * Christensen & Burley 2015 ("Approximate Reflectance Profiles for Efficient SSS")
//   * Jimenez et al. 2015 ("Separable Subsurface Scattering")
//   * Golubev 2018 (SIGGRAPH, "Efficient SSSS Using Burley's Normalized Diffusion")
//
// Filters ONLY the diffuse irradiance buffer (specular & emissive stay crisp in
// SceneColor). Uses exact analytical 1D Burley CDF bin integration over quadratic
// non-uniform taps, per-material RGB scatter color & world radius, subsurface stencil
// masking, and depth-aware silhouette/curvature rejection.
// =====================================================================================
#include "WorldShared.hlsli"

// Maps material subsurfaceRadius in [0, 1] to Burley shape parameter d (metres).
// At subsurfaceRadius = 1.0 and subsurfaceColor.r = 0.95, d.r = 0.033 m and the
// 3.5*d diffusion footprint extends ~11.5 cm along the surface (soft red bleeding).
static const float kSssWorldRadiusScale = 0.035;
static const float kSssMaxPixelRadius   = 48.0;
static const uint  kSssPairCount        = 4u;  // 1 center + 4 pairs = 9 taps per pass (T8.2 budget: was 6)

// Normalized quadratic bin centers u_k = (k / 4)^2, k = 0..4
static const float kSssU[5] = {
    0.0000,
    0.0625,
    0.2500,
    0.5625,
    1.0000
};

// Analytical CDF of the 1D Burley normalized diffusion kernel:
//   p(x; d) = (exp(-|x|/d) + exp(-|x|/(3d))) / (8d),  integral_{-inf}^{+inf} p(x) dx = 1
//   F(x; d) = integral_0^x p(t; d) dt = 0.5 - 0.125 * exp(-x/d) - 0.375 * exp(-x/(3d))
float3 BurleyCdf1D(float x, float3 d)
{
    const float3 invD = rcp(d);
    return 0.5 - 0.125 * exp(-x * invD) - 0.375 * exp(-x * (invD * (1.0 / 3.0)));
}

// Deterministic spatial Interleaved Gradient Noise (Jimenez 2014) in [0, 1).
float InterleavedGradientNoise(uint2 xy)
{
    return frac(52.9829189 * frac(dot(float2(xy), float2(0.06711056, 0.00583715))));
}

// Tap source: rgb = diffuse irradiance, a = linear view depth. Horizontal reads the resolve
// output, whose alpha is only valid where the mask says SSS (2 loads per tap). Vertical reads
// the H output, which writes a = 0 for every non-SSS pixel (1 load per tap).
struct SssTaps
{
    Texture2D<float4> irrZ;
    Texture2D<float4> mask;
    bool useMask;
};

// Returns false for non-SSS taps.
bool FetchTap(SssTaps t, int2 sxy, out float3 irr, out float z)
{
    irr = 0.0;
    z = 0.0;
    if (t.useMask && t.mask.Load(int3(sxy, 0)).a <= 0.0) return false;
    const float4 p = t.irrZ.Load(int3(sxy, 0));
    irr = p.rgb;
    z = p.a;
    return p.a > 0.0;
}

float3 FilterBurley1D(uint2 xy, int2 dir, float projScale, float viewportExtent,
                      SssTaps taps, float3 centerIrr, float centerZ, float4 mask)
{
    const float pixelsPerMeter = (0.5 * viewportExtent * projScale) / max(centerZ, 1e-4);

    // Per-channel Burley shape parameter d (metres) from material scatter color & radius.
    const float3 sssCol = max(mask.rgb, 0.004);
    const float worldRadius = mask.a * kSssWorldRadiusScale;
    const float3 d = max(sssCol * worldRadius, 1e-4);
    const float maxD = max(d.r, max(d.g, d.b));
    const float maxWorldR = 3.5 * maxD;
    const float maxPx = min(maxWorldR * pixelsPerMeter, kSssMaxPixelRadius);

    // Sub-pixel kernel: skip neighbor taps completely.
    if (maxPx < 0.75) return centerIrr;

    const float rMax = maxPx / max(pixelsPerMeter, 1e-4);
    const int2 maxCoord = int2(g_View.viewport) - 1;
    const float ign = InterleavedGradientNoise(xy + (dir.y != 0 ? uint2(17u, 31u) : uint2(0u, 0u)));
    const float jitterFrac = 0.5 + 0.30 * (ign - 0.5);

    // Center bin [-a1, +a1]: exact analytical integral prevents aliasing when d_B << 1 px.
    const float a1 = 0.5 * kSssU[1] * rMax;
    const float3 wCenter = max(2.0 * BurleyCdf1D(a1, d), 1e-5);
    float3 sumIrr = centerIrr * wCenter;
    float3 sumW   = wCenter;

    const float silLo = 1.2 * maxWorldR;
    const float silHi = 2.6 * maxWorldR;
    const float3 inv3D = rcp(3.0 * d);

    [unroll]
    for (uint k = 1u; k <= kSssPairCount; ++k)
    {
        const float a = 0.5 * (kSssU[k - 1u] + kSssU[k]) * rMax;
        const float b = (k == kSssPairCount ? 1.0 : 0.5 * (kSssU[k] + kSssU[k + 1u])) * rMax;
        const float3 wBin = max(BurleyCdf1D(b, d) - BurleyCdf1D(a, d), 0.0);
        const float offsetPx = max(lerp(a, b, jitterFrac) * pixelsPerMeter, 1.0);
        const int stepPx = int(round(offsetPx));

        [unroll]
        for (int sgn = -1; sgn <= 1; sgn += 2)
        {
            const int2 sxy = clamp(int2(xy) + dir * (stepPx * sgn), int2(0, 0), maxCoord);
            float3 sIrr;
            float sZ;
            if (FetchTap(taps, sxy, sIrr, sZ))
            {
                const float dz = abs(sZ - centerZ);
                const float silGuard = 1.0 - smoothstep(silLo, silHi, dz);
                const float3 w = wBin * (exp(-dz * inv3D) * silGuard);
                sumIrr += sIrr * w;
                sumW   += w;
            }
        }
    }

    return sumIrr / max(sumW, 1e-6);
}

// push: [1] sssDiffuse SRV (rgb irr, a linear depth)  [2] sssMask SRV  [3] sssTemp UAV (RGBA16F)  [4] width  [5] height
[numthreads(32, 4, 1)]
void SssHorizontalCS(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= PushU(4) || id.y >= PushU(5)) return;
    Texture2D<float4> sssMask = ResourceDescriptorHeap[PushU(2)];
    RWTexture2D<float4> outTmp = ResourceDescriptorHeap[PushU(3)];
    const float4 mask = sssMask.Load(int3(id.xy, 0));
    // Non-SSS pixels still write a = 0 so the vertical pass can test the temp texture alone.
    if (mask.a <= 0.0) { outTmp[id.xy] = 0.0; return; }

    SssTaps taps;
    taps.irrZ    = ResourceDescriptorHeap[PushU(1)];
    taps.mask    = sssMask;
    taps.useMask = true;
    const float4 center = taps.irrZ.Load(int3(id.xy, 0));
    const float3 filtered = FilterBurley1D(id.xy, int2(1, 0), g_View.jitter.z, g_View.viewport.x,
                                           taps, center.rgb, center.a, mask);
    outTmp[id.xy] = float4(filtered, center.a);
}

// push: [1] sssTemp SRV  [2] sssMask SRV  [3] sssAlbedo SRV  [4] sceneColor UAV  [5] width  [6] height
[numthreads(4, 32, 1)]
void SssVerticalCS(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= PushU(5) || id.y >= PushU(6)) return;
    SssTaps taps;
    taps.irrZ    = ResourceDescriptorHeap[PushU(1)];
    taps.mask    = ResourceDescriptorHeap[PushU(2)];
    taps.useMask = false;
    const float4 center = taps.irrZ.Load(int3(id.xy, 0));
    if (center.a <= 0.0) return;

    Texture2D<float4> sssAlbedo  = ResourceDescriptorHeap[PushU(3)];
    RWTexture2D<float4> outColor = ResourceDescriptorHeap[PushU(4)];
    const float3 filteredIrr = FilterBurley1D(id.xy, int2(0, 1), g_View.jitter.w, g_View.viewport.y,
                                              taps, center.rgb, center.a, taps.mask.Load(int3(id.xy, 0)));
    const float3 albedoScale = sssAlbedo.Load(int3(id.xy, 0)).rgb;
    const float4 specEmissive = outColor[id.xy];
    outColor[id.xy] = float4(specEmissive.rgb + filteredIrr * albedoScale, specEmissive.a);
}
