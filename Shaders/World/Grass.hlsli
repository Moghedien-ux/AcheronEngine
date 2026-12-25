#ifndef ACHERON_WORLD_GRASS_HLSLI
#define ACHERON_WORLD_GRASS_HLSLI
// =====================================================================================
// T11.4 grass on the large terrain: blades generated in the mesh shader, nothing stored per blade.
//
// The world is divided into fixed cells of 1 m with up to 800 ranked blade places each. A blade's shape follows from its
// cell and rank only. Further away, the places with high ranks drop out one by one and the remaining blades widen, so the
// ground stays covered (after "Procedural Grass in 'Ghost of Tsushima'", Wohllaib, GDC 2021). Cells are drawn in blocks of
// 1, 2, 4, 8 or 16 m; the block size only decides how many blades share a mesh shader group.
// A map of 512 x 512 texels, one per terrain sample (0.5 m), holds the height of the drawn ground, its normal and the
// grass density around the camera. A second one holds how far passing objects push the blades over.
// Layouts must match Engine/Source/Render/GrassSystem.cpp.
// =====================================================================================
#include "WorldShared.hlsli"

static const uint  kGrassVis        = 0xFFFFFFFEu; // visibility x; y = bit31 | list item << 12 | blade << 4 | triangle (bit31: no mesh instance, like impostors)
static const uint  kGrassMapSide    = 512u;        // texels
static const float kGrassTexel      = 0.5;         // m
static const uint  kGrassBendSide   = 512u;
static const float kGrassBendTexel  = 0.125;       // m
static const uint  kGrassRanks      = 800u;        // blade places per 1 m cell
static const uint  kGrassWindSide   = 128u;
static const float kGrassWindTexel  = 2.0;         // m

struct GrassView            // one element
{
    int2   cellBase;        // the 1 m cell at `corner`, modulo 65536: names blades independently of the render origin
    uint2  mapWrap;         // map texel that holds the sample at the window's low corner
    float2 mapCorner;       // low corner of the map's window, relative to the render origin
    float2 bendCorner;
    uint2  bendWrap;
    float2 windCorner;
    uint   heightSrv, groundSrv, bendSrv, windSrv;   // R32F, RGBA8 (normal xz, density, dryness), RG16F, RGBA16F
    float  height, width, bend, wind;                // m, m, 0..1, strength
    float  fullDensity;     // m: every blade up to here, then fewer with 1 / distance
    float  reach;           // m
    float  density;         // 0..1 of the places
    float  pixel;           // m per render pixel and metre of distance
    uint   material;
    uint   entityId;
    uint   listSrv;
    float  time;            // s, wrapped
    float  prevTime;
    float3 tipColor;  float roughness;
    float3 baseColor; float pad;
};

struct GrassItem { int2 cell; uint info; uint pad; };   // cell of 1 m relative to cellBase; info = level | group << 4

static const uint kGrassLevels = 5u;
static const uint kGrassSegments[kGrassLevels] = { 3u, 2u, 1u, 1u, 1u };    // quads per blade, the last one a triangle
static const uint kGrassBlades[kGrassLevels]   = { 32u, 48u, 80u, 80u, 80u };  // per mesh shader group

float GrassDensityAt(GrassView g, float dist)   // share of the places that carry a blade
{
    return g.density * (dist <= g.fullDensity ? 1.0 : g.fullDensity / dist);
}

uint GrassHash(uint2 cell, uint rank)
{
    uint h = cell.x * 374761393u + cell.y * 668265263u + rank * 2246822519u;
    h = (h ^ (h >> 15)) * 2654435761u;
    h = (h ^ (h >> 13)) * 3266489917u;
    return h ^ (h >> 16);
}

// ---- maps ---------------------------------------------------------------------------------
uint2 GrassMapTexel(GrassView g, int2 t) { return (uint2(clamp(t, 0, int(kGrassMapSide) - 1)) + g.mapWrap) & (kGrassMapSide - 1u); }

