#ifndef ACHERON_WORLD_FUR_HLSLI
#define ACHERON_WORLD_FUR_HLSLI
// =====================================================================================
// T13.3 strands of fur and hair. A strand is a place on a triangle and a shape in 20 bytes (Engine/Include/Acheron/World/Fur.h);
// its curve is made here from the triangle as it is posed now, wherever it is needed: culling, line raster, shading, density.
//
// Detail is one continuous rule, no levels: strands never get thinner than a share of a pixel. Further away fewer strands
// are drawn (the first n of every 64) and those are wider by the same factor, so the covered area stays. After Karis et
// al. and the strand thinning of Tafuri, "Strand-based Hair Rendering in Frostbite" (SIGGRAPH 2019 Advances).
// Layouts must match Engine/Source/Render/FurSystem.h.
// =====================================================================================
#include "WorldShared.hlsli"

static const uint kFurVis    = 0xFFFFFFFDu;   // visibility x; y = bit31 | which fur << 26 | number in the list of drawn strands << 7 | place along it (0..127)
static const uint kFurMaxDrawn = 1u << 19;
static const uint kInstanceFur = 32768u;      // Instance.flags bit15: fur grows on it
static const uint kFurChunk  = 64u;
static const uint kFurVolume = 128u;          // voxels per side of the density volume
static const float kFurMaxLength = 0.2, kFurClumpRange = 0.02;   // m
static const float kFurDensityUnit = 65536.0; // of the fixed point sums: per metre of strand

struct FurStrand { uint tri, bary, shape, look, clump; };

struct FurView                  // one per furry thing
{
    uint   strands, count, first, instance;      // SRV, number, first strand id of this one in the frame, index of its instance
    uint   vertexBase, firstIndex, material, entityId;
    float3 volumeLow;   uint  volumeSrv;         // world box of the density volume
    float3 volumeSize;  float width;             // m
    float3 gravity;     float lengthScale;       // pull at the tip in strand lengths
    float3 wind;        float clump;             // the same; 0..1
    float3 tint;        float roughness;
    float  minPixels;   float pixel;             // narrowest strand; m per pixel and metre of distance
    float  curl;        float density;           // share of the strands that grow
    float3 prevWind;    float shadow;            // strength of the self-shadow
    uint   prevBase;                             // vertex slots with last frame's positions (~0 = not animated)
    uint   links, sway, guides;                  // T13.4: SRVs (~0 = not simulated), number of guides
};
struct FurSway { float3 now1, now2, before1, before2; };   // T13.4: way of a guide's two free points from the pose, in strand lengths

FurView LoadFur(uint i)
{
    StructuredBuffer<FurView> v = ResourceDescriptorHeap[g_View.grassSrv.y];
    return v[i];
}
bool IsFur(uint2 vis) { return vis.x == kFurVis; }
// Which thing a strand id belongs to; `strand` becomes its number there.
FurView FurOfStrand(uint id, out uint strand, out uint i)
{
    i = 0u;
    FurView f = LoadFur(0u);
    while (i + 1u < g_View.grassSrv.z && id >= f.first + f.count) f = LoadFur(++i);
    strand = id - f.first;
    return f;
}

