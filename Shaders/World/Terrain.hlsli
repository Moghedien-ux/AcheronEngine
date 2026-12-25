#ifndef ACHERON_WORLD_TERRAIN_HLSLI
#define ACHERON_WORLD_TERRAIN_HLSLI
// =====================================================================================
// T11.1 large terrain - shared by culling, drawing, shadows and the material resolve.
//
// Continuous distance-dependent level of detail (Strugar 2009, "Continuous Distance-Dependent
// Level of Detail for Rendering Heightmaps") over a streamed tile pyramid. A tile is 256 x 256
// quads, drawn as 32 x 32 patches of 8 x 8 quads. A patch is replaced by its four children
// when its box comes closer than the finer level's range; vertices slide onto the coarser
// level's surface before that range ends, so neighbouring levels meet exactly.
// Everything that decides about a vertex or a patch uses whole sample indices and the same
// expressions on both sides of an edge: equal inputs, equal bits, no cracks.
// Layouts must match Engine/Source/Render/TerrainSystem.cpp.
// =====================================================================================
#include "WorldShared.hlsli"

static const uint kTerrainMaxLevels  = 8u;
static const uint kTerrainMaxSlots   = 256u;
static const int  kTerrainQuads      = 256;
static const uint kTerrainPatches    = 32u;         // per tile side
static const int  kTerrainPatchQuads = 8;
static const uint kTerrainVis        = 0xFFFFFFFFu; // visibility x; y = bit31 | slot << 17 | patch << 7 | triangle

struct TerrainView          // one element, WorldView.terrainSrv.x
{
    float3 corner;          // lowest x and z, height 0, relative to the render origin
    uint   levels;
    uint   material;
    uint   entityId;
    uint   slotSrv;         // StructuredBuffer<TerrainSlot>
    uint   pageSrv;         // StructuredBuffer<uint>: 16 x 16 toroidal entries per level, slot | x << 8 | z << 16 | valid << 31
    uint   heightSrv;       // Texture2DArray<float>, 259^2, metres: read with TerrainHeightOf (holes)
    uint   normalSrv;       // Texture2DArray<float2>, 259^2, xz of the unit normal
    uint   splatSrv;        // Texture2DArray<float4>, 131^2
    uint   boundsSrv;       // Texture2DArray<float2>, 32^2: lowest and highest height below a patch, finer levels included
    float4 range[kTerrainMaxLevels];  // x geometry range, y morph start, z 1 / morph length, w shading range (m)
    float  shadowDrop;      // casters sit this share of their spacing below the surface
    uint   deformSrv;       // T11.6: StructuredBuffer<DeformView> (kInvalidIndex = off)
    uint   holes;           // T26.10: some tile has holes
    float  pad;
};

struct DeformView           // T11.6, GroundDeform.hlsli
{
    float2 corner;          // of the window, relative to the render origin
    int2   tile;            // the same as a place on the terrain, in quads of level 0
    uint   mapSrv;          // Texture2D<float>, 2048^2
    uint   maskSrv;         // Texture2D<uint>, 128^2: not 0 = touched
    float  snowDepth, mudDepth;  // m
    float  fineEnd;         // m: fine geometry up to here
    float  weatherSnow;     // 0..1
    float2 pad;
};

struct TerrainSlot          // 32 bytes
{
    int2   tile;
    uint   level;
    uint   parent;          // slot
    uint   children;        // bits: which of the four finer tiles are resident
    float  minY, maxY;      // m above the corner
    uint   used;            // bit 0, bit 1: has holes (T26.10)
};

TerrainView LoadTerrain()
{
    StructuredBuffer<TerrainView> v = ResourceDescriptorHeap[g_View.terrainSrv.x];
    return v[0];
}

float TerrainSpacing(uint level) { return 0.5 * float(1u << level); }

bool IsTerrain(uint2 vis) { return vis.x == kTerrainVis; }
uint2 PackTerrainVis(uint slot, uint patch, uint tri) { return uint2(kTerrainVis, 0x80000000u | (slot << 17) | (patch << 7) | tri); }

