// =====================================================================================
// T9.8 hybrid reflections: classify -> trace -> reproject.
//   ReflPyramidCS   nearest-depth pyramid (the occlusion Hi-Z keeps the farthest depth)
//   ReflInitCS      resets the counters
//   ReflClassifyCS  picks the pixels that get a ray (all of them when smooth, one per 2x2 quad when
//                   glossy) and the 8x8 tiles the denoiser has to touch
//   ReflArgsCS      counters -> indirect dispatch arguments
//   ReflTraceCS     hierarchical depth march; a hit reads last frame's lit colour, a miss goes on a list
//   ReflRaysCS      one DXR ray per miss. A hit the screen also shows takes the colour from there
//   ReflResolveCS   re-uses the rays of the neighbours, weighted by this pixel's GGX lobe
//   ReflTemporalCS  history at the reflected image's motion (smooth) or the surface's (glossy)
//   ReflAtrousCS    two roughness-scaled a-trous levels
//   ReflCompositeCS radiance * factor, added to the scene colour
// Sources: Uludag, "Hi-Z Screen-Space Cone-Traced Reflections" (GPU Pro 5); Stachowiak, "Stochastic
// Screen-Space Reflections" (SIGGRAPH Advances 2015); Dupuy and Benyoub, "Sampling Visible GGX Normals
// with Spherical Caps" (HPG 2023); Schied et al., SVGF (HPG 2017). The screen/ray split with a
// confidence test follows Acheron v15's Ssr.hlsl.
// Positions are relative to the camera. Ray data: radiance RGBA16F (a = hit distance), ray RG32_UINT
// (x = octahedral direction 16+16, y = pdf as half float, 0 = no ray here).
// =====================================================================================
#include "GiCommon.hlsli"
#include "RtHit.hlsli"
#include "ReflectCommon.hlsli"

static const float kRfFullRate  = 0.12;   // up to this roughness every pixel traces its own ray
static const float kRfMirror    = 0.06;   // up to this roughness the pixel's own ray is the answer
static const float kRfTail      = 0.92;   // share of the GGX lobe that is sampled: the tail is mostly noise
static const uint  kRfNoPixel   = 0xFFFFFFFFu;
static const uint  kRfMaxLevel  = 6u;     // pyramid levels 1..6 (2 .. 64 pixels), level 0 = the depth buffer
static const float kRfFarT      = 1000.0; // hit distance of the sky

struct RfSurface
{
    float3 P;
    float z;
    float3 n, v;
    float roughness;
    bool reflective;
};

RfSurface RfLoad(int2 px, Texture2D<uint2> surfTex, Texture2D<float> depth)
{
    RfSurface s = (RfSurface)0;
    const float d = depth.Load(int3(px, 0));
    if (d <= 0.0) return s;
    const uint2 p = surfTex.Load(int3(px, 0));
    s.z = GiViewZ(d);
    s.P = GiRay(float2(px) + 0.5) * s.z;
    s.v = -normalize(s.P);
    s.n = RfNormal(p);
    s.roughness  = RfRoughness(p);
    s.reflective = RfReflective(p);
    return s;
}

// ---- nearest-depth pyramid ----------------------------------------------------------
// push: [1] source SRV (depth) or UAV  [2] destination UAV  [3] source w  [4] source h  [5] 1 = source is the depth buffer
[numthreads(8, 8, 1)]
void ReflPyramidCS(uint3 id : SV_DispatchThreadID)
{
    const int2 last = int2(PushU(3), PushU(4)) - 1;
    const int2 b = int2(id.xy) * 2;
    RWTexture2D<float> dst = ResourceDescriptorHeap[PushU(2)];
    float4 d;
    if (PushU(5) != 0u)
    {
        Texture2D<float> src = ResourceDescriptorHeap[PushU(1)];
        d = float4(src.Load(int3(min(b, last), 0)), src.Load(int3(min(b + int2(1, 0), last), 0)),
                   src.Load(int3(min(b + int2(0, 1), last), 0)), src.Load(int3(min(b + 1, last), 0)));
    }
    else
    {
        RWTexture2D<float> src = ResourceDescriptorHeap[PushU(1)];
        d = float4(src[min(b, last)], src[min(b + int2(1, 0), last)], src[min(b + int2(0, 1), last)], src[min(b + 1, last)]);
    }
    dst[id.xy] = max(max(d.x, d.y), max(d.z, d.w));  // reversed-Z: larger = nearer
}

// ---- classify -------------------------------------------------------------------------
// Counter buffer: [0..2] ray dispatch, [3..5] tile dispatch, [6] rays, [7] tiles.
// push: [1] counter UAV
[numthreads(1, 1, 1)]
void ReflInitCS()
{
    RWStructuredBuffer<uint> c = ResourceDescriptorHeap[PushU(1)];
    c[0] = 0u; c[1] = 1u; c[2] = 1u;
    c[3] = 0u; c[4] = 1u; c[5] = 1u;
    c[6] = 0u; c[7] = 0u;
}

groupshared uint s_tileUsed;