// What the raster knows about a strand it drew, for the pixels that show it: one cache line instead of a dozen fetches.
struct FurDrawn
{
    float3 p0;      uint normal;    // of the skin at the root, octahedral
    uint3  ends;    uint look;      // p1 and p2 from p0, halves; FurStrand.look
    uint3  bent;    uint width;     // way of p1 and p2 since last frame from bending alone, halves; half width in mm, half
    uint2  moved;   uint strand;    // way of the root since last frame, halves; number of the strand in its fur
    uint   spare;
};
uint  FurOfVis(uint y)   { return (y >> 26) & 7u; }
uint  DrawnOfVis(uint y) { return (y >> 7) & (kFurMaxDrawn - 1u); }
uint3 FurPackPair(float3 a, float3 b)  { return uint3(f32tof16(a.x) | (f32tof16(a.y) << 16), f32tof16(a.z) | (f32tof16(b.x) << 16), f32tof16(b.y) | (f32tof16(b.z) << 16)); }
void  FurUnpackPair(uint3 v, out float3 a, out float3 b)
{
    const float3 lo = f16tof32(v), hi = f16tof32(v >> 16);
    a = float3(lo.x, hi.x, lo.y);
    b = float3(hi.y, lo.z, hi.z);
}
uint FurPackNormal(float3 n)
{
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    const float2 o = n.z >= 0.0 ? n.xy : (1.0 - abs(n.yx)) * select(n.xy >= 0.0, 1.0, -1.0);
    const uint2 q = uint2(round(saturate(o * 0.5 + 0.5) * 65535.0));
    return q.x | (q.y << 16);
}
float3 FurUnpackNormal(uint v)
{
    const float2 o = float2(v & 0xFFFFu, v >> 16) / 65535.0 * 2.0 - 1.0;
    float3 n = float3(o, 1.0 - abs(o.x) - abs(o.y));
    const float t = saturate(-n.z);
    n.xy += select(n.xy >= 0.0, -t, t);
    return normalize(n);
}

float FurHash(uint h) { h = (h ^ (h >> 15)) * 2654435761u; h = (h ^ (h >> 13)) * 3266489917u; return float((h ^ (h >> 16)) >> 8) * (1.0 / 16777216.0); }

// Share of the strands to draw where a pixel covers `pixel` metres.
float FurShare(FurView f, float pixel) { return min(f.width / max(f.minPixels * pixel, 1e-7), 1.0) * f.density; }

struct FurRoot { float3 position, normal, tangent, bitangent; };

FurRoot MakeFurRoot(FurView f, Instance inst, FurStrand s)
{
    ByteAddressBuffer indices         = ResourceDescriptorHeap[g_View.indexSrv];
    StructuredBuffer<Vertex> vertices = ResourceDescriptorHeap[g_View.vertexSrv];
    const uint3 tri = indices.Load3((f.firstIndex + s.tri * 3u) * 4u) + f.vertexBase;
    const Vertex a = vertices[tri.x], b = vertices[tri.y], c = vertices[tri.z];
    const float u = float(s.bary & 0xFFFFu) / 65535.0, v = float(s.bary >> 16) / 65535.0, w = 1.0 - u - v;
    FurRoot r;
    r.position = TransformPoint(inst, a.position * w + b.position * u + c.position * v);
    r.normal   = normalize(TransformNormal(inst, a.normal * w + b.normal * u + c.normal * v));
    const float3 t = TransformDir(inst, a.tangent.xyz * w + b.tangent.xyz * u + c.tangent.xyz * v);
    r.tangent   = normalize(t - r.normal * dot(r.normal, t));
    r.bitangent = cross(r.normal, r.tangent);
    return r;
}

// Where the root was last frame.
float3 FurRootBefore(FurView f, Instance inst, FurStrand s)
{
    ByteAddressBuffer indices         = ResourceDescriptorHeap[g_View.indexSrv];
    StructuredBuffer<Vertex> vertices = ResourceDescriptorHeap[g_View.vertexSrv];
    const uint3 tri = indices.Load3((f.firstIndex + s.tri * 3u) * 4u);
    const float u = float(s.bary & 0xFFFFu) / 65535.0, v = float(s.bary >> 16) / 65535.0;
    float3 p[3];
    [unroll] for (uint k = 0; k < 3; ++k)
    {
        if (f.prevBase == kInvalidIndex) { p[k] = vertices[tri[k] + f.vertexBase].position; continue; }
        const Vertex q = vertices[f.prevBase + tri[k] / 4u];
        const uint at = tri[k] & 3u;
        p[k] = at == 0u ? q.position : at == 1u ? q.normal : at == 2u ? q.tangent.xyz : float3(q.tangent.w, q.uv);
    }
    return TransformPrevPoint(inst, p[0] * (1.0 - u - v) + p[1] * u + p[2] * v);
}

struct FurCurve
{
    float3 p0, p1, p2;          // quadratic Bezier
    float3 normal;              // of the skin at the root
    float  halfWidth;           // m at the root
};

