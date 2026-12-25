#ifndef ACHERON_WORLD_GROUND_DEFORM_HLSLI
#define ACHERON_WORLD_GROUND_DEFORM_HLSLI
// =====================================================================================
// T11.6 deformable snow and mud on the large terrain.
//
// Snow and mud lie on top of the ground: near the camera the terrain's vertices rise by the
// cover's depth. A map of 2048 x 2048 texels over 64 m around the camera holds how far each
// texel is pressed down: 0 untouched, 1 down to the ground, negative the rim that was pushed
// up. One quad of the terrain (0.5 m) covers 16 x 16 texels. Quads that were touched are drawn
// again with one vertex per texel, the others stay as they are.
// Texels and tiles are named by their place on the terrain, so the map scrolls by wrapping.
// Layout must match Engine/Source/Render/GroundDeform.cpp.
// =====================================================================================
#include "Terrain.hlsli"

static const uint  kDeformSide  = 2048u;
static const uint  kDeformTiles = 128u;
static const float kDeformTexel = 0.5 / 16.0;  // m
static const uint  kDeformVis   = 0x40000000u; // visibility y (x = kTerrainVis): bit30 | triangle << 14 | tile z << 7 | tile x, tile = place on the terrain & 127

DeformView LoadDeform(TerrainView t)
{
    StructuredBuffer<DeformView> v = ResourceDescriptorHeap[t.deformSrv];
    return v[0];
}

// Place on the terrain (quads) of a tile that is named by its last 7 bits.
int2 DeformTile(DeformView v, uint2 name) { return v.tile + int2((name - uint2(v.tile)) & (kDeformTiles - 1u)); }

bool DeformTouched(DeformView v, int2 g)
{
    const int2 w = g - v.tile;
    if (any(w < 1) || any(w >= int(kDeformTiles) - 1)) return false;
    Texture2D<uint> mask = ResourceDescriptorHeap[v.maskSrv];
    // Vertices on its border also look at texels of the tiles around it.
    uint seen = 0u;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x) seen |= mask[uint2(g + int2(x, y)) & 127u];
    return seen != 0u;
}

// Draws this quad of a level 0 tile with fine geometry? q: quad in the terrain tile.
bool DeformFine(TerrainView t, DeformView v, TerrainSlot s, uint slot, int2 q)
{
    if (!DeformTouched(v, s.tile * kTerrainQuads + q)) return false;
    Texture2DArray<float> heights = ResourceDescriptorHeap[t.heightSrv];
    const int2 g = s.tile * kTerrainQuads + q;
    [branch] if ((s.used & 2u) != 0u)  // T26.10: a hole's edge is drawn by the terrain itself
        for (uint c = 0; c < 4; ++c) if (TerrainHoleBand(heights.Load(int4(q + 1 + int2(c & 1u, c >> 1u), slot, 0))) != 0u) return false;
    const float3 p = t.corner + float3(float(g.x) * 0.5, heights.Load(int4(q + 1, slot, 0)), float(g.y) * 0.5);
    return distance(p, g_View.cameraPos.xyz) < v.fineEnd;
}

// Ground and cover (m) inside a quad, on the same two triangles that are drawn. f: 0..1.
void DeformGround(TerrainView t, DeformView v, uint slot, int2 q, float2 f, out float ground, out float cover)
{
    Texture2DArray<float> heights = ResourceDescriptorHeap[t.heightSrv];
    const int2 c[3] = { q, f.y > f.x ? q + int2(0, 1) : q + int2(1, 0), q + 1 };
    const float3 w = f.y > f.x ? float3(1.0 - f.y, f.y - f.x, f.x) : float3(1.0 - f.x, f.x - f.y, f.y);
    ground = cover = 0.0;
    [unroll]
    for (uint i = 0; i < 3; ++i)
    {
        ground += w[i] * TerrainHeightOf(heights.Load(int4(c[i] + 1, slot, 0)));
        cover  += w[i] * TerrainCover(t, v, slot, c[i]);
    }
}

