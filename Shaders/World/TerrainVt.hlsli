#ifndef ACHERON_WORLD_TERRAINVT_HLSLI
#define ACHERON_WORLD_TERRAINVT_HLSLI
// =====================================================================================
// T11.2 runtime virtual texture of the large terrain's ground.
//
// The ground seen from above, cut into pages of 128 x 128 texels (112 plus a border of 8 on every side, with one
// more mip), one page size per level: 0.5 m, 1 m, 2 m ... One array slice per resident page. A page is baked when a
// pixel has asked for it (TerrainVt.hlsl) and holds the finished blend of all layers, roads and decals.
// The page table keeps a window of 64 x 64 pages around the camera for every level, wrapped around; an entry names the
// slice of the page itself or of its nearest resident ancestor, so one read always finds something to sample.
// Layouts must match Engine/Source/Render/TerrainVt.cpp.
// =====================================================================================
#include "WorldShared.hlsli"

static const uint  kVtMaxLevels = 16u;
static const uint  kVtWindow    = 64u;     // pages per side
static const float kVtPageTexels = 128.0, kVtBorder = 8.0, kVtInner = 112.0;
static const float kVtMaxAniso  = 8.0;     // a footprint this long still fits into the border

struct TerrainVtLevel
{
    float2 corner;      // of the window, relative to the render origin
    float  invPage;     // 1 / m
    uint   wrap;        // the window's first page modulo 64: x | z << 8
};

struct TerrainVtView    // WorldView.terrainSrv.y
{
    uint   tableSrv;    // StructuredBuffer<uint>, 4096 entries per level: slice | level << 12 | fade << 16 | valid << 31
    uint   albedoSrv;   // Texture2DArray: sqrt(albedo), occlusion
    uint   surfaceSrv;  // Texture2DArray: normal xz, roughness
    uint   levels;
    float2 lo, hi;      // the terrain, relative to the render origin
    float  invTexel;    // of level 0 (1 / m)
    float  lodBias;
    float2 pad;
    TerrainVtLevel level[kVtMaxLevels];
};

struct TerrainVtSample { float3 albedo; float ao; float3 normal; float roughness; };

bool TerrainVtActive() { return g_View.terrainSrv.y != kInvalidIndex; }

// Fields are read one by one: a copy of the whole view would carry all its levels through every pixel's registers.
StructuredBuffer<TerrainVtView> TerrainVtViews() { StructuredBuffer<TerrainVtView> v = ResourceDescriptorHeap[g_View.terrainSrv.y]; return v; }

// Level whose texels suit the footprint (xz of the position's screen derivatives, m): the short axis, unless the long one
// would need more than 8 samples along it.
float TerrainVtLod(float invTexel, float lodBias, float2 dx, float2 dy)
{
    const float2 sx = dx * invTexel, sy = dy * invTexel;
    const float a = dot(sx, sx), b = dot(sy, sy), c = dot(sx, sy), det = sx.x * sy.y - sx.y * sy.x;
    const float major2 = max(0.5 * (a + b + sqrt((a - b) * (a - b) + 4.0 * c * c)), 1e-12);
    return 0.5 * log2(max(max(major2 / (kVtMaxAniso * kVtMaxAniso), det * det / major2), 1e-12)) + lodBias;
}

// Entry index of the page under p; false outside the level's window.
bool TerrainVtCell(StructuredBuffer<TerrainVtView> views, float2 p, uint level, out uint cell)
{
    const TerrainVtLevel l = views[0].level[level];
    const float2 rel = (p - l.corner) * l.invPage;
    const uint2 c = (uint2(max(rel, 0.0)) + uint2(l.wrap & 255u, l.wrap >> 8)) & (kVtWindow - 1u);
    cell = level * kVtWindow * kVtWindow + c.y * kVtWindow + c.x;
    return all(rel >= 0.0) && all(rel < float(kVtWindow));
}

void TerrainVtFetch(StructuredBuffer<TerrainVtView> views, uint entry, float2 p, float2 dx, float2 dy, out float4 albedo, out float4 surface)
{
    Texture2DArray<float4> a = ResourceDescriptorHeap[views[0].albedoSrv];
    Texture2DArray<float4> s = ResourceDescriptorHeap[views[0].surfaceSrv];
    const TerrainVtLevel l = views[0].level[(entry >> 12) & 15u];
    const float scale = l.invPage * (kVtInner / kVtPageTexels);
    const float3 uv = float3((frac((p - l.corner) * l.invPage) * kVtInner + kVtBorder) / kVtPageTexels, float(entry & 4095u));
    albedo  = a.SampleGrad(g_AnisoClamp, uv, dx * scale, dy * scale);
    surface = s.SampleGrad(g_AnisoClamp, uv, dx * scale, dy * scale);
}

// The ground at p. `ask`: this pixel reports the page it wants.
bool SampleTerrainVt(float3 worldPos, float2 dx, float2 dy, bool ask, out TerrainVtSample o)
{
    StructuredBuffer<TerrainVtView> views = TerrainVtViews();
    const uint levels = views[0].levels;
    const float2 p = clamp(worldPos.xz, views[0].lo, views[0].hi);
    uint level = uint(clamp(TerrainVtLod(views[0].invTexel, views[0].lodBias, dx, dy), 0.0, float(levels - 1u)));
    uint cell;
    [loop] while (!TerrainVtCell(views, p, level, cell) && level + 1u < levels) ++level;
    if (ask && g_View.terrainSrv.z != kInvalidIndex)
    {
        RWStructuredBuffer<uint> wanted = ResourceDescriptorHeap[g_View.terrainSrv.z];
        uint before;
        const uint bit = 1u << (cell & 31u);
        if ((wanted[cell >> 5] & bit) == 0u) InterlockedOr(wanted[cell >> 5], bit, before);
    }
    StructuredBuffer<uint> table = ResourceDescriptorHeap[views[0].tableSrv];
    const uint entry = table[cell];
    o = (TerrainVtSample)0;
    if ((entry >> 31) == 0u) return false;

    float4 albedo, surface;
    TerrainVtFetch(views, entry, p, dx, dy, albedo, surface);
    const float shown = float((entry >> 16) & 255u) * (1.0 / 255.0);
    const uint coarser = ((entry >> 12) & 15u) + 1u;
    [branch]
    if (shown < 1.0 && coarser < levels && TerrainVtCell(views, p, coarser, cell))  // a new page fades in over the one it replaces
    {
        const uint under = table[cell];
        if ((under >> 31) != 0u)
        {
            float4 a2, s2;
            TerrainVtFetch(views, under, p, dx, dy, a2, s2);
            albedo  = lerp(a2, albedo, shown);
            surface = lerp(s2, surface, shown);
        }
    }
    o.albedo = albedo.rgb * albedo.rgb;
    o.ao     = albedo.a;
    const float2 n = surface.xy * 2.0 - 1.0;
    o.normal = normalize(float3(n.x, sqrt(max(1.0 - dot(n, n), 1e-3)), n.y));
    o.roughness = surface.z;
    return true;
}

#endif