float3 FurColor(uint look) { const float3 c = float3(look & 255u, (look >> 8) & 255u, (look >> 16) & 255u) / 255.0; return c * c; }

FurDrawn PackFurDrawn(FurCurve c, FurCurve before, float3 moved, FurStrand s, uint strand)
{
    FurDrawn d;
    d.p0     = c.p0;
    d.normal = FurPackNormal(c.normal);
    d.ends   = FurPackPair(c.p1 - c.p0, c.p2 - c.p0);
    d.look   = s.look;
    d.bent   = FurPackPair(before.p1 - c.p1, before.p2 - c.p2);
    d.width  = f32tof16(c.halfWidth * 1000.0);
    d.moved  = uint2(f32tof16(moved.x) | (f32tof16(moved.y) << 16), f32tof16(moved.z));
    d.strand = strand;
    d.spare  = 0u;
    return d;
}
FurCurve UnpackFurDrawn(FurDrawn d, out FurCurve before, out float3 moved)
{
    FurCurve c;
    float3 a, b;
    FurUnpackPair(d.ends, a, b);
    c.p0 = d.p0;
    c.p1 = d.p0 + a;
    c.p2 = d.p0 + b;
    c.normal = FurUnpackNormal(d.normal);
    c.halfWidth = f16tof32(d.width) * 0.001;
    before = c;
    FurUnpackPair(d.bent, a, b);
    before.p1 += a;
    before.p2 += b;
    moved = float3(f16tof32(d.moved.x), f16tof32(d.moved.x >> 16), f16tof32(d.moved.y));
    return c;
}

// The curve of a strand of this length as the pose wants it. halfWidth is left to the caller.
FurCurve FurRest(FurView f, FurStrand s, FurRoot r, float len)
{
    FurCurve c;
    const float2 along = (float2(s.shape & 1023u, (s.shape >> 10) & 1023u) - 511.0) / 511.0;
    const float up = sqrt(saturate(1.0 - dot(along, along)));
    const float3 lie = r.tangent * along.x + r.bitangent * along.y + r.normal * up;
    const float2 pull = (float2(s.clump & 4095u, (s.clump >> 12) & 4095u) - 2047.0) / 2047.0 * kFurClumpRange * f.clump;
    const float3 toTuft = r.tangent * pull.x + r.bitangent * pull.y;

    const float3 rise = normalize(lie + r.normal * 0.55);
    float3 fall = lie + f.gravity * (0.6 + 0.8 * len / 0.05) + f.wind;
    if (f.curl > 0.0)
    {
        const float a = float(s.clump >> 24) * (6.2831853 / 256.0) + float(s.look >> 24) * (1.2 / 256.0);
        fall += (r.tangent * cos(a) + r.bitangent * sin(a)) * f.curl;
    }
    fall = normalize(fall);
    fall += r.normal * max(0.06 - dot(fall, r.normal), 0.0);        // never into the skin
    c.p0 = r.position - r.normal * 0.0004;
    c.p1 = r.position + rise * (0.42 * len) + toTuft * 0.30;
    c.p2 = c.p1 + fall * (0.58 * len) + toTuft * 0.62;
    c.normal = r.normal;
    c.halfWidth = 0.0;
    return c;
}

// T13.4: what the three guides around a strand do, now and last frame.
FurSway FurSwayOf(FurView f, uint strand)
{
    StructuredBuffer<uint2> links  = ResourceDescriptorHeap[f.links];
    StructuredBuffer<FurSway> sway = ResourceDescriptorHeap[f.sway];
    const uint2 l = links[strand];
    const float w1 = float((l.y >> 16) & 255u) / 255.0, w2 = float(l.y >> 24) / 255.0;
    const uint3 id = uint3(l.x & 0xFFFFu, l.x >> 16, l.y & 0xFFFFu);
    const float3 w = float3(1.0 - w1 - w2, w1, w2);
    FurSway sum = (FurSway)0;
    [unroll] for (uint k = 0; k < 3; ++k)
    {
        const FurSway g = sway[id[k]];
        sum.now1 += g.now1 * w[k];
        sum.now2 += g.now2 * w[k];
        sum.before1 += g.before1 * w[k];
        sum.before2 += g.before2 * w[k];
    }
    return sum;
}