// g: quad on the terrain, slot: its level 0 tile, i: 0..16 inside the quad.
float3 DeformVertex(TerrainView t, DeformView v, uint slot, int2 g, int2 i)
{
    float ground, cover;
    DeformGround(t, v, slot, g & (kTerrainQuads - 1), float2(i) / 16.0, ground, cover);
    Texture2D<float> map = ResourceDescriptorHeap[v.mapSrv];
    // 3 x 3 tent: a steep wall across the grid is a staircase otherwise.
    const float2 at = float2((g * 16 + i) & int(kDeformSide - 1u)) + 0.5;
    float d = 0.0;
    for (int k = 0; k < 4; ++k) d += 0.25 * map.SampleLevel(g_LinearWrap, (at + float2(k & 1 ? 0.5 : -0.5, k & 2 ? 0.5 : -0.5)) / float(kDeformSide), 0);
    float3 p = t.corner + float3((float2(g) + float2(i) / 16.0) * 0.5, 0.0).xzy;
    p.y = t.corner.y + ground;
    const float keep = saturate((v.fineEnd - 1.5 - distance(p, g_View.cameraPos.xyz)) / 5.0);  // flat before the coarse quads begin
    p.y += cover * (1.0 - d * keep);
    return p;
}

uint2 PackDeformVis(int2 g, uint tri) { return uint2(kTerrainVis, 0x80000000u | kDeformVis | (tri << 14) | (uint(g.y & 127) << 7) | uint(g.x & 127)); }

void DeformTriangle(uint tri, out int2 a, out int2 b, out int2 c)
{
    const uint quad = tri >> 1;
    a = int2(quad & 15u, quad >> 4);
    b = (tri & 1u) ? a + 1 : a + int2(0, 1);
    c = (tri & 1u) ? a + int2(1, 0) : a + 1;
}

float DeformSample(DeformView v, float2 p)
{
    Texture2D<float> map = ResourceDescriptorHeap[v.mapSrv];
    const float2 texel = (p - v.corner) / kDeformTexel + float2((v.tile & 127) * 16);
    return map.SampleLevel(g_LinearWrap, (texel + 0.5) / float(kDeformSide), 0);
}

// What pressing does to the look of the ground: slopes, packed snow, wet mud, less light at the bottom.
void DeformSurface(TerrainView t, float3 pos, float4 splat, float footprint, inout float3 albedo, inout float roughness, inout float3 n, inout float ao)
{
    const DeformView v = LoadDeform(t);
    const float2 w = (pos.xz - v.corner) / 64.0;
    const float edge = min(min(w.x, w.y), min(1.0 - w.x, 1.0 - w.y));
    if (edge <= 0.0) return;
    Texture2D<uint> mask = ResourceDescriptorHeap[v.maskSrv];
    const int2 g = v.tile + int2(floor((pos.xz - v.corner) * 2.0));
    if (!DeformTouched(v, g)) return;
    const float2 kind = TerrainCoverKind(v, splat);
    const float cover = kind.x + kind.y;
    if (cover < 1e-3) return;
    const float keep = saturate(edge * 12.0), step = max(kDeformTexel, footprint);
    const float d = DeformSample(v, pos.xz);
    const float dx = DeformSample(v, pos.xz + float2(step, 0)) - DeformSample(v, pos.xz - float2(step, 0));
    const float dz = DeformSample(v, pos.xz + float2(0, step)) - DeformSample(v, pos.xz - float2(0, step));
    const float around = 0.25 * (DeformSample(v, pos.xz + float2(0.16, 0.05)) + DeformSample(v, pos.xz + float2(-0.05, 0.16)) +
                                 DeformSample(v, pos.xz - float2(0.16, 0.05)) + DeformSample(v, pos.xz - float2(-0.05, 0.16)));
    const float2 slope = -cover * float2(dx, dz) / (2.0 * step) * keep;  // of the surface: up where less is pressed
    n = normalize(n - float3(slope.x, 0.0, slope.y) + n * dot(n, float3(slope.x, 0.0, slope.y)) * 0.5);
    const float pressed = saturate(d) * keep, mud = kind.y / cover;
    albedo   *= lerp(1.0, lerp(float3(0.86, 0.90, 0.95), 0.55, mud), pressed);
    roughness = lerp(roughness, lerp(max(roughness - 0.1, 0.3), 0.32, mud), pressed);
    ao       *= 1.0 - 0.55 * saturate((d - around) * cover / 0.14) * keep;
}
#endif