// push: [1] surface SRV  [2] depth SRV  [3] ray list UAV  [4] tile list UAV  [5] counter UAV  [6] ray UAV
[numthreads(8, 8, 1)]
void ReflClassifyCS(uint3 id : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
    if (gi == 0u) s_tileUsed = 0u;
    GroupMemoryBarrierWithGroupSync();
    const int2 px = int2(id.xy);
    RWStructuredBuffer<uint> counters = ResourceDescriptorHeap[PushU(5)];
    bool wants = false;
    if (all(px < int2(g_View.viewport)))
    {
        Texture2D<uint2> surfTex = ResourceDescriptorHeap[PushU(1)];
        Texture2D<float> depth   = ResourceDescriptorHeap[PushU(2)];
        RWTexture2D<uint2> outRay = ResourceDescriptorHeap[PushU(6)];
        outRay[px] = 0u;
        const uint2 p = surfTex.Load(int3(px, 0));
        if (depth.Load(int3(px, 0)) > 0.0 && RfReflective(p))
        {
            uint dummy;
            InterlockedOr(s_tileUsed, 1u, dummy);
            // Glossy: one ray per quad, a different pixel each frame. The lobe of a glossy pixel covers its neighbours' rays.
            static const uint order[4] = { 0u, 3u, 1u, 2u };
            const uint turn = order[(g_View.frameIndex + MlHash(uint(px.x >> 1) + (uint(px.y >> 1) << 16))) & 3u];
            wants = RfRoughness(p) <= kRfFullRate || (uint(px.x & 1) | (uint(px.y & 1) << 1)) == turn;
        }
    }
    const uint n = WaveActiveCountBits(wants);
    uint base = 0u;
    if (WaveIsFirstLane() && n > 0u) InterlockedAdd(counters[6], n, base);
    base = WaveReadLaneFirst(base) + WavePrefixCountBits(wants);
    if (wants)
    {
        RWStructuredBuffer<uint> rays = ResourceDescriptorHeap[PushU(3)];
        rays[base] = id.x | (id.y << 16);
    }
    GroupMemoryBarrierWithGroupSync();
    if (gi == 0u && s_tileUsed != 0u)
    {
        RWStructuredBuffer<uint> tiles = ResourceDescriptorHeap[PushU(4)];
        uint slot;
        InterlockedAdd(counters[7], 1u, slot);
        tiles[slot] = gid.x | (gid.y << 16);
    }
}

// Pads the ray list to whole groups of 64 so a trace group never needs the count.
// push: [1] counter UAV  [2] ray list UAV
[numthreads(64, 1, 1)]
void ReflArgsCS(uint3 id : SV_DispatchThreadID)
{
    RWStructuredBuffer<uint> c = ResourceDescriptorHeap[PushU(1)];
    RWStructuredBuffer<uint> rays = ResourceDescriptorHeap[PushU(2)];
    const uint count = c[6], groups = (count + 63u) / 64u;
    if (count + id.x < groups * 64u) rays[count + id.x] = kRfNoPixel;
    if (id.x == 0u)
    {
        c[0] = groups;
        c[3] = c[7];
    }
}

// ---- ray generation -------------------------------------------------------------------
float RfD(float nh, float a2)
{
    const float d = nh * nh * (a2 - 1.0) + 1.0;
    return a2 / (kPi * d * d);
}

float RfLambda(float c, float a2) { return sqrt(a2 + (1.0 - a2) * c * c); }

// Low-discrepancy over time (R2 sequence), hashed over space.
float2 RfRandom(int2 px)
{
    const uint h = MlHash(uint(px.x) + MlHash(uint(px.y)));
    return frac(float2(h & 0xFFFFu, h >> 16) / 65536.0 + float(g_View.frameIndex & 1023u) * float2(0.75487766, 0.56984029));
}

// Face normal from the depth buffer: rays must not start into the surface when a normal map tilts them.
float3 RfFaceNormal(int2 px, float3 P, float z, Texture2D<float> depth)
{
    const int2 maxPx = int2(g_View.viewport) - 1;
    const int2 l = max(px - int2(1, 0), 0), r = min(px + int2(1, 0), maxPx);
    const int2 u = max(px - int2(0, 1), 0), b = min(px + int2(0, 1), maxPx);
    const float zl = GiViewZ(depth.Load(int3(l, 0))), zr = GiViewZ(depth.Load(int3(r, 0)));
    const float zu = GiViewZ(depth.Load(int3(u, 0))), zb = GiViewZ(depth.Load(int3(b, 0)));
    const float3 dx = (abs(zr - z) < abs(z - zl) && r.x > px.x) || l.x == px.x ? GiRay(float2(r) + 0.5) * zr - P : P - GiRay(float2(l) + 0.5) * zl;
    const float3 dy = (abs(zb - z) < abs(z - zu) && b.y > px.y) || u.y == px.y ? GiRay(float2(b) + 0.5) * zb - P : P - GiRay(float2(u) + 0.5) * zu;
    float3 N = cross(dx, dy);
    N *= rsqrt(max(dot(N, N), 1e-20));
    return dot(N, P) > 0.0 ? -N : N;
}