// Bends a strand by that much. Its two parts keep their lengths and stay out of the skin.
void FurBend(float3 d1, float3 d2, float len, inout FurCurve c)
{
    const float3 a = c.p1 - c.p0, b = c.p2 - c.p1;
    const float la = length(a), lb = length(b);
    float3 p1 = a + d1 * len, p2 = a + b + d2 * len;     // from the root
    p1 += c.normal * max(0.08 * la - dot(p1, c.normal), 0.0);
    p1 *= la / max(length(p1), 1e-6);
    p2 += c.normal * max(0.05 * (la + lb) - dot(p2, c.normal), 0.0);
    const float3 q = p2 - p1;
    c.p1 = c.p0 + p1;
    c.p2 = c.p1 + q * (lb / max(length(q), 1e-6));
}

// False: not drawn at this distance. `before`: the same strand bent as last frame, on this frame's root.
bool MakeFurCurves(FurView f, FurStrand s, FurRoot r, uint strand, out FurCurve c, out FurCurve before)
{
    c = before = (FurCurve)0;
    // Fewer, wider strands with the distance; the last tenth of them grows and shrinks, so none pops.
    const float share = FurShare(f, distance(r.position, g_View.cameraPos.xyz) * f.pixel);
    const float rank = float(strand % kFurChunk) + FurHash(strand / kFurChunk + 77u), limit = share * float(kFurChunk);
    if (rank >= limit) return false;
    const float grown = share >= f.density ? 1.0 : saturate((limit - rank) / (0.12 * limit));

    const float len = float(s.shape >> 20) / 4095.0 * kFurMaxLength * f.lengthScale * (0.25 + 0.75 * grown);
    c = FurRest(f, s, r, len);
    before = c;
    [branch] if (f.sway != kInvalidIndex)
    {
        const FurSway sway = FurSwayOf(f, strand);
        FurBend(sway.now1, sway.now2, len, c);
        FurBend(sway.before1, sway.before2, len, before);
    }
    c.halfWidth = 0.5 * f.width * (f.density / max(share, 1e-6)) * (0.75 + 0.5 * float(s.look >> 24) / 255.0) * lerp(0.4, 1.0, grown);
    return true;
}

bool MakeFurCurve(FurView f, FurStrand s, FurRoot r, uint strand, out FurCurve c)
{
    FurCurve before;    // unused: the compiler drops it
    return MakeFurCurves(f, s, r, strand, c, before);
}

float3 FurAt(FurCurve c, float t) { return lerp(lerp(c.p0, c.p1, t), lerp(c.p1, c.p2, t), t); }
float3 FurTangent(FurCurve c, float t) { const float3 d = lerp(c.p1 - c.p0, c.p2 - c.p1, t); return d * rsqrt(max(dot(d, d), 1e-14)); }
float  FurWidth(FurCurve c, float t) { return c.halfWidth * (1.0 - 0.72 * t * t); }

// ---- how much fur lies between two points --------------------------------------------------------
// Strands crossed on average on the way from p along l: the density volume holds their side area per volume (1/m).
float FurBetween(FurView f, float3 p, float3 l, float reach, uint steps, float noise)
{
    Texture3D<float> volume = ResourceDescriptorHeap[f.volumeSrv];
    float sum = 0.0, from = 0.0;
    [loop] for (uint i = 0; i < steps; ++i)
    {
        // Steps grow: short ones at the start, where fur is dense and close.
        const float to = reach * pow(float(i + 1u) / float(steps), 1.8);
        const float3 uvw = (p + l * lerp(from, to, noise) - f.volumeLow) / f.volumeSize;
        if (any(uvw < 0.0) || any(uvw > 1.0)) break;
        sum += volume.SampleLevel(g_LinearClamp, uvw, 0) * (to - from);
        from = to;
    }
    return sum * f.shadow;
}
#endif