// T11.6: depth of snow (x) and mud (y) for layer weights.
float2 TerrainCoverKind(DeformView v, float4 splat)
{
    const float4 w = splat / max(dot(splat, 1.0), 1e-4);
    const float snow = saturate(max(smoothstep(0.25, 0.8, w.w), v.weatherSnow * smoothstep(0.7, 0.3, w.y)));
    return float2(snow * v.snowDepth, smoothstep(0.45, 0.85, w.z) * v.mudDepth * (1.0 - snow));
}

// The same summed up at a sample of a level 0 tile. The layers have half the resolution; the four lookups come in the same order on both sides of a tile's edge.
float TerrainCover(TerrainView t, DeformView v, uint slot, int2 q)
{
    Texture2DArray<float4> splats = ResourceDescriptorHeap[t.splatSrv];
    const int2 a = (q >> 1) + 1, b = ((q + 1) >> 1) + 1;
    const float2 k = TerrainCoverKind(v, 0.25 * (((splats.Load(int4(a, slot, 0)) + splats.Load(int4(b.x, a.y, slot, 0))) + splats.Load(int4(a.x, b.y, slot, 0))) + splats.Load(int4(b, slot, 0))));
    return k.x + k.y;
}

// ---- T26.10 holes ---------------------------------------------------------------------------------------
// A sample inside of a hole is stored 16384 m lower for each third of a quad that it lies away from the hole's edge (3: that or more).
float TerrainHeightOf(float raw) { return raw + 16384.0 * floor((8192.0 - raw) * (1.0 / 16384.0)); }
uint TerrainHoleBand(float raw) { return uint(max(floor((8192.0 - raw) * (1.0 / 16384.0)), 0.0)); }

// The sample where it is drawn. Those just inside of a hole are drawn into to its edge, which makes it round; triangles with three samples in the
// hole are left out (TerrainGone).
float3 TerrainHeld(TerrainView t, int2 tile, uint level, uint slot, int2 q)
{
    Texture2DArray<float> heights = ResourceDescriptorHeap[t.heightSrv];
    const float spacing = TerrainSpacing(level), raw = heights.Load(int4(q + 1, slot, 0)), h = TerrainHeightOf(raw);
    const int2 g = tile * kTerrainQuads + q;
    float3 p = t.corner + float3(float(g.x) * spacing, h, float(g.y) * spacing);
    const uint band = TerrainHoleBand(raw);
    [branch] if (band != 0u)
    {
        float2 to = 0.0, slope = 0.0;
        bool rim = false;
        for (int j = -1; j <= 1; ++j)
            for (int i = -1; i <= 1; ++i)
            {
                if (i == 0 && j == 0) continue;
                const float r = heights.Load(int4(q + 1 + int2(i, j), slot, 0));
                const uint b = TerrainHoleBand(r);
                rim = rim || b == 0u;
                to += float2(i, j) * (float(3u - min(b, 3u)) / float(i * i + j * j));
                if (i == 0) slope.y += 0.5 * float(j) * TerrainHeightOf(r);
                if (j == 0) slope.x += 0.5 * float(i) * TerrainHeightOf(r);
            }
        if (rim && dot(to, to) > 1e-4)
        {
            to = normalize(to) * ((float(min(band, 3u)) - 0.5) / 3.0);
            p += float3(to.x * spacing, dot(to, slope), to.y * spacing);
        }
    }
    return p;
}

// A vertex of the drawn surface. q: sample in the tile, 0..256.
float3 TerrainVertex(TerrainView t, TerrainSlot s, uint slot, int2 q, bool withCover = true)
{
    Texture2DArray<float> heights = ResourceDescriptorHeap[t.heightSrv];
    const float spacing = TerrainSpacing(s.level);
    const int2 g = s.tile * kTerrainQuads + q;
    const bool holes = (s.used & 2u) != 0u;
    float3 p = t.corner + float3(float(g.x) * spacing, heights.Load(int4(q + 1, slot, 0)), float(g.y) * spacing);
    [branch] if (holes) p = TerrainHeld(t, s.tile, s.level, slot, q);
    if (withCover && s.level == 0u && t.deformSrv != kInvalidIndex)
    {
        // Snow and mud rise above the ground near the camera, and are gone before the vertices start to slide.
        const float end = min(t.range[0].y, 90.0), up = saturate((end - distance(p, g_View.cameraPos.xyz)) / (0.4 * end));
        if (up > 0.0)
        {
            StructuredBuffer<DeformView> deform = ResourceDescriptorHeap[t.deformSrv];
            p.y += TerrainCover(t, deform[0], slot, q) * up;
            return p;
        }
    }
    if (s.level + 1u >= t.levels) return p;
    const float k = saturate((distance(p, g_View.cameraPos.xyz) - t.range[s.level].y) * t.range[s.level].z);
    if (k <= 0.0) return p;
    const int2 e = g & ~1;
    const int2 pq = (q >> 1) + (s.tile & 1) * (kTerrainQuads / 2);
    float3 to = t.corner + float3(float(e.x) * spacing, heights.Load(int4(pq + 1, s.parent, 0)), float(e.y) * spacing);
    [branch] if (holes) to = TerrainHeld(t, s.tile >> 1, s.level + 1u, s.parent, pq);
    return k >= 1.0 ? to : lerp(p, to, k);
}