// Reflects the view vector about a visible GGX normal. pdf is per solid angle of the reflected ray.
float3 RfSampleRay(RfSurface s, float3 ng, float2 xi, out float pdf)
{
    pdf = 1.0;
    float3 dir;
    const float nv = max(dot(s.n, s.v), 1e-3);
    if (s.roughness <= kRfMirror) dir = reflect(-s.v, s.n);
    else
    {
        const float a = s.roughness * s.roughness, a2 = a * a;
        const float3 up = abs(s.n.y) < 0.999 ? float3(0, 1, 0) : float3(1, 0, 0);
        const float3 T = normalize(cross(up, s.n)), B = cross(s.n, T);
        const float3 vl = float3(dot(s.v, T), dot(s.v, B), nv);
        const float3 i = normalize(float3(a * vl.xy, vl.z));
        const float phi = 2.0 * kPi * xi.x;
        const float cz = 1.0 - xi.y * kRfTail * (1.0 + i.z);
        const float sz = sqrt(saturate(1.0 - cz * cz));
        const float3 c = float3(sz * cos(phi), sz * sin(phi), cz) + i;
        const float3 hl = normalize(float3(a * c.xy, max(c.z, 1e-4)));
        const float3 h = T * hl.x + B * hl.y + s.n * hl.z;
        dir = reflect(-s.v, h);
        pdf = RfD(hl.z, a2) / (2.0 * (nv + RfLambda(nv, a2)));  // G1 * D / (4 n.v)
    }
    // Tilted below the face: bend the ray back to just above it.
    const float up = dot(dir, ng);
    if (up < 0.02) dir = normalize(dir + ng * (0.02 - up));
    return normalize(dir);
}

// ---- screen trace -----------------------------------------------------------------------
float3 RfToScreen(float3 v)  // view space -> pixel, reversed-Z depth
{
    const float2 ndc = v.xy / v.z * g_View.jitter.zw + g_View.jitter.xy;
    return float3((ndc * float2(0.5, -0.5) + 0.5) * g_View.viewport, g_View.cameraForward.w / v.z);
}

// Depth is linear in screen space, so the march is a 2D grid walk with an exact depth per cell border.
// thickness: how far behind a surface the ray may pass and still count as a hit. strict: anything passing
// farther behind ends the march (a DXR ray answers); otherwise it goes on.
bool RfScreenTrace(float3 P, float3 dir, Texture2D<float> depth, Texture2D<float> pyramid, float thickness, bool strict, out float2 hitPx)
{
    hitPx = 0.0;
    const float nearZ = g_View.cameraForward.w;
    const float3 v0 = mul(P, (float3x3)g_View.view), vd = mul(dir, (float3x3)g_View.view);
    float tMax = kRfFarT;
    if (vd.z < 0.0) tMax = min(tMax, (v0.z - nearZ * 1.5) / -vd.z);
    if (tMax <= 0.0) return false;
    const float3 s0 = RfToScreen(v0), s1 = RfToScreen(v0 + vd * tMax);
    const float3 delta = s1 - s0;
    const float len = max(abs(delta.x), abs(delta.y));
    if (len < 1.0) return false;
    float3 step = delta / len;  // one pixel along the longer axis
    const float2 fwd = float2(step.x >= 0.0 ? 1.0 : -1.0, step.y >= 0.0 ? 1.0 : -1.0);
    step.xy = fwd * max(abs(step.xy), 1e-6);
    const float2 inv = rcp(step.xy);
    const float2 ahead = fwd * 0.5 + 0.5;

    // Leave the pixel the ray starts in.
    const float2 b0 = (floor(s0.xy) + ahead - s0.xy) * inv;
    float t = max(min(b0.x, b0.y), 0.0) + 0.02;  // the loop aims 0.01 px past a border: a flat ray would round back onto it
    uint level = 0u;
    [loop]
    for (uint i = 0; i < 72u; ++i)
    {
        const float3 pos = s0 + step * t;
        if (t >= len || any(pos.xy < 0.0) || any(pos.xy >= g_View.viewport)) return false;
        const float size = float(1u << level);
        const float2 cell = floor(pos.xy / size);
        const float2 border = ((cell + ahead) * size + fwd * 0.01 - s0.xy) * inv;
        const float tExit = min(min(border.x, border.y), len);
        const float dc = level == 0u ? depth.Load(int3(int2(cell), 0)) : pyramid.Load(int3(int2(cell), level - 1u));
        const float dExit = s0.z + step.z * tExit;
        if (min(pos.z, dExit) > dc)  // in front of everything in this cell (sky: dc = 0)
        {
            t = max(tExit, t + 0.001);
            level = min(level + 1u, kRfMaxLevel);
            continue;
        }
        if (level > 0u)
        {
            if (pos.z > dc && step.z < 0.0) t = max(t, (dc - s0.z) / step.z);  // nothing to hit before it reaches that depth
            --level;
            continue;
        }
        const float zScene = nearZ / max(dc, 1e-7);
        if (nearZ / max(max(pos.z, dExit), 1e-7) <= zScene + thickness * zScene + 0.03)
        {
            hitPx = cell + 0.5;
            // Where the ray meets the surface inside the pixel, for a stable image in mirrors.
            if (pos.z > dc && step.z < 0.0) hitPx = clamp(s0.xy + step.xy * ((dc - s0.z) / step.z), cell, cell + 0.999);
            return true;
        }
        if (strict) return false;
        t = max(tExit, t + 0.001);
    }
    return false;
}

struct RfScreen
{
    Texture2D<uint2> surf;
    Texture2D<float> depth;
    Texture2D<float2> velocity;
    Texture2D<float4> color;
    Texture2D<uint2> vis;
    Texture2D<float3> factor;
    bool history;       // color = last frame's final image (output resolution), else this frame's (render resolution)
    float2 emitterScale; // EmitterReflection: share of a light-list emitter's glow that belongs into this reflection
};

