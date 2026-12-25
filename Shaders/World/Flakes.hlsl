// =====================================================================================
// T26.1 — What weather puts into the air: snow, ash, dust, embers; and the bolts of lightning.
//
// Flakes keep no state. Each one has a place of its own in a box that repeats through the world; the way that wind and
// weight have taken them so far (added up on the CPU, so a change of either never makes one jump) moves it on. Two boxes
// lie around the camera: a small dense one and a large thin one.
//   FlakeClearCS   arguments of the draw
//   FlakeSimCS     place, roof (rain occlusion map), view, light: once per flake that is seen
//   FlakeVS / PS   as long as it moves while the shutter is open, at least a pixel wide
//   BoltVS / PS    the pieces of a bolt, turned to the camera: a bright core in a wide glow
// =====================================================================================
#include "ParticleLighting.hlsli"
#include "Weather.hlsli"

struct FlakeConstants  // b1, FlakeCB in WeatherSystem.cpp
{
    float4 corner[2];   // xyz: least corner of the box (rel. to the render origin)
    float4 size[2];     // xyz: m
    float4 phase[2];    // xyz: absolute corner in sizes of the box, its fraction
    float4 way[2];      // xyz: how far they have come, in sizes of the box, mod 16
    float4 velocity;    // xyz: m/s, w: time the shutter is open (s)
    float4 camVel;      // xyz: m/s, w: clock (s)
    float4 color;       // rgb, w: light of their own
    float4 look;        // x: size (m), y: how far they whirl (m), z: opacity
    uint   count0, count1, visUav, argsUav;
    uint   visSrv, depthSrv, boltSrv, frame;
    float4 bolt;        // rgb: radiance of the core
};
ConstantBuffer<FlakeConstants> g_Flakes : register(b1);

struct Flake     // 32 bytes
{
    float3 pos;
    uint   sizeSpeed;  // f16 size (m), f16 factor of the common speed
    float3 light;
    float  alpha;
};

uint FlakeHash(inout uint s)
{
    s = s * 747796405u + 2891336453u;
    const uint w = ((s >> ((s >> 28u) + 4u)) ^ s) * 277803737u;
    return (w >> 22u) ^ w;
}
float Flake01(inout uint s) { return float(FlakeHash(s) >> 8u) * (1.0 / 16777216.0); }

[numthreads(1, 1, 1)]
void FlakeClearCS()
{
    RWByteAddressBuffer args = ResourceDescriptorHeap[g_Flakes.argsUav];
    args.Store4(0, uint4(0u, 6u, 0u, 0u));  // draw id, vertices, instances, first vertex
    args.Store(16u, 0u);
}

[numthreads(64, 1, 1)]
void FlakeSimCS(uint3 id : SV_DispatchThreadID)
{
    const uint i = id.x;
    bool seen = i < g_Flakes.count0 + g_Flakes.count1;
    Flake f = (Flake)0;
    float2 px = 0.0;
    float viewZ = 0.0, dist = 0.0;
    float3 toCam = 0.0;
    if (seen)
    {
        const uint b = i < g_Flakes.count0 ? 0u : 1u;
        uint s = i * 2654435769u + 0x3c6ef372u;
        const float3 own = float3(Flake01(s), Flake01(s), Flake01(s));
        // Each has a speed of its own in sixteenths: then the way mod 16 boxes is as good as the whole way.
        const float3 speed = floor(float3(Flake01(s), Flake01(s), Flake01(s)) * 9.0) + 12.0;
        const float3 u = frac(own + g_Flakes.way[b].xyz * speed / 16.0 - g_Flakes.phase[b].xyz);
        float3 p = g_Flakes.corner[b].xyz + u * g_Flakes.size[b].xyz;

        // Whirling: a slow turn that neighbours share, and a flutter of its own.
        const float t = g_Flakes.camVel.w;
        const float3 w = p + g_View.worldTile.xyz;
        const float3 ph = float3(Flake01(s), Flake01(s), Flake01(s)) * 6.2831853;
        p += g_Flakes.look.y * (float3(sin(w.z * 0.61 + w.y * 0.43 + t * 0.70), 0.35 * sin(w.x * 0.47 - t * 0.52), sin(w.x * 0.57 - w.y * 0.39 + t * 0.61)) +
                                0.35 * float3(sin(t * 2.3 + ph.x), 0.4 * sin(t * 2.9 + ph.y), cos(t * 1.9 + ph.z)));

        const float size = g_Flakes.look.x * lerp(0.55, 1.65, Flake01(s) * Flake01(s));
        f.pos = p;
        f.sizeSpeed = f32tof16(size) | (f32tof16(speed.y / 16.0) << 16u);

        toCam = g_View.cameraPos.xyz - p;
        dist = length(toCam);
        const float3 rim = min(u, 1.0 - u);
        f.alpha = smoothstep(0.0, 0.12, min(rim.x, min(rim.y, rim.z))) * smoothstep(0.25, 1.1, dist) * g_Flakes.look.z;
        const float4 clip = mul(float4(p, 1.0), g_View.viewProjNoJitter);
        viewZ = clip.w;
        const float2 ndc = clip.xy / max(viewZ, 1e-3);
        px = (ndc * float2(0.5, -0.5) + 0.5) * g_View.viewport;
        seen = f.alpha > 0.004 && viewZ > 0.2 && all(abs(ndc) < 1.08) && p.y >= CoverHeight(g_View.roofs.x, p) - 0.03;
        if (seen && g_Flakes.depthSrv != kInvalidIndex)  // behind something: no light to work out
        {
            Texture2D<float> depth = ResourceDescriptorHeap[g_Flakes.depthSrv];
            const float d = depth.Load(int3(clamp(int2(px), 0, int2(g_View.viewport) - 1), 0));
            if (d > 0.0 && max(g_View.cameraForward.w, 1e-4) / d < viewZ - 0.6) seen = false;
        }
    }
    if (seen)
    {
        const float3 dir = -toCam / max(dist, 1e-4);
        const float3 n = normalize(float3(-dir.x, 0.55, -dir.z));
        float3 sun, around;
        EvaluateParticleLightingCore(f.pos, n, dir, px, viewZ, 0.55, kInvalidIndex, 0.0, kInvalidIndex, sun, around);
        const float phase = g_View.sunDirection.w > 0.0 ? DualLobeHG(dot(dir, g_View.sunDirection.xyz), 0.60) : 0.0;
        f.light = g_Flakes.color.rgb * (min(sun * (0.24 + 0.75 * phase) + around, 60.0.xxx) + g_Flakes.color.w);
    }

    const uint lane = WavePrefixCountBits(seen), total = WaveActiveCountBits(seen);
    uint first = 0u;
    if (WaveIsFirstLane() && total > 0u)
    {
        RWByteAddressBuffer args = ResourceDescriptorHeap[g_Flakes.argsUav];
        args.InterlockedAdd(8u, total, first);
    }
    first = WaveReadLaneFirst(first);
    if (seen)
    {
        RWStructuredBuffer<Flake> outFlakes = ResourceDescriptorHeap[g_Flakes.visUav];
        outFlakes[first + lane] = f;
    }
}