// Height of the drawn ground: the two triangles of a terrain quad, like TerrainTriangle.
float GrassGroundHeight(GrassView g, float2 p)
{
    Texture2D<float> heights = ResourceDescriptorHeap[g.heightSrv];
    const float2 q = (p - g.mapCorner) / kGrassTexel;
    const int2 i = int2(floor(q));
    const float2 f = q - float2(i);
    const float a = heights[GrassMapTexel(g, i)], d = heights[GrassMapTexel(g, i + 1)];
    if (f.y > f.x) { const float b = heights[GrassMapTexel(g, i + int2(0, 1))]; return a + (d - b) * f.x + (b - a) * f.y; }
    const float c = heights[GrassMapTexel(g, i + int2(1, 0))];
    return a + (c - a) * f.x + (d - c) * f.y;
}

float4 GrassGround(GrassView g, float2 p)
{
    Texture2D<float4> ground = ResourceDescriptorHeap[g.groundSrv];
    return ground[GrassMapTexel(g, int2(floor((p - g.mapCorner) / kGrassTexel + 0.5)))];
}

float2 GrassBendAt(GrassView g, float2 p)
{
    const float2 q = (p - g.bendCorner) / kGrassBendTexel;
    if (any(q < 1.0) || any(q > float(kGrassBendSide) - 2.0)) return 0.0;
    Texture2D<float2> bend = ResourceDescriptorHeap[g.bendSrv];
    return bend.SampleLevel(g_LinearWrap, (q + 0.5 + float2(g.bendWrap)) / float(kGrassBendSide), 0);
}

// xy: velocity, z: gust 0..1
float3 GrassWindAt(GrassView g, float2 p)
{
    Texture2D<float4> wind = ResourceDescriptorHeap[g.windSrv];
    return wind.SampleLevel(g_LinearClamp, (p - g.windCorner) / (kGrassWindTexel * float(kGrassWindSide)), 0).xyz;
}

// ---- a blade --------------------------------------------------------------------------------
struct GrassBlade
{
    float3 root, control, tip;  // quadratic Bezier
    float2 side;                // across the blade, unit
    float  halfWidth;
    float  tint;                // 0..1
    float  dryness;
    uint   segments;
};