// Lit colour of the surface at a pixel. False when last frame did not see it.
bool RfScreenColor(RfScreen sc, float2 hitPx, float3 dir, float edgeXi, out float3 color)
{
    color = 0.0;
    const int2 px = int2(hitPx);
    float2 uv = hitPx * g_View.invViewport;
    // Dithered hand-over near the screen border instead of a seam.
    const float2 e = min(uv, 1.0 - uv);
    if (min(e.x, e.y) < 0.03 * edgeXi) return false;
    if (sc.history)
    {
        uv += sc.velocity.Load(int3(px, 0)) - g_View.jitter.xy * float2(0.5, -0.5);
        if (any(uv <= 0.0) || any(uv >= 1.0)) return false;
    }
    color = sc.color.SampleLevel(g_LinearClamp, uv, 0).rgb;
    if (!sc.history)
    {
        // This frame's colour still lacks the reflections: metals would be black. The probe light stands in.
        const uint2 p = sc.surf.Load(int3(px, 0));
        color += sc.factor.Load(int3(px, 0)) * DiffuseAmbient(GiRay(hitPx) * RfViewZ(p) + g_View.cameraPos.xyz, RfNormal(p), -dir);
    }
    if (any(isnan(color)) || any(isinf(color))) return false;
    color *= min(1.0, 40.0 / max(GiLuma(color), 1e-4));
    if ((g_View.lightGridSrv != kInvalidIndex || (g_View.manyLightFlags & 4u) != 0u) && any(sc.emitterScale < 1.0))
    {
        const uint2 vis = sc.vis.Load(int3(px, 0));
        const uint inst = vis.x;
        if (inst != 0u && (vis.y >> 31) == 0u)  // T10.6: impostors do not emit
        {
            StructuredBuffer<Instance> instances = ResourceDescriptorHeap[g_View.instanceSrv];
            color *= EmitterScale(instances[inst - 1u].flags, sc.emitterScale);
        }
    }
    return true;
}

// push: [1] ray list SRV  [2] surface SRV  [3] depth SRV  [4] pyramid SRV  [5] velocity SRV  [6] colour SRV
//       [7] visibility SRV  [8] radiance UAV  [9] ray UAV  [10] miss list UAV  [11] miss counter UAV
//       [12] flags: 1 = colour is history, 2 = DXR follows, 4 = no screen trace  [13] factor SRV
[numthreads(64, 1, 1)]
void ReflTraceCS(uint3 id : SV_DispatchThreadID)
{
    StructuredBuffer<uint> rays = ResourceDescriptorHeap[PushU(1)];
    const uint packed = rays[id.x];
    const uint flags = PushU(12);
    bool miss = false;
    if (packed != kRfNoPixel)
    {
        const int2 px = int2(packed & 0xFFFFu, packed >> 16);
        RfScreen sc;
        sc.surf     = ResourceDescriptorHeap[PushU(2)];
        sc.depth    = ResourceDescriptorHeap[PushU(3)];
        sc.velocity = ResourceDescriptorHeap[PushU(5)];
        sc.color    = ResourceDescriptorHeap[PushU(6)];
        sc.vis      = ResourceDescriptorHeap[PushU(7)];
        sc.factor   = ResourceDescriptorHeap[PushU(13)];
        sc.history  = (flags & 1u) != 0u;
        Texture2D<float> pyramid   = ResourceDescriptorHeap[PushU(4)];
        RWTexture2D<float4> outRad = ResourceDescriptorHeap[PushU(8)];
        RWTexture2D<uint2> outRay  = ResourceDescriptorHeap[PushU(9)];
        const RfSurface s = RfLoad(px, sc.surf, sc.depth);
        sc.emitterScale = EmitterReflection(s.roughness);
        const float3 ng = RfFaceNormal(px, s.P, s.z, sc.depth);
        const float2 xi = RfRandom(px);
        float pdf;
        const float3 dir = RfSampleRay(s, ng, xi, pdf);
        const uint2 od = uint2(saturate(OctEncode(dir) * 0.5 + 0.5) * 65535.0 + 0.5);
        outRay[px] = uint2(od.x | (od.y << 16), f32tof16(clamp(pdf, 1e-3, 60000.0)));

        const bool rtx = (flags & 2u) != 0u;
        const float3 P = s.P + ng * (0.002 + 0.0015 * s.z);
        float2 hitPx = 0.0;
        float3 color = 0.0;
        miss = true;
        if ((flags & 4u) == 0u && RfScreenTrace(P, dir, sc.depth, pyramid, rtx ? 0.012 : 0.06, rtx, hitPx))
        {
            const int2 hp = int2(hitPx);
            const float3 H = GiRay(hitPx) * GiViewZ(sc.depth.Load(int3(hp, 0)));
            // A surface facing away from the ray is a back side the screen does not show.
            if (dot(RfNormal(sc.surf.Load(int3(hp, 0))), dir) < 0.15 && RfScreenColor(sc, hitPx, dir, xi.y, color))
            {
                outRad[px] = float4(color, max(length(H - s.P), 1e-3));
                miss = false;
            }
        }
        if (miss && !rtx)
        {
            // No ray tracing: the sky / irradiance estimate the resolve uses for rough surfaces.
            const float3 sky = SkyColorLod(dir, 0.0) * g_View.skyZenith.w;
            const float3 irr = DiffuseAmbient(s.P + g_View.cameraPos.xyz, s.n, s.v);
            outRad[px] = float4(lerp(sky, irr, s.roughness * s.roughness), kRfFarT);
            miss = false;
        }
    }
    const uint n = WaveActiveCountBits(miss);
    if (n == 0u) return;
    RWStructuredBuffer<uint> counters = ResourceDescriptorHeap[PushU(11)];
    uint base = 0u;
    if (WaveIsFirstLane()) InterlockedAdd(counters[6], n, base);
    base = WaveReadLaneFirst(base) + WavePrefixCountBits(miss);
    if (miss)
    {
        RWStructuredBuffer<uint> misses = ResourceDescriptorHeap[PushU(10)];
        misses[base] = packed;
    }
}

