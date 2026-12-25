// =====================================================================================
// Phase 5 volumetric cloud passes (all compute):
//   CloudShapeNoiseCS   128^3 RGBA8  r: Perlin-Worley, gba: Worley fBm at 4 / 8 / 16 cells (tiling)
//   CloudDetailNoiseCS   32^3 RGBA8  rgb: Worley at 2 / 4 / 8 cells (tiling)
//   CloudWeatherCS      256^2 RGBA8  r: coverage, g: cloud type (tiling)
//     (the three above run once, at start-up)
//   CloudShadowCS       256^2 R16F   sun transmittance through the layer, every frame (near 16 km +
//                                    T7.4 far 64 km cascade)
//   CloudTraceCS        quarter res  ray march (density, sun + ambient lighting), jittered start: one
//                                    pixel of every 2x2 half-res block per frame (rotating offset)
//   CloudTemporalCS     half res     reprojection by cloud depth + neighbourhood clamp; fills the three
//                                    pixels not traced this frame from history
// Compositing (aerial perspective, depth test against the scene) is in AtmosphereApplyCS.
// =====================================================================================
#include "Clouds.hlsli"

// ---- tiling noise -------------------------------------------------------------------
uint3 Pcg3d(uint3 v)
{
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.z;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    return v;
}

float3 CellHash(int3 cell, int period, uint seed)
{
    const uint3 w = uint3((cell % period + period) % period);
    return float3(Pcg3d(w + seed * uint3(1013u, 7919u, 3571u))) * (1.0 / 4294967295.0);
}

// Inverted cellular noise (1 at feature points), periodic over the unit cube.
float Worley(float3 p, int period, uint seed)
{
    const float3 x = p * period;
    const int3 cell = int3(floor(x));
    const float3 f = x - float3(cell);
    float dMin = 1.0;
    [unroll] for (int z = -1; z <= 1; ++z)
    [unroll] for (int y = -1; y <= 1; ++y)
    [unroll] for (int xx = -1; xx <= 1; ++xx)
    {
        const int3 n = int3(xx, y, z);
        const float3 fp = float3(n) + CellHash(cell + n, period, seed);
        const float3 d = fp - f;
        dMin = min(dMin, dot(d, d));
    }
    return 1.0 - saturate(sqrt(dMin));
}

float WorleyFbm(float3 p, int period, uint seed)
{
    return Worley(p, period, seed) * 0.625 + Worley(p, period * 2, seed + 1u) * 0.25 + Worley(p, period * 4, seed + 2u) * 0.125;
}

// Gradient noise in [-1, 1], periodic over the unit cube.
float Perlin(float3 p, int period, uint seed)
{
    const float3 x = p * period;
    const int3 i = int3(floor(x));
    const float3 f = x - float3(i);
    const float3 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    float v[8];
    [unroll] for (uint k = 0; k < 8; ++k)
    {
        const int3 o = int3(k & 1u, (k >> 1) & 1u, (k >> 2) & 1u);
        const float3 g = normalize(CellHash(i + o, period, seed) * 2.0 - 1.0 + 1e-4);
        v[k] = dot(g, f - float3(o));
    }
    const float x00 = lerp(v[0], v[1], u.x), x10 = lerp(v[2], v[3], u.x);
    const float x01 = lerp(v[4], v[5], u.x), x11 = lerp(v[6], v[7], u.x);
    return lerp(lerp(x00, x10, u.y), lerp(x01, x11, u.y), u.z);
}

// fBm remapped to roughly [0, 1].
float PerlinFbm(float3 p, int period, uint octaves, uint seed)
{
    float sum = 0.0, amp = 0.5, norm = 0.0;
    int per = period;
    for (uint o = 0; o < octaves; ++o)
    {
        sum += Perlin(p, per, seed + o) * amp;
        norm += amp;
        amp *= 0.5;
        per *= 2;
    }
    return saturate(sum / norm * 0.85 + 0.5);
}