struct AirOut
{
    float4 color    : SV_Target0;
    float  reactive : SV_Target1;
};

static const float2 kCorners[6] = { float2(-1, -1), float2(1, -1), float2(-1, 1), float2(1, -1), float2(1, 1), float2(-1, 1) };

struct FlakeVary
{
    float4 position : SV_Position;
    float2 at       : TEXCOORD0;               // in half widths
    nointerpolation float  way   : TEXCOORD1;  // half the way of its middle, in half widths
    nointerpolation float3 light : TEXCOORD2;
    nointerpolation float  alpha : TEXCOORD3;
    nointerpolation float  z     : TEXCOORD4;
    nointerpolation float2 shape : TEXCOORD5;  // x: how much of its own outline is seen, y: which one
};

FlakeVary FlakeVS(uint vertex : SV_VertexID, uint instance : SV_InstanceID)
{
    FlakeVary o = (FlakeVary)0;
    StructuredBuffer<Flake> flakes = ResourceDescriptorHeap[g_Flakes.visSrv];
    const Flake f = flakes[instance];
    const float size = f16tof32(f.sizeSpeed & 0xffffu), speed = f16tof32(f.sizeSpeed >> 16u);
    const float3 v = g_Flakes.velocity.xyz * speed - g_Flakes.camVel.xyz * 0.65;
    const float3 half = v * (0.5 * g_Flakes.velocity.w);
    const float4 a = mul(float4(f.pos + half, 1.0), g_View.viewProj), b = mul(float4(f.pos - half, 1.0), g_View.viewProj);
    if (a.w <= 0.1 || b.w <= 0.1) { o.position = float4(0, 0, -2, 1); return o; }
    const float2 screen = 0.5 * g_View.viewport;
    const float2 pa = a.xy / a.w * screen, pb = b.xy / b.w * screen;
    float2 way = pa - pb;
    float len = length(way);
    const float2 along = len > 1e-3 ? way / len : float2(0, 1), across = float2(-along.y, along.x);
    len = min(len, g_View.viewport.y * 0.12);
    const float z = 0.5 * (a.w + b.w);
    const float real = size * g_View.jitter.w * screen.y / z, drawn = max(real, 1.25);
    const float2 corner = kCorners[vertex];
    const float2 p = 0.5 * (pa + pb) + along * corner.y * 0.5 * (len + drawn) + across * corner.x * 0.5 * drawn;
    o.position = float4(p / screen, lerp(a.z / a.w, b.z / b.w, 0.5), 1.0);
    o.way   = len / drawn;
    o.at    = float2(corner.x, corner.y * (1.0 + o.way));
    o.light = f.light;
    // Drawn larger than it is, or smeared along its way: as much thinner, but never so thin that a snowfall would vanish.
    const float thin = real * real / (drawn * (drawn + 1.27 * len));
    o.alpha = f.alpha * lerp(thin, sqrt(thin), 0.55);
    o.z     = z;
    o.shape = float2(saturate((real - 4.0) / 6.0), float(instance & 1023u) * 0.37 + size * 900.0);
    return o;
}