// Is there no ground at this sample? As the vertex above: what has slid onto the coarser level goes by that one.
bool TerrainSampleGone(TerrainView t, TerrainSlot s, uint slot, int2 q, bool slides)
{
    Texture2DArray<float> heights = ResourceDescriptorHeap[t.heightSrv];
    const float raw = heights.Load(int4(q + 1, slot, 0));
    if (slides && s.level + 1u < t.levels)
    {
        const int2 g = s.tile * kTerrainQuads + q;
        const float3 p = t.corner + float3(float(g.x) * TerrainSpacing(s.level), TerrainHeightOf(raw), float(g.y) * TerrainSpacing(s.level));
        if ((distance(p, g_View.cameraPos.xyz) - t.range[s.level].y) * t.range[s.level].z >= 1.0)
            return TerrainHoleBand(heights.Load(int4((q >> 1) + (s.tile & 1) * (kTerrainQuads / 2) + 1, s.parent, 0))) != 0u;
    }
    return TerrainHoleBand(raw) != 0u;
}
bool TerrainGone(TerrainView t, TerrainSlot s, uint slot, int2 a, int2 b, int2 c, bool slides = true)
{
    if ((s.used & 2u) == 0u) return false;
    return TerrainSampleGone(t, s, slot, a, slides) && TerrainSampleGone(t, s, slot, b, slides) && TerrainSampleGone(t, s, slot, c, slides);
}

// The same without morphing, lowered a little: shadow casters.
float3 TerrainCasterVertex(TerrainView t, TerrainSlot s, uint slot, int2 q)
{
    Texture2DArray<float> heights = ResourceDescriptorHeap[t.heightSrv];
    const float spacing = TerrainSpacing(s.level);
    const int2 g = s.tile * kTerrainQuads + q;
    [branch] if ((s.used & 2u) != 0u) return TerrainHeld(t, s.tile, s.level, slot, q) - float3(0.0, t.shadowDrop * spacing, 0.0);
    return t.corner + float3(float(g.x) * spacing, heights.Load(int4(q + 1, slot, 0)) - t.shadowDrop * spacing, float(g.y) * spacing);
}

int2 TerrainPatchOrigin(uint patch) { return int2(patch % kTerrainPatches, patch / kTerrainPatches) * kTerrainPatchQuads; }

// Corners of the triangle in patch quads. Quad (x, y): triangles (0,0) (0,1) (1,1) and (0,0) (1,1) (1,0), clockwise from above.
void TerrainTriangle(uint tri, out int2 a, out int2 b, out int2 c)
{
    const uint quad = tri >> 1;
    a = int2(quad % uint(kTerrainPatchQuads), quad / uint(kTerrainPatchQuads));
    b = (tri & 1u) ? a + 1 : a + int2(0, 1);
    c = (tri & 1u) ? a + int2(1, 0) : a + 1;
}

struct TerrainBox { float3 lo, hi; };