// push: [1] miss list SRV  [2] surface SRV  [3] depth SRV  [4] velocity SRV  [5] colour SRV  [6] visibility SRV
//       [7] radiance UAV  [8] ray SRV  [9] flags as in ReflTraceCS  [10] factor SRV
[numthreads(64, 1, 1)]
void ReflRaysCS(uint3 id : SV_DispatchThreadID)
{
    StructuredBuffer<uint> misses = ResourceDescriptorHeap[PushU(1)];
    const uint packed = misses[id.x];
    if (packed == kRfNoPixel) return;
    const int2 px = int2(packed & 0xFFFFu, packed >> 16);
    RfScreen sc;
    sc.surf     = ResourceDescriptorHeap[PushU(2)];
    sc.depth    = ResourceDescriptorHeap[PushU(3)];
    sc.velocity = ResourceDescriptorHeap[PushU(4)];
    sc.color    = ResourceDescriptorHeap[PushU(5)];
    sc.vis      = ResourceDescriptorHeap[PushU(6)];
    sc.factor   = ResourceDescriptorHeap[PushU(10)];
    sc.history  = (PushU(9) & 1u) != 0u;
    RWTexture2D<float4> outRad = ResourceDescriptorHeap[PushU(7)];
    Texture2D<uint2> rayTex    = ResourceDescriptorHeap[PushU(8)];
    const RfSurface s = RfLoad(px, sc.surf, sc.depth);
    sc.emitterScale = EmitterReflection(s.roughness);
    const uint od = rayTex.Load(int3(px, 0)).x;
    const float3 dir = OctDecode(float2(od & 0xFFFFu, od >> 16) / 65535.0 * 2.0 - 1.0);
    const float3 ng = RfFaceNormal(px, s.P, s.z, sc.depth);

    RaytracingAccelerationStructure tlas = ResourceDescriptorHeap[g_View.tlasSrv];
    RayDesc ray;
    ray.Origin    = s.P + g_View.cameraPos.xyz + ng * (0.005 + 0.0015 * s.z);
    ray.Direction = dir;
    ray.TMin      = 0.0;
    ray.TMax      = kRfFarT;
    RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(tlas, RAY_FLAG_NONE, 0xFF, ray);
    TRACE_RAY(q)
    if (q.CommittedStatus() != COMMITTED_TRIANGLE_HIT)
    {
        outRad[px] = float4(SkyColor(dir) * g_View.skyZenith.w, kRfFarT);
        return;
    }
    const float t = q.CommittedRayT();
    // The screen knows this point better (materials, decals, all lights, its own reflections): use it when it is visible there.
    float3 color;
    if ((PushU(9) & 4u) == 0u && q.CommittedTriangleFrontFace())
    {
        const float3 v = mul(ray.Origin + dir * t - g_View.cameraPos.xyz, (float3x3)g_View.view);
        if (v.z > g_View.cameraForward.w)
        {
            const float3 sp = RfToScreen(v);
            if (all(sp.xy >= 0.0) && all(sp.xy < g_View.viewport))
            {
                const float zs = GiViewZ(sc.depth.Load(int3(int2(sp.xy), 0)));
                if (abs(zs - v.z) < 0.02 + 0.008 * v.z && RfScreenColor(sc, sp.xy, dir, RfRandom(px).y, color))
                {
                    outRad[px] = float4(color, max(t, 1e-3));
                    return;
                }
            }
        }
    }
    color = ShadeReflectionHit(tlas, q.CommittedInstanceID(), q.CommittedPrimitiveIndex(), q.CommittedTriangleBarycentrics(),
                               q.CommittedTriangleFrontFace(), ray.Origin, dir, t, sc.emitterScale);
    outRad[px] = float4(color, max(t, 1e-3));
}

// ---- spatial re-use ----------------------------------------------------------------------
int2 RfTilePixel(uint group, uint2 local)
{
    StructuredBuffer<uint> tiles = ResourceDescriptorHeap[PushU(1)];
    const uint t = tiles[group];
    return int2((t & 0xFFFFu) * 8u + local.x, (t >> 16) * 8u + local.y);
}