// push: [1] 3D UAV  [2] size
[numthreads(4, 4, 4)]
void CloudShapeNoiseCS(uint3 id : SV_DispatchThreadID)
{
    const uint size = PushU(2);
    if (any(id >= size)) return;
    const float3 p = (float3(id) + 0.5) / float(size);
    const float w4  = WorleyFbm(p, 4, 11u);
    const float w8  = WorleyFbm(p, 8, 21u);
    const float w16 = WorleyFbm(p, 16, 31u);
    const float perlin = PerlinFbm(p, 4, 6u, 41u);
    const float perlinWorley = saturate(CloudRemap(perlin, 0.0, 1.0, w4, 1.0));
    RWTexture3D<float4> outTex = ResourceDescriptorHeap[PushU(1)];
    outTex[id] = float4(perlinWorley, w4, w8, w16);
}

// push: [1] 3D UAV  [2] size
[numthreads(4, 4, 4)]
void CloudDetailNoiseCS(uint3 id : SV_DispatchThreadID)
{
    const uint size = PushU(2);
    if (any(id >= size)) return;
    const float3 p = (float3(id) + 0.5) / float(size);
    RWTexture3D<float4> outTex = ResourceDescriptorHeap[PushU(1)];
    outTex[id] = float4(Worley(p, 2, 51u), Worley(p, 4, 61u), Worley(p, 8, 71u), 1.0);
}

// T7.9 fog density noise: 64^3 R8, Perlin fBm (4 cells per tile, 4 octaves), contrast-stretched
// to roughly uniform [0, 1] like the old two-octave value noise it replaces. Runs once.
// push: [1] 3D UAV  [2] size
[numthreads(4, 4, 4)]
void FogNoiseCS(uint3 id : SV_DispatchThreadID)
{
    const uint size = PushU(2);
    if (any(id >= size)) return;
    const float3 p = (float3(id) + 0.5) / float(size);
    RWTexture3D<float> outTex = ResourceDescriptorHeap[PushU(1)];
    outTex[id] = saturate((PerlinFbm(p, 4, 4u, 111u) - 0.5) * 2.2 + 0.5);
}

// push: [1] 2D UAV  [2] size
[numthreads(8, 8, 1)]
void CloudWeatherCS(uint3 id : SV_DispatchThreadID)
{
    const uint size = PushU(2);
    if (any(id.xy >= size)) return;
    const float3 p = float3((float2(id.xy) + 0.5) / float(size), 0.5);
    // large weather systems (Perlin) broken into cells of cumulus (Worley)
    const float systems = PerlinFbm(p, 3, 4u, 81u);
    const float cells = WorleyFbm(p, 12, 91u);
    // spread to roughly uniform over [0, 1] so the coverage slider maps to the share of sky
    // (Perlin fBm sits near 0.5 with a small spread, hence the contrast stretch)
    const float coverage = saturate((systems - 0.5) * 3.0 + 0.5) * 0.65 + saturate((cells - 0.3) * 1.6) * 0.35;
    const float type = PerlinFbm(p, 2, 3u, 101u);
    RWTexture2D<float4> outTex = ResourceDescriptorHeap[PushU(1)];
    outTex[id.xy] = float4(saturate(coverage), type, 0.0, 1.0);
}

// ---- T7.3 cirrus ----------------------------------------------------------------------
// 2D gradient noise in [-1, 1], periodic over the unit square with its own period per axis
// (cells of any proportion).
float Perlin2(float2 p, int2 period, uint seed)
{
    const float2 x = p * float2(period);
    const int2 i = int2(floor(x));
    const float2 f = x - float2(i);
    const float2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    float v[4];
    [unroll] for (uint k = 0; k < 4; ++k)
    {
        const int2 o = int2(k & 1u, k >> 1);
        const int2 c = ((i + o) % period + period) % period;
        const float2 g = normalize(CellHash(int3(c, 0), 1 << 20, seed).xy * 2.0 - 1.0 + 1e-4);
        v[k] = dot(g, f - float2(o));
    }
    return lerp(lerp(v[0], v[1], u.x), lerp(v[2], v[3], u.x), u.y);
}

float Perlin2Fbm(float2 p, int2 period, uint octaves, uint seed)
{
    float sum = 0.0, amp = 0.5, norm = 0.0;
    int2 per = period;
    for (uint o = 0; o < octaves; ++o)
    {
        sum += Perlin2(p, per, seed + o) * amp;
        norm += amp;
        amp *= 0.5;
        per *= 2;
    }
    return sum / norm;  // ~[-0.7, 0.7]
}