// A patch and the four that replace it decide with the distance of the same box, each on its own. `precise`: they must
// get the same bits, or once in some thousand frames neither (a hole) or both draw.
TerrainBox TerrainPatchBox(TerrainView t, TerrainSlot s, uint slot, uint2 patch)
{
    Texture2DArray<float2> bounds = ResourceDescriptorHeap[t.boundsSrv];
    const float2 y = bounds.Load(int4(patch, slot, 0));
    const float spacing = TerrainSpacing(s.level);
    const int2 g = s.tile * kTerrainQuads + int2(patch) * kTerrainPatchQuads;
    precise const float3 lo = t.corner + float3(float(g.x) * spacing, y.x, float(g.y) * spacing);
    precise const float3 hi = t.corner + float3(float(g.x + kTerrainPatchQuads) * spacing, y.y, float(g.y + kTerrainPatchQuads) * spacing);
    TerrainBox b;
    b.lo = lo;
    b.hi = hi;
    if (t.deformSrv != kInvalidIndex) b.hi.y += 0.5;  // T11.6: room for snow
    return b;
}

float TerrainBoxDistance(TerrainBox b)
{
    precise const float3 d = max(max(b.lo - g_View.cameraPos.xyz, g_View.cameraPos.xyz - b.hi), 0.0);
    precise const float r = sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
    return r;
}

// ---- surface lookups (any position on the terrain) ----------------------------------------
uint TerrainPage(TerrainView t, uint level, int2 tile)
{
    StructuredBuffer<uint> pages = ResourceDescriptorHeap[t.pageSrv];
    const uint e = pages[level * 256u + uint(tile.y & 15) * 16u + uint(tile.x & 15)];
    return (e >> 8) == (0x800000u | uint(tile.x) | (uint(tile.y) << 8)) ? e & 255u : kInvalidIndex;
}

struct TerrainSurface
{
    float3 normal;
    float4 splat;   // grass, rock, dirt, snow
};

// Normal and layer weights at `p`, from the level whose samples suit the distance, blended into the next one.
TerrainSurface TerrainSurfaceAt(TerrainView t, float3 p)
{
    Texture2DArray<float2> normals = ResourceDescriptorHeap[t.normalSrv];
    Texture2DArray<float4> splats  = ResourceDescriptorHeap[t.splatSrv];
    const float dist = distance(p, g_View.cameraPos.xyz);
    uint level = 0;
    while (level + 1u < t.levels && dist >= t.range[level].w) ++level;
    float w = 1.0;
    if (level + 1u < t.levels) w = saturate((1.0 - dist / t.range[level].w) * (1.0 / 0.3));

    TerrainSurface o;
    float2 n = 0.0;
    o.splat = 0.0;
    float sum = 0.0;
    const float2 local = p.xz - t.corner.xz;
    for (uint l = level; l < t.levels && sum < 0.999; ++l)
    {
        const float tileSize = TerrainSpacing(l) * float(kTerrainQuads);
        const int count = int(1u << (t.levels - 1u - l));
        const int2 tile = clamp(int2(floor(local / tileSize)), 0, count - 1);
        const uint slot = TerrainPage(t, l, tile);
        if (slot == kInvalidIndex) continue;
        const float share = sum > 0.0 ? 1.0 - sum : (l == level ? w : 1.0);
        const float2 q = (local / tileSize - float2(tile)) * float(kTerrainQuads);
        if (share > 0.0)
        {
            n       += share * normals.SampleLevel(g_LinearClamp, float3((q + 1.5) / float(kTerrainQuads + 3), slot), 0);
            o.splat += share * splats.SampleLevel(g_LinearClamp, float3((q * 0.5 + 1.5) / float(kTerrainQuads / 2 + 3), slot), 0);
            sum += share;
        }
    }
    o.normal = sum > 0.0 ? normalize(float3(n.x, sqrt(max(1.0 - dot(n, n), 1e-4)), n.y)) : float3(0, 1, 0);
    if (sum <= 0.0) o.splat = float4(1, 0, 0, 0);
    return o;
}