AirOut FlakePS(FlakeVary i)
{
    Texture2D<float> depth = ResourceDescriptorHeap[g_Flakes.depthSrv];
    const float d = depth.Load(int3(int2(i.position.xy), 0));
    const float behind = d > 0.0 ? max(g_View.cameraForward.w, 1e-4) / d : 1e6;
    const float2 q = float2(i.at.x, i.at.y - clamp(i.at.y, -i.way, i.way));
    float r = length(q);
    if (i.shape.x > 0.0)  // near ones are no discs
    {
        const float a = atan2(q.y, q.x);
        r *= 1.0 + i.shape.x * (0.16 * sin(3.0 * a + i.shape.y) + 0.12 * sin(5.0 * a + i.shape.y * 1.7) + 0.10);
    }
    const float alpha = i.alpha * smoothstep(1.0, 0.25, r) * smoothstep(0.0, 0.25, behind - i.z);
    if (alpha <= 0.002) discard;
    AirOut o;
    o.color    = float4(i.light * alpha, alpha);
    o.reactive = saturate(alpha * 1.6);
    return o;
}

// ---- lightning ------------------------------------------------------------------------------------------------------------
struct BoltPiece { float3 a; float wa; float3 b; float wb; };

struct BoltVary
{
    float4 position : SV_Position;
    float2 at       : TEXCOORD0;               // across: -1 .. 1; along: 0 .. 1
    nointerpolation float3 light : TEXCOORD1;
    nointerpolation float  core  : TEXCOORD2;  // half width of the core, as a share of the glow
    nointerpolation float  z     : TEXCOORD3;
};

// What the height fog of the level lets through between the camera and a place.
float AirClear(float3 to)
{
    const float3 from = g_View.cameraPos.xyz;
    const float dist = length(to - from), k = max(g_View.fogParams.y, 1e-5);
    const float ya = from.y - g_View.fogParams.z, yb = to.y - g_View.fogParams.z, dy = yb - ya;
    const float mean = abs(dy) > 0.01 ? (exp(-k * max(ya, 0.0)) - exp(-k * max(yb, 0.0))) / (k * dy) : exp(-k * max(ya, 0.0));
    return exp(-g_View.fogParams.x * max(mean, 0.0) * dist - dist * 6e-5);
}

BoltVary BoltVS(uint vertex : SV_VertexID, uint instance : SV_InstanceID)
{
    BoltVary o = (BoltVary)0;
    StructuredBuffer<BoltPiece> pieces = ResourceDescriptorHeap[g_Flakes.boltSrv];
    const BoltPiece s = pieces[instance];
    const float4 a = mul(float4(s.a, 1.0), g_View.viewProj), b = mul(float4(s.b, 1.0), g_View.viewProj);
    if (a.w <= 1.0 || b.w <= 1.0) { o.position = float4(0, 0, -2, 1); return o; }
    const float2 screen = 0.5 * g_View.viewport;
    const float2 pa = a.xy / a.w * screen, pb = b.xy / b.w * screen;
    const float2 way = pb - pa;
    const float len = max(length(way), 1e-3);
    const float2 along = way / len, across = float2(-along.y, along.x);
    const float2 corner = kCorners[vertex];
    const bool end = corner.y > 0.0;
    const float width = end ? s.wb : s.wa;
    const float z = end ? b.w : a.w;
    const float core = max(1.6 * width * g_View.jitter.w * screen.y / z, 0.9 * lerp(0.6, 1.0, width));  // px
    const float glow = core * 7.0;
    const float2 p = (end ? pb + along * core : pa - along * core) + across * corner.x * glow;
    o.position = float4(p / screen, 0.0, 1.0);
    o.at    = float2(corner.x, end ? 1.0 : 0.0);
    o.light = g_Flakes.bolt.rgb * width * AirClear(end ? s.b : s.a);
    o.core  = 1.0 / 7.0;
    o.z     = 0.5 * (a.w + b.w);
    return o;
}

AirOut BoltPS(BoltVary i)
{
    Texture2D<float> depth = ResourceDescriptorHeap[g_Flakes.depthSrv];
    const float d = depth.Load(int3(int2(i.position.xy), 0));
    if (d > 0.0 && max(g_View.cameraForward.w, 1e-4) / d < i.z) discard;
    const float x = abs(i.at.x) / i.core;
    const float light = exp(-x * x * 1.4) + 0.045 * saturate(1.0 - abs(i.at.x)) / (1.0 + x * x * 0.35);
    AirOut o;
    o.color    = float4(i.light * light, 0.0);
    o.reactive = saturate(light * 2.0);
    return o;
}