// T26.16. High clouds are ice that falls out of small cells and is drawn out by the wind below them:
// a head with a tail that thins, crossed by others, in patches ("mare's tails"). So the cells are made
// first and then drawn out along a turning wind, each as far as it is there; nothing is stretched noise,
// which looks like the stroke of a brush. After the idea of line integral convolution (Cabral and
// Leedom 1993), with a kernel that goes one way and fades.
float2 CirrusWind(float2 p)
{
    const float turn = 1.1 * Perlin2(p, int2(2, 2), 601u) + 0.8 * Perlin2(p, int2(5, 5), 602u) + 0.35 * Perlin2(p, int2(13, 13), 603u);
    float2 d;
    sincos(turn * 1.5, d.y, d.x);
    return d;
}

float CirrusCells(float2 p)
{
    // Fine fBm, there only in patches of a few kilometres.
    const float fine = Perlin2Fbm(p, int2(52, 52), 4u, 611u), patches = Perlin2Fbm(p, int2(9, 9), 3u, 621u);
    const float s = saturate(fine * 1.7 + patches * 1.0 + 0.06);
    return s * s;
}

// 1024^2 RGBA8, tiling: r where there are clouds, g cells with their tails, b fine puffs, a short soft fibres.
// push: [1] UAV  [2] size
[numthreads(8, 8, 1)]
void CirrusNoiseCS(uint3 id : SV_DispatchThreadID)
{
    const uint size = PushU(2);
    if (any(id.xy >= size)) return;
    const float2 uv = (float2(id.xy) + 0.5) / float(size);
    const float systems = Perlin2Fbm(uv, int2(3, 3), 5u, 631u);
    const float coverage = saturate(systems * 1.5 + 0.5);

    // Against the wind to the cells this place gets its ice from; 2 to 9 km.
    const uint steps = 56;
    const float reach = lerp(0.04, 0.19, saturate(Perlin2Fbm(uv, int2(6, 6), 2u, 641u) * 1.4 + 0.5));
    float2 p = uv;
    float tail = 0.0, tailW = 0.0, soft = 0.0, softW = 0.0;
    [loop] for (uint i = 0; i < steps; ++i)
    {
        const float k = float(i) / float(steps);
        const float w = exp(-2.6 * k) * (1.0 - k);
        tail += w * CirrusCells(p);
        tailW += w;
        if (i < 14u)
        {
            soft += (1.0 - float(i) / 14.0) * saturate(Perlin2Fbm(p, int2(90, 90), 3u, 651u) * 1.5 + 0.5);
            softW += 1.0 - float(i) / 14.0;
        }
        p -= CirrusWind(p) * (reach / float(steps));
    }
    tail /= tailW;
    soft /= softW;
    const float puffs = saturate(WorleyFbm(float3(uv + 0.004 * float2(Perlin2(uv, int2(30, 30), 661u), Perlin2(uv, int2(30, 30), 662u)), 0.5), 48, 671u) * 1.5 - 0.25);
    RWTexture2D<float4> outTex = ResourceDescriptorHeap[PushU(1)];
    outTex[id.xy] = float4(coverage, saturate(tail * 2.0 - 0.03), puffs, saturate((soft - 0.5) * 2.2 + 0.5));
}

// Sun transmittance through the layer, from points on the cloud base plane.
// push: [1] UAV  [2] size  [3] cascade (0 near: cloudShadow, 1 far: cloudShadowFar, T7.4)
[numthreads(8, 8, 1)]
void CloudShadowCS(uint3 id : SV_DispatchThreadID)
{
    const uint size = PushU(2);
    if (any(id.xy >= size)) return;
    RWTexture2D<float> outTex = ResourceDescriptorHeap[PushU(1)];
    const float3 s = g_View.sunDirection.xyz;
    if (g_View.sunDirection.w <= 0.0 || s.y <= 0.01)
    {
        outTex[id.xy] = 1.0;
        return;
    }
    const bool isFar = PushU(3) != 0u;
    const float4 placement = isFar ? g_View.cloudShadowFar : g_View.cloudShadow;
    const float2 xz = placement.xy + (float2(id.xy) + 0.5) / float(size) * placement.z;
    const float3 p0 = float3(xz.x, g_View.cloudLayer.x, xz.y);
    const float len = min(g_View.cloudLayer.y / max(s.y, 0.08), 20000.0);
    const uint steps = isFar ? 12u : 24u;  // far texels are 250 m wide: half the steps is enough
    const float dt = len / float(steps);
    float od = 0.0;
    [loop] for (uint i = 0; i < steps; ++i)
    {
        const float3 p = p0 + s * ((float(i) + 0.5) * dt);
        od += CloudDensity(p, false) * dt;
    }
    // slightly softened: the shadow map texel (62 m near, 250 m far) is wider than cloud edges
    outTex[id.xy] = exp(-od * g_View.cloudLayer.w * 0.8);
}