// ---- ground materials ---------------------------------------------------------------------
// Gradient noise with derivatives (value, d/dx, d/dz) on a lattice that repeats every 4096 m, like WorldView.worldTile.
// `turn`: whole numbers (a, b) that rotate the lattice (and shrink it by their length) without breaking that period, so
// that octaves do not line up with each other or the world axes.
float3 GroundNoise(float2 p, float cell, float2 turn, uint salt)
{
    const float2 c = float2(turn.x * p.x + turn.y * p.y, turn.x * p.y - turn.y * p.x) / cell;
    const float2 i = floor(c), f = c - i;
    const int mask = int(4096.0 / cell) - 1;
    float2 g[4];
    float v[4];
    for (uint k = 0; k < 4; ++k)
    {
        const float2 o = float2(k & 1u, k >> 1u);
        const uint2 q = uint2(int2(i + o) & mask);
        uint h = q.x * 374761393u + q.y * 668265263u + salt * 2246822519u;
        h = (h ^ (h >> 13)) * 1274126177u;
        h ^= h >> 16;
        g[k] = float2(h & 0xFFu, (h >> 8) & 0xFFu) * (2.0 / 255.0) - 1.0;
        v[k] = dot(g[k], f - o);
    }
    const float2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0), du = 30.0 * f * f * (f * (f - 2.0) + 1.0);
    const float d = v[0] - v[1] - v[2] + v[3];
    const float value = v[0] + (v[1] - v[0]) * u.x + (v[2] - v[0]) * u.y + d * u.x * u.y;
    const float2 s = (g[0] + (g[1] - g[0]) * u.x + (g[2] - g[0]) * u.y + (g[0] - g[1] - g[2] + g[3]) * u.x * u.y +
                      du * (float2(v[1], v[2]) - v[0] + d * u.yx)) / cell;
    return 1.8 * float3(value, turn.x * s.x - turn.y * s.y, turn.y * s.x + turn.x * s.y);
}

static const uint kInstanceTerrain = 16384u;  // Instance.flags bit14: ray mesh, layer weights in the tangent

// What TerrainGround averages to (ray hits).
float3 TerrainMeanAlbedo(float4 splat)
{
    const float4 w = splat / max(dot(splat, 1.0), 1e-4);
    return float3(0.135, 0.160, 0.050) * w.x + float3(0.280, 0.258, 0.230) * w.y + float3(0.223, 0.162, 0.103) * w.z + float3(0.83, 0.87, 0.92) * w.w;
}

struct GroundMaterial { float3 albedo; float roughness; float3 normal; };

// Blends the four layers with procedural colour and relief. `footprint`: metres a pixel covers; detail finer than that fades to its mean.
GroundMaterial TerrainGround(float3 worldPos, float3 n, float4 splat, float footprint)
{
    const float3 p = worldPos + g_View.worldTile.xyz;
    float3 oct[5];
    static const float kCell[5] = { 0.5, 2.0, 16.0, 128.0, 512.0 };                                                     // m
    static const float2 kTurn[5] = { float2(3, 2), float2(2, 1), float2(1, 3), float2(1, 2), float2(1, 1) };
    static const float kSize[5] = { 0.139, 0.894, 5.06, 57.2, 362.0 };  // kCell / length(kTurn)
    [unroll]
    for (uint i = 0; i < 5; ++i)
    {
        const float keep = saturate(1.5 - 2.0 * footprint / kSize[i]);
        oct[i] = keep > 0.0 ? GroundNoise(p.xz, kCell[i], kTurn[i], i + 1u) * keep : 0.0;
    }
    const float broad = 0.5 * oct[4].x + 0.35 * oct[3].x + 0.25 * oct[2].x, fine = 0.6 * oct[1].x + 0.5 * oct[0].x;

    // Layers meet along a ragged line: the noise decides which one lies on top.
    float4 w = splat / max(dot(splat, 1.0), 1e-4);
    const float ragged = 0.5 * oct[2].x + 0.35 * oct[1].x + 0.15 * oct[0].x;
    const float4 relief = float4(-0.10, 0.30, 0.0, 0.05) * ragged;
    w = saturate(w * (1.0 + 2.0 * relief) + relief * (w > 0.02) * (1.0 - w));
    w *= w;
    w /= max(dot(w, 1.0), 1e-4);

    const float3 grass = lerp(float3(0.085, 0.135, 0.032), float3(0.205, 0.195, 0.075), saturate(0.42 + 0.75 * broad + 0.18 * fine)) * (1.0 + 0.30 * fine);
    const float bed = p.y * 1.7 + 3.0 * oct[2].x + 1.2 * oct[1].x;
    const float strata = sin(bed) * saturate(1.5 - 1.2 * footprint);
    const float3 rock = lerp(float3(0.225, 0.205, 0.185), float3(0.335, 0.310, 0.275), saturate(0.5 + 0.5 * broad + 0.22 * strata)) * (1.0 + 0.26 * fine + 0.07 * oct[2].x);
    const float3 dirt = lerp(float3(0.175, 0.118, 0.070), float3(0.270, 0.205, 0.135), saturate(0.5 + 0.7 * broad)) * (1.0 + 0.24 * fine);
    const float3 snow = float3(0.83, 0.87, 0.92) * (1.0 + 0.04 * oct[1].x);

    GroundMaterial g;
    g.albedo    = max(grass * w.x + rock * w.y + dirt * w.z + snow * w.w, 0.01);
    g.roughness = dot(w, float4(0.94, 0.80, 0.92, 0.55));
    // Relief of the three finest octaves (metres), as a slope added to the surface.
    const float2 slope = oct[0].yz * dot(w, float4(0.012, 0.014, 0.011, 0.002)) + oct[1].yz * dot(w, float4(0.04, 0.13, 0.05, 0.03)) +
                         oct[2].yz * dot(w, float4(0.08, 0.26, 0.12, 0.16));
    g.normal = normalize(n - float3(slope.x, 0.0, slope.y) + n * dot(n, float3(slope.x, 0.0, slope.y)));
    return g;
}