// Ratio estimator (Stachowiak 2015): each neighbour's ray counts by how likely this pixel's lobe sends it, over the
// neighbour's pdf. Same normalisation top and bottom, so the split-sum factor of the resolve stays valid.
// push: [1] tile SRV  [2] surface SRV  [3] depth SRV  [4] radiance SRV  [5] ray SRV  [6] output UAV
[numthreads(8, 8, 1)]
void ReflResolveCS(uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID)
{
    const int2 px = RfTilePixel(gid.x, tid.xy);
    const int2 size = int2(g_View.viewport);
    if (any(px >= size)) return;
    Texture2D<uint2> surfTex = ResourceDescriptorHeap[PushU(2)];
    Texture2D<float> depth   = ResourceDescriptorHeap[PushU(3)];
    Texture2D<float4> radTex = ResourceDescriptorHeap[PushU(4)];
    Texture2D<uint2> rayTex  = ResourceDescriptorHeap[PushU(5)];
    RWTexture2D<float4> dst  = ResourceDescriptorHeap[PushU(6)];
    const RfSurface s = RfLoad(px, surfTex, depth);
    if (!s.reflective)
    {
        dst[px] = 0.0;
        return;
    }
    if (s.roughness <= kRfMirror && rayTex.Load(int3(px, 0)).y != 0u)
    {
        dst[px] = radTex.Load(int3(px, 0));
        return;
    }
    const float a = s.roughness * s.roughness, a2 = a * a;
    const float nv = max(dot(s.n, s.v), 1e-3), lv = RfLambda(nv, a2);
    const float radius = lerp(1.5, 7.0, saturate((s.roughness - kRfMirror) * 3.0));
    const float angle0 = float(MlHash(uint(px.x) + MlHash(uint(px.y) + MlHash(g_View.frameIndex))) & 0xFFFFu) / 65536.0 * 2.0 * kPi;
    float3 sum = 0.0, plain = 0.0;
    float wSum = 0.0, tSum = 0.0, plainW = 0.0, plainT = 0.0;
    [loop]
    for (uint i = 0; i < 12u; ++i)
    {
        // The own quad first (one of them traced for sure on glossy surfaces), then a rotated spiral.
        int2 p;
        if (i < 4u) p = (px & ~1) + int2(i & 1u, i >> 1);
        else
        {
            const float ang = angle0 + 2.3999632 * float(i - 4u);
            p = px + int2(round(float2(cos(ang), sin(ang)) * radius * sqrt((float(i) - 3.0) / 8.0)));
        }
        if (any(p < 0) || any(p >= size)) continue;
        const uint2 ray = rayTex.Load(int3(p, 0));
        if (ray.y == 0u) continue;
        const uint2 qs = surfTex.Load(int3(p, 0));
        const float3 qP = GiRay(float2(p) + 0.5) * RfViewZ(qs);
        if (abs(dot(qP - s.P, s.n)) > 0.02 * s.z + 0.01 || dot(RfNormal(qs), s.n) < 0.9 || abs(RfRoughness(qs) - s.roughness) > 0.2) continue;
        const float4 rad = radTex.Load(int3(p, 0));
        const float3 rd = OctDecode(float2(ray.x & 0xFFFFu, ray.x >> 16) / 65535.0 * 2.0 - 1.0);
        const float3 l = rad.a >= kRfFarT ? rd : normalize(qP + rd * rad.a - s.P);
        const float nl = dot(s.n, l);
        const float3 toned = rad.rgb / (1.0 + GiLuma(rad.rgb));  // bright outliers must not own the average
        plain  += toned;
        plainT += rad.a;
        plainW += 1.0;
        if (nl <= 0.0) continue;
        const float nh = saturate(dot(s.n, normalize(l + s.v)));
        const float w = RfD(nh, a2) * nl / max(nl * lv + nv * RfLambda(nl, a2), 1e-5) / max(f16tof32(ray.y), 1e-3);
        sum  += toned * w;
        tSum += rad.a * w;
        wSum += w;
    }
    if (wSum <= 1e-6)
    {
        sum  = plain;
        tSum = plainT;
        wSum = max(plainW, 1e-6);
    }
    const float3 m = sum / wSum;
    dst[px] = float4(m / max(1.0 - GiLuma(m), 0.02), tSum / wSum);
}

// ---- temporal ------------------------------------------------------------------------------
float4 RfHistory(float2 pos, RfSurface s, float zPrev, float depthTol, Texture2D<uint2> prevSurf, Texture2D<float4> hist, Texture2D<float> histLen, out float len, out float weight)
{
    const int2 size = int2(g_View.viewport);
    const int2 base = int2(floor(pos));
    const float2 f = pos - float2(base);
    float4 sum = 0.0;
    len = 0.0;
    weight = 0.0;
    [unroll]
    for (uint i = 0; i < 4u; ++i)
    {
        const int2 o = int2(i & 1u, i >> 1), p = base + o;
        if (any(p < 0) || any(p >= size)) continue;
        const uint2 q = prevSurf.Load(int3(p, 0));
        if (!RfReflective(q) || dot(RfNormal(q), s.n) < 0.9 || abs(RfRoughness(q) - s.roughness) > 0.1 || abs(RfViewZ(q) - zPrev) > depthTol * zPrev) continue;
        const float w = (o.x != 0 ? f.x : 1.0 - f.x) * (o.y != 0 ? f.y : 1.0 - f.y);
        sum    += hist.Load(int3(p, 0)) * w;
        len    += histLen.Load(int3(p, 0)) * w;
        weight += w;
    }
    if (weight > 0.01)
    {
        sum /= weight;
        len *= 255.0 / weight;
    }
    return sum;
}

// Mean curvature (1/m) from the neighbours' normals, 0 = flat. A convex mirror shows its image closer to the surface.
float RfCurvature(int2 px, RfSurface s, Texture2D<uint2> surfTex)
{
    static const int2 dirs[4] = { int2(-2, 0), int2(2, 0), int2(0, -2), int2(0, 2) };
    float sum = 0.0, count = 0.0;
    [unroll]
    for (uint i = 0; i < 4u; ++i)
    {
        const int2 p = px + dirs[i];
        if (any(p < 0) || any(p >= int2(g_View.viewport))) continue;
        const uint2 q = surfTex.Load(int3(p, 0));
        const float3 dP = GiRay(float2(p) + 0.5) * RfViewZ(q) - s.P;
        const float3 dN = RfNormal(q) - s.n;
        if (dot(dP, dP) > 0.01 * s.z * s.z || dot(RfNormal(q), s.n) < 0.7) continue;
        sum   += dot(dN, dP) / max(dot(dP, dP), 1e-8);
        count += 1.0;
    }
    return count > 0.0 ? max(sum / count, 0.0) : 0.0;
}