float3 CloudRayDir(float2 uv)
{
    const float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
    const float4 p = mul(float4(ndc, 1e-4, 1.0), g_View.invViewProj);  // a point far away: next to the lens the digits run out high above the ground
    return normalize(p.xyz / p.w - g_View.cameraPos.xyz);
}

uint2 CloudTraceOffset(uint packed)
{
    return uint2(packed & 1u, (packed >> 1) & 1u);
}

// push: [1] colour UAV (rgb radiance, a transmittance)  [2] depth UAV (R32F, metres)
//       [3] scene depth SRV (full resolution)  [4] frame jitter  [5] raw width  [6] raw height
//       [7] half-res width  [8] half-res height  [9] this frame's offset in the 2x2 block (x | y << 1)
[numthreads(8, 8, 1)]
void CloudTraceCS(uint3 id : SV_DispatchThreadID)
{
    const uint2 dims = uint2(PushU(5), PushU(6));
    if (any(id.xy >= dims)) return;
    RWTexture2D<float4> outColor = ResourceDescriptorHeap[PushU(1)];
    RWTexture2D<float> outDepth = ResourceDescriptorHeap[PushU(2)];
    const uint2 halfDims = uint2(PushU(7), PushU(8));
    const uint2 hp = min(id.xy * 2u + CloudTraceOffset(PushU(9)), halfDims - 1u);
    const float2 uv = (float2(hp) + 0.5) / float2(halfDims);
    const float3 rd = CloudRayDir(uv);

    // Farthest scene depth under this half-res pixel (reversed Z: smallest value). Blocks
    // covered by geometry nearer than the clouds skip the march.
    float tLimit = 1e9;
    if (PushU(3) != kInvalidIndex)
    {
        Texture2D<float> depthTex = ResourceDescriptorHeap[PushU(3)];
        const int2 fullMax = int2(g_View.viewport) - 1;
        const int2 c = int2(hp) * 2;
        const float d = min(min(depthTex.Load(int3(min(c, fullMax), 0)), depthTex.Load(int3(min(c + int2(1, 0), fullMax), 0))),
                            min(depthTex.Load(int3(min(c + int2(0, 1), fullMax), 0)), depthTex.Load(int3(min(c + int2(1, 1), fullMax), 0))));
        if (d > 0.0)
        {
            const float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
            const float4 wp = mul(float4(ndc, d, 1.0), g_View.invViewProj);
            tLimit = length(wp.xyz / wp.w - g_View.cameraPos.xyz);
        }
    }
    const float ign = frac(52.9829189 * frac(dot(float2(hp), float2(0.06711056, 0.00583715))));
    // T7.6: inside the layer the froxel fog holds the cloud up to its range (viewZ, as FroxelWorldPos)
    const float tMin = CloudFroxelHandoff() ? (AirStart() + max(g_View.fogAlbedo.w, 1.0)) / max(dot(rd, g_View.cameraForward.xyz), 0.05) : 0.0;
    const CloudMarch m = MarchClouds(g_View.cameraPos.xyz, rd, tMin, tLimit, g_View.quality >> 22, frac(ign + PushF(4)), true, 5u, CloudSetupLighting(rd));
    outColor[id.xy] = float4(m.radiance, m.transmittance);
    outDepth[id.xy] = m.distance;
}