// ---- T26.10 below the land --------------------------------------------------------------------------------
// Height above the corner on the triangles of one level; open: 0 on the ground .. 1 in a hole.
float TerrainLevelHeight(TerrainView t, uint level, float2 local, out bool found, out float open)
{
    open = 0.0;
    const float size = TerrainSpacing(level) * float(kTerrainQuads);
    const int count = int(1u << (t.levels - 1u - level));
    const int2 tile = clamp(int2(floor(local / size)), 0, count - 1);
    const uint slot = TerrainPage(t, level, tile);
    found = slot != kInvalidIndex;
    if (!found) return 0.0;
    Texture2DArray<float> heights = ResourceDescriptorHeap[t.heightSrv];
    const float2 q = clamp((local / size - float2(tile)) * float(kTerrainQuads), 0.0, float(kTerrainQuads));
    const int2 i = min(int2(floor(q)), kTerrainQuads - 1);
    const float2 f = q - float2(i);
    const float ra = heights.Load(int4(i + 1, slot, 0)), rd = heights.Load(int4(i + 2, slot, 0));
    const bool upper = f.y > f.x;
    const float rb = heights.Load(int4(i + (upper ? int2(1, 2) : int2(2, 1)), slot, 0));
    const float3 w = upper ? float3(1.0 - f.y, f.y - f.x, f.x) : float3(1.0 - f.x, f.x - f.y, f.y);  // of a, b, d
    open = dot(w, float3(TerrainHoleBand(ra) != 0u, TerrainHoleBand(rb) != 0u, TerrainHoleBand(rd) != 0u));
    const float a = TerrainHeightOf(ra), b = TerrainHeightOf(rb), d = TerrainHeightOf(rd);
    return upper ? a + (d - b) * f.x + (b - a) * f.y : a + (b - a) * f.x + (d - b) * f.y;
}

// 0 above the ground, in a hole and where the land has none; 1 in a cave. What the sky and probes far apart say is wrong there.
float TerrainUnderLand(float3 p)
{
    if (g_View.terrainSrv.x == kInvalidIndex) return 0.0;
    StructuredBuffer<TerrainView> views = ResourceDescriptorHeap[g_View.terrainSrv.x];
    if (views[0].holes == 0u) return 0.0;
    const TerrainView t = views[0];
    const float2 local = p.xz - t.corner.xz;
    if (any(local < 0.0) || any(local > float(1u << (t.levels - 1u)) * float(kTerrainQuads) * 0.5)) return 0.0;
    bool found = false;
    float open = 0.0, h = 0.0;
    [loop] for (uint level = 0u; level < t.levels && !found; ++level) h = TerrainLevelHeight(t, level, local, found, open);
    const float depth = h + t.corner.y - p.y;  // light comes in through a hole, less and less of it further down
    return found ? smoothstep(0.5, 1.5, depth) * (1.0 - smoothstep(0.0, 1.0, open) * saturate(1.0 - (depth - 1.0) / 5.0)) : 0.0;
}

#endif