// push: [1] tile SRV  [2] surface SRV  [3] depth SRV  [4] resolved SRV  [5] velocity SRV  [6] previous surface SRV
//       [7] history SRV  [8] history length SRV  [9] output UAV (a = variance)  [10] length UAV  [11] 1 = history valid
[numthreads(8, 8, 1)]
void ReflTemporalCS(uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID)
{
    const int2 px = RfTilePixel(gid.x, tid.xy);
    const int2 size = int2(g_View.viewport);
    if (any(px >= size)) return;
    Texture2D<uint2> surfTex  = ResourceDescriptorHeap[PushU(2)];
    Texture2D<float> depth    = ResourceDescriptorHeap[PushU(3)];
    Texture2D<float4> curTex  = ResourceDescriptorHeap[PushU(4)];
    RWTexture2D<float4> dst   = ResourceDescriptorHeap[PushU(9)];
    RWTexture2D<float> outLen = ResourceDescriptorHeap[PushU(10)];
    const RfSurface s = RfLoad(px, surfTex, depth);
    if (!s.reflective)
    {
        dst[px]    = 0.0;
        outLen[px] = 0.0;
        return;
    }
    float4 cur = curTex.Load(int3(px, 0));

    // Neighbourhood statistics on the same surface.
    float3 m1 = 0.0, m2 = 0.0;
    float l1 = 0.0, l2 = 0.0, lMax = 0.0, count = 0.0;
    [unroll]
    for (int y = -2; y <= 2; ++y)
    {
        [unroll]
        for (int x = -2; x <= 2; ++x)
        {
            if (((x + y) & 1) != 0) continue;
            const int2 p = clamp(px + int2(x, y), 0, size - 1);
            const uint2 q = surfTex.Load(int3(p, 0));
            if (!RfReflective(q) || abs(RfViewZ(q) - s.z) > 0.05 * s.z || dot(RfNormal(q), s.n) < 0.8) continue;
            const float3 c = curTex.Load(int3(p, 0)).rgb;
            const float l = GiLuma(c);
            m1 += c; m2 += c * c; l1 += l; l2 += l * l;
            if (x != 0 || y != 0) lMax = max(lMax, l);
            count += 1.0;
        }
    }
    count = max(count, 1.0);
    m1 /= count; m2 /= count; l1 /= count; l2 /= count;
    if (s.roughness > kRfMirror && count > 2.0) cur.rgb *= min(1.0, (lMax + 1e-5) / max(GiLuma(cur.rgb), 1e-5));  // fireflies
    const float3 sigma = sqrt(max(m2 - m1 * m1, 0.0));
    const float spatialVar = max(l2 - l1 * l1, 0.0);

    float4 hist = 0.0;
    float len = 0.0, weight = 0.0;
    if (PushU(11) != 0u)
    {
        Texture2D<float2> velocity = ResourceDescriptorHeap[PushU(5)];
        Texture2D<uint2> prevSurf  = ResourceDescriptorHeap[PushU(6)];
        Texture2D<float4> histTex  = ResourceDescriptorHeap[PushU(7)];
        Texture2D<float> histLen   = ResourceDescriptorHeap[PushU(8)];
        const float2 vel = velocity.Load(int3(px, 0));
        const float zPrev = mul(float4(s.P + g_View.cameraPos.xyz, 1.0), g_View.prevViewProj).w;
        hist = RfHistory(float2(px) + vel * g_View.viewport, s, zPrev, 0.05, prevSurf, histTex, histLen, len, weight);

        // A reflected image moves like the mirrored point behind the surface, not like the surface.
        if (s.roughness < 0.7)
        {
            const float curve = RfCurvature(px, s, surfTex);
            const float imageT = cur.a / (1.0 + 2.0 * curve * cur.a / max(dot(s.n, s.v), 0.1));  // mirror equation
            const float4 vClip = mul(float4(s.P * (1.0 + imageT / max(length(s.P), 1e-3)) + g_View.cameraPos.xyz, 1.0), g_View.prevViewProj);
            const float4 sClip = mul(float4(s.P + g_View.cameraPos.xyz, 1.0), g_View.prevViewProj);
            if (vClip.w > 0.0 && sClip.w > 0.0)
            {
                // On top of the surface's own motion: the parallax between the two under the camera move.
                const float2 parallax = (vClip.xy / vClip.w - sClip.xy / sClip.w) * float2(0.5, -0.5);
                float vLen, vWeight;
                const float4 vHist = RfHistory(float2(px) + (vel + parallax) * g_View.viewport, s, zPrev, 0.3, prevSurf, histTex, histLen, vLen, vWeight);
                // Keep whichever looks more like the new frame here; mirrors lean on the image motion.
                const float bias = lerp(0.5, 1.0, saturate((s.roughness - 0.1) * 4.0));
                if (vWeight > 0.01 && (weight <= 0.01 || abs(GiLuma(vHist.rgb) - l1) * bias <= abs(GiLuma(hist.rgb) - l1)))
                {
                    hist   = vHist;
                    len    = vLen;
                    weight = vWeight;
                }
            }
        }
    }
    if (weight <= 0.01)
    {
        dst[px]    = float4(cur.rgb, max(spatialVar, 0.05 * l1 * l1));
        outLen[px] = 1.0 / 255.0;
        return;
    }
    const float width = 1.5;
    const float3 clamped = clamp(hist.rgb, m1 - width * sigma - 0.02 * m1, m1 + width * sigma + 0.02 * m1);
    const float drift = abs(GiLuma(clamped) - GiLuma(hist.rgb)) / max(sqrt(spatialVar), 0.05 * l1 + 1e-5);
    const float maxLen = lerp(3.0, 24.0, saturate((s.roughness - 0.05) * 5.0));  // a mirror carries no noise: keep it crisp
    const float newLen = min(len / (1.0 + drift) + 1.0, maxLen);
    const float alpha = 1.0 / newLen;
    const float dl = GiLuma(cur.rgb) - GiLuma(clamped);
    const float temporalVar = (1.0 - alpha) * (hist.a + alpha * dl * dl);
    dst[px]    = float4(lerp(clamped, cur.rgb, alpha), lerp(spatialVar, temporalVar, saturate((newLen - 1.0) / 5.0)));
    outLen[px] = newLen / 255.0;
}