// push: [1] raw colour SRV (quarter res)  [2] raw depth SRV  [3] history colour SRV  [4] history depth SRV
//       [5] colour UAV (half res)  [6] depth UAV  [7] width  [8] height  [9] history valid
//       [10] this frame's trace offset (x | y << 1)  [11] raw width  [12] raw height
[numthreads(8, 8, 1)]
void CloudTemporalCS(uint3 id : SV_DispatchThreadID)
{
    const uint2 dims = uint2(PushU(7), PushU(8));
    if (any(id.xy >= dims)) return;
    Texture2D<float4> raw = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float> rawDepth = ResourceDescriptorHeap[PushU(2)];
    RWTexture2D<float4> outColor = ResourceDescriptorHeap[PushU(5)];
    RWTexture2D<float> outDepth = ResourceDescriptorHeap[PushU(6)];
    const int2 rawMax = int2(PushU(11), PushU(12)) - 1;
    const int2 q = min(int2(id.xy) >> 1, rawMax);
    const bool traced = all((id.xy & 1u) == CloudTraceOffset(PushU(10)));
    const float4 cur = raw.Load(int3(q, 0));
    const float curD = rawDepth.Load(int3(q, 0));

    // neighbourhood of this frame's samples (each covers a 2x2 half-res block)
    float4 mn = cur, mx = cur;
    [unroll] for (int y = -1; y <= 1; ++y)
    [unroll] for (int x = -1; x <= 1; ++x)
    {
        const float4 s = raw.Load(int3(clamp(q + int2(x, y), int2(0, 0), rawMax), 0));
        mn = min(mn, s);
        mx = max(mx, s);
    }

    float4 result = cur;
    float resultD = curD;
    if (PushU(9) != 0u && PushU(3) != kInvalidIndex)
    {
        const float2 uv = (float2(id.xy) + 0.5) / float2(dims);
        const float3 rd = CloudRayDir(uv);
        const float3 P = g_View.cameraPos.xyz + rd * curD;
        const float4 clip = mul(float4(P, 1.0), g_View.prevViewProj);
        if (clip.w > 0.0)
        {
            const float2 prevUv = clip.xy / clip.w * float2(0.5, -0.5) + 0.5;
            if (all(prevUv > 0.0) && all(prevUv < 1.0))
            {
                Texture2D<float4> hist = ResourceDescriptorHeap[PushU(3)];
                Texture2D<float> histD = ResourceDescriptorHeap[PushU(4)];
                // widen the box a little: the samples are sparse and jittered
                const float4 pad = (mx - mn) * 0.25 + 0.002;
                const float4 h = clamp(hist.SampleLevel(g_LinearClamp, prevUv, 0), mn - pad, mx + pad);
                const float hD = histD.SampleLevel(g_LinearClamp, prevUv, 0);
                // a pixel is traced every 4th frame: blend its new sample in harder, and let
                // the other three carry the (clamped) history
                // T26.16: while the picture moves the history is a little off everywhere: more of this frame, between
                // its samples where there is none, or their pattern shows.
                const float moving = saturate(length((prevUv - uv) * float2(dims)) * 0.5);
                const float2 rawUv = (float2(int2(id.xy) - int2(CloudTraceOffset(PushU(10)))) * 0.5 + 0.5) / float2(rawMax + 1);
                float4 now = traced ? cur : raw.SampleLevel(g_LinearClamp, rawUv, 0);
                if (moving > 0.0)
                {
                    const float2 e = 0.75 / float2(rawMax + 1);
                    const float4 around = raw.SampleLevel(g_LinearClamp, rawUv + e, 0) + raw.SampleLevel(g_LinearClamp, rawUv - e, 0)
                                        + raw.SampleLevel(g_LinearClamp, rawUv + float2(e.x, -e.y), 0) + raw.SampleLevel(g_LinearClamp, rawUv + float2(-e.x, e.y), 0);
                    now = lerp(now, around * 0.25, moving * 0.85);
                }
                const float keep = lerp(traced ? 0.7 : 1.0, 0.72, moving);
                result  = lerp(now, h, keep);
                resultD = lerp(curD, hD, traced ? 0.7 : 1.0);
            }
        }
    }
    outColor[id.xy] = result;
    outDepth[id.xy] = resultD;
}