bool MakeGrassBlade(GrassView g, GrassItem item, uint index, float time, out GrassBlade b)
{
    b = (GrassBlade)0;
    const uint level = item.info & 15u, group = item.info >> 4, blocks = 1u << level;
    const uint at = group * kGrassBlades[level] + index, cells = blocks * blocks;
    const int2 cell = item.cell + int2(at % cells % blocks, at % cells / blocks);
    const uint rank = at / cells;
    if (rank >= kGrassRanks) return false;
    const uint h = GrassHash(uint2(g.cellBase + cell) & 65535u, rank), h2 = GrassHash(uint2(h, h >> 7), rank + 1u);
    const float2 inCell = float2(h & 1023u, (h >> 10) & 1023u) * (1.0 / 1024.0);
    const float2 p = g.mapCorner + float2(cell) + inCell;

    const float2 away = p - g_View.cameraPos.xz;
    const float4 ground = GrassGround(g, p);
    const float y = GrassGroundHeight(g, p);
    const float dist = length(float3(away.x, y - g_View.cameraPos.y, away.y));
    // Ranks leave smoothly: a blade shrinks over the last fifth of the density at which it goes.
    const float share = GrassDensityAt(g, dist) * ground.z;
    const float left = share * float(kGrassRanks) - float(rank);
    if (left <= 0.0 || dist >= g.reach) return false;
    float grown = saturate(left / max(0.2 * share * float(kGrassRanks), 1.0)) * saturate((g.reach - dist) / (0.15 * g.reach));
    const float r0 = float(h2 & 1023u) / 1023.0, r1 = float((h2 >> 10) & 1023u) / 1023.0, r2 = float(h2 >> 20) / 4095.0;

    // Clumps of a few decimetres share a direction and a height.
    const uint2 clump = uint2(int2(floor((float2(g.cellBase + cell) + inCell) * 2.2)));
    const uint hc = GrassHash(clump, 977u);
    const float ca = float(hc & 1023u) * (6.2831853 / 1024.0), angle = lerp(ca, r0 * 6.2831853, 0.45);
    const float height = g.height * (0.55 + 0.6 * r1) * (0.75 + 0.5 * float((hc >> 10) & 1023u) / 1023.0) * (0.45 + 0.55 * ground.z) * grown;
    if (height < 0.015) return false;

    const float3 up = normalize(float3((ground.x * 2.0 - 1.0) * 0.5, 1.0, (ground.y * 2.0 - 1.0) * 0.5));
    const float2 facing = float2(cos(angle), sin(angle));
    const float3 wind = GrassWindAt(g, p);
    const float flutter = sin(time * (4.0 + 3.0 * r2) + r0 * 6.2831853 + dot(p, float2(0.9, 0.7))) * (0.05 + 0.10 * wind.z);
    float2 lean = facing * (g.bend * (0.25 + 0.65 * r2)) + (wind.xy * 0.34 + facing * flutter) * g.wind;
    const float2 pushed = GrassBendAt(g, p);
    lean += pushed * 1.6;
    const float amount = length(lean), limited = amount / (1.0 + 0.45 * amount);    // never flat, never longer
    lean *= limited / max(amount, 1e-4);
    const float rise = sqrt(max(1.0 - 0.8 * limited * limited, 0.06)) * (1.0 - 0.55 * saturate(length(pushed)));

    b.root    = float3(p.x, y - 0.02, p.y);
    b.tip     = b.root + (up * rise + float3(lean.x, 0.0, lean.y)) * height;
    b.control = b.root + (up * (0.62 * rise) + float3(lean.x, 0.0, lean.y) * 0.18) * height;
    // Turned a little towards the camera, so blades seen edge-on do not vanish.
    float2 side = float2(-facing.y, facing.x);
    const float2 view = away / max(length(away), 1e-3), across = float2(-view.y, view.x);
    side = normalize(side + across * (dot(side, across) < 0.0 ? -0.6 : 0.6));
    b.side = side;
    // Fewer blades cover the same ground; and never much thinner than a pixel.
    const float wide = min(1.0 / max(GrassDensityAt(g, dist) / max(g.density, 1e-3), 0.05), 10.0);
    const float pixel = dist * g.pixel;
    b.halfWidth = 0.5 * max(g.width * (0.7 + 0.6 * r0) * (0.4 + 0.6 * wide), 0.7 * pixel) * lerp(0.5, 1.0, grown);
    b.tint      = float((hc >> 20) & 1023u) / 1023.0 * 0.6 + r1 * 0.4;
    b.dryness   = ground.w;
    b.segments  = kGrassSegments[level];
    return true;
}

float3 GrassCurve(GrassBlade b, float t) { return lerp(lerp(b.root, b.control, t), lerp(b.control, b.tip, t), t); }

// Vertices come in pairs from the root up; the last one is the tip. uv: across -1..1, along 0..1.
float3 GrassVertex(GrassBlade b, uint v, out float2 uv)
{
    const float t = float(v >> 1) / float(b.segments);
    const float s = v == b.segments * 2u ? 0.0 : (v & 1u) ? 1.0 : -1.0;
    uv = float2(s, t);
    const float w = b.halfWidth * s * (1.0 - 0.75 * t * t);
    return GrassCurve(b, t) + float3(b.side.x, 0.0, b.side.y) * w;
}

uint3 GrassTriangle(uint tri) { return (tri & 1u) ? uint3(tri + 1u, tri, tri + 2u) : uint3(tri, tri + 1u, tri + 2u); }

GrassView LoadGrass(uint srv)
{
    StructuredBuffer<GrassView> v = ResourceDescriptorHeap[srv];
    return v[0];
}
bool IsGrass(uint2 vis) { return vis.x == kGrassVis; }
#endif