// ---- spatial filter --------------------------------------------------------------------------
// push: [1] tile SRV  [2] surface SRV  [3] depth SRV  [4] input SRV  [5] output UAV  [6] step (pixels)
[numthreads(8, 8, 1)]
void ReflAtrousCS(uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID)
{
    const int2 px = RfTilePixel(gid.x, tid.xy);
    const int2 size = int2(g_View.viewport);
    if (any(px >= size)) return;
    Texture2D<uint2> surfTex = ResourceDescriptorHeap[PushU(2)];
    Texture2D<float> depth   = ResourceDescriptorHeap[PushU(3)];
    Texture2D<float4> src    = ResourceDescriptorHeap[PushU(4)];
    RWTexture2D<float4> dst  = ResourceDescriptorHeap[PushU(5)];
    const int stepPx = int(PushU(6));
    const RfSurface s = RfLoad(px, surfTex, depth);
    const float4 c = src.Load(int3(px, 0));
    const float strength = saturate((s.roughness - 0.08) * 6.0);
    if (!s.reflective || strength <= 0.0)
    {
        dst[px] = c;
        return;
    }
    static const int2 cross4[4] = { int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1) };
    float var = c.a * 0.5;
    [unroll]
    for (uint k = 0; k < 4u; ++k)
    {
        const int2 p = clamp(px + cross4[k], 0, size - 1);
        var += (RfReflective(surfTex.Load(int3(p, 0))) ? src.Load(int3(p, 0)).a : c.a) * 0.125;
    }
    const float lc = GiLuma(c.rgb);
    const float invL = rcp(3.0 * sqrt(max(var, 0.0)) + 0.01 * lc + 1e-5);
    const float invPlane = rcp(s.z * float(stepPx) * 2.0 * g_View.invViewport.y / g_View.jitter.w + 0.002);
    float4 sum = c;
    float wSum = 1.0;
    [unroll]
    for (int y = -1; y <= 1; ++y)
    {
        [unroll]
        for (int x = -1; x <= 1; ++x)
        {
            if (x == 0 && y == 0) continue;
            const int2 p = px + int2(x, y) * stepPx;
            if (any(p < 0) || any(p >= size)) continue;
            const uint2 q = surfTex.Load(int3(p, 0));
            if (!RfReflective(q) || abs(RfRoughness(q) - s.roughness) > 0.1) continue;
            const float4 v = src.Load(int3(p, 0));
            const float plane = abs(dot(s.n, GiRay(float2(p) + 0.5) * RfViewZ(q) - s.P)) * invPlane;
            const float w = (x == 0 || y == 0 ? 0.6667 : 0.4444) * strength * pow(saturate(dot(s.n, RfNormal(q))), 64.0) *
                            exp(-plane - abs(GiLuma(v.rgb) - lc) * invL);
            sum  += float4(v.rgb * w, v.a * w * w);
            wSum += w;
        }
    }
    dst[px] = float4(sum.rgb / wSum, sum.a / (wSum * wSum));
}

// push: [1] tile SRV  [2] surface SRV  [3] factor SRV  [4] reflection SRV  [5] scene colour UAV  [6] 1 = show the reflection alone (every pixel, dispatched over the screen)
[numthreads(8, 8, 1)]
void ReflCompositeCS(uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID)
{
    const bool alone = PushU(6) != 0u;
    const int2 px = alone ? int2(gid.xy * 8u + tid.xy) : RfTilePixel(gid.x, tid.xy);
    if (any(px >= int2(g_View.viewport))) return;
    Texture2D<uint2> surfTex  = ResourceDescriptorHeap[PushU(2)];
    const bool reflective = RfReflective(surfTex.Load(int3(px, 0)));
    if (!reflective && !alone) return;
    Texture2D<float3> factor  = ResourceDescriptorHeap[PushU(3)];
    Texture2D<float4> refl    = ResourceDescriptorHeap[PushU(4)];
    RWTexture2D<float4> color = ResourceDescriptorHeap[PushU(5)];
    const float4 c = color[px];
    const float3 r = reflective ? max(refl.Load(int3(px, 0)).rgb, 0.0) : 0.0;
    color[px] = float4(alone ? r : c.rgb + r * factor.Load(int3(px, 0)), c.a);
}
