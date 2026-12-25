// =====================================================================================
// T11.4 grass (see Grass.hlsli)
//   GrassMapCS    ground height, normal and density around the camera, one texel per terrain sample
//   GrassBendCS   pushes blades away from moving objects, and lets them rise again
//   GrassWindCS   wind velocity and gusts over 256 m (after Acheron v15's WindField.hlsl)
//   GrassCullCS   blocks of cells -> mesh shader groups: frustum, density, Hi-Z
//   GrassMS / PS  blades into the visibility buffer
// =====================================================================================
#include "Grass.hlsli"
#include "Terrain.hlsli"
#include "Occlusion.hlsli"

struct CullConstants
{
    float4 planes[kMaxViews * 6];
};
ConstantBuffer<CullConstants> g_Cull : register(b1);

// ---- ground map ---------------------------------------------------------------------------
struct GrassBlocker { float2 a, b; float halfA, halfB; float2 pad; };   // roads and clearings, relative to the render origin

// push: [1] grass SRV  [2] height UAV  [3] ground UAV  [4] blockers SRV  [5] blockers
[numthreads(8, 8, 1)]
void GrassMapCS(uint2 id : SV_DispatchThreadID)
{
    const GrassView g = LoadGrass(PushU(1));
    const TerrainView t = LoadTerrain();
    const float2 p = g.mapCorner + float2(id) * kGrassTexel, local = p - t.corner.xz;
    RWTexture2D<float> outHeight  = ResourceDescriptorHeap[PushU(2)];
    RWTexture2D<float4> outGround = ResourceDescriptorHeap[PushU(3)];
    const uint2 at = GrassMapTexel(g, int2(id));

    // The level that is drawn here, sliding onto the next one like the terrain's vertices.
    float h = 0.0;
    uint level = 0u;
    bool found = false;
    float open = 0.0;
    for (uint pass = 0; pass < 2; ++pass)   // the distance needs a height: first a guess from the level it finds
    {
        const float dist = pass == 0u ? 0.0 : length(float3(p.x, h, p.y) - g_View.cameraPos.xyz);
        level = 0u;
        while (level + 1u < t.levels && dist >= t.range[level].x) ++level;
        h = TerrainLevelHeight(t, level, local, found, open);
        while (!found && level + 1u < t.levels) h = TerrainLevelHeight(t, ++level, local, found, open);
        if (pass == 1u && found && level + 1u < t.levels)
        {
            const float k = saturate((dist - t.range[level].y) * t.range[level].z);
            bool above;
            float open2;
            const float up = k > 0.0 ? TerrainLevelHeight(t, level + 1u, local, above, open2) : h;
            if (k > 0.0 && above) h = lerp(h, up, k);
        }
        h += t.corner.y;
    }
    const TerrainSurface s = TerrainSurfaceAt(t, float3(p.x, h, p.y));
    const float2 w = p + g_View.worldTile.xz;
    float density = saturate(s.splat.x * 1.6 - 0.35) * smoothstep(0.70, 0.86, s.normal.y);
    density *= saturate(0.75 + 0.9 * GroundNoise(w, 16.0, float2(1, 1), 71u).x + 0.5 * GroundNoise(w, 4.0, float2(1, 2), 72u).x);
    StructuredBuffer<GrassBlocker> blockers = ResourceDescriptorHeap[PushU(4)];
    for (uint i = 0; i < PushU(5) && density > 0.0; ++i)
    {
        const GrassBlocker b = blockers[i];
        const float2 ab = b.b - b.a, ap = p - b.a;
        const float k = saturate(dot(ap, ab) / max(dot(ab, ab), 1e-6));
        density *= smoothstep(-0.2, 0.7, length(ap - ab * k) - lerp(b.halfA, b.halfB, k));
    }
    if (any(local < 0.0) || any(local > float(1u << (t.levels - 1u)) * float(kTerrainQuads) * 0.5) || !found || open > 0.0) density = 0.0;  // T26.10: none at the edge of a hole
    outHeight[at] = h;
    outGround[at] = float4(s.normal.xz * 0.5 + 0.5, density, saturate(0.5 + 0.6 * GroundNoise(w, 64.0, float2(1, 1), 73u).x + 0.35 * s.splat.z));
}

// ---- objects push the grass -----------------------------------------------------------------
struct GrassPusher { float3 position; float radius; float2 velocity; float2 pad; };

// push: [1] grass SRV  [2] bend UAV  [3] pushers SRV  [4] pushers  [5] share that stays of the last frame  [6, 7] texels the window moved
[numthreads(8, 8, 1)]
void GrassBendCS(uint2 id : SV_DispatchThreadID)
{
    const GrassView g = LoadGrass(PushU(1));
    RWTexture2D<float2> bend = ResourceDescriptorHeap[PushU(2)];
    const uint2 at = (id + g.bendWrap) & (kGrassBendSide - 1u);
    const int2 before = int2(id) + int2(PushU(6), PushU(7));    // where this place was in the last window
    float2 b = all(before >= 0) && all(before < int(kGrassBendSide)) ? bend[at] * PushF(5) : 0.0;
    const float2 p = g.bendCorner + (float2(id) + 0.5) * kGrassBendTexel;
    StructuredBuffer<GrassPusher> pushers = ResourceDescriptorHeap[PushU(3)];
    for (uint i = 0; i < PushU(4); ++i)
    {
        const GrassPusher o = pushers[i];
        const float2 d = p - o.position.xz;
        const float r = o.radius * 1.35, dist = length(d);
        if (dist >= r) continue;
        const float ground = GrassGroundHeight(g, p);
        const float over = saturate(1.0 - (o.position.y - o.radius - ground - g.height * 0.6) / max(g.height, 0.05));   // it flies above the blades
        const float k = smoothstep(1.0, 0.35, dist / r) * over;
        const float2 dir = d / max(dist, 1e-3) + o.velocity / max(length(o.velocity), 1.0) * 0.6;
        const float2 pushed = dir / max(length(dir), 1e-3) * k;
        if (dot(pushed, pushed) > dot(b, b)) b = pushed;
    }
    bend[at] = b;
}

// ---- wind -------------------------------------------------------------------------------------
float WindHash(float2 p)
{
    p = frac(p * float2(0.1271, 0.3117));
    p += dot(p, p + 41.3);
    return frac(p.x * p.y);
}
float WindNoise(float2 p)
{
    const float2 i = floor(p), f = p - i, u = f * f * (3.0 - 2.0 * f);
    return lerp(lerp(WindHash(i), WindHash(i + float2(1, 0)), u.x), lerp(WindHash(i + float2(0, 1)), WindHash(i + 1.0), u.x), u.y);
}

// push: [1] grass SRV  [2] wind UAV  [3..4] direction (unit)  [5] strength
[numthreads(8, 8, 1)]
void GrassWindCS(uint2 id : SV_DispatchThreadID)
{
    const GrassView g = LoadGrass(PushU(1));
    RWTexture2D<float4> wind = ResourceDescriptorHeap[PushU(2)];
    const float2 dir = float2(PushF(3), PushF(4)), p = g.windCorner + (float2(id) + 0.5) * kGrassWindTexel + g_View.worldTile.xz;
    const float t = g.time, strength = PushF(5);
    if (AirShared())  // T26.3: finer than the map of the air, so that small pushes are seen
    {
        const float2 rel = p - g_View.worldTile.xz;
        float2 v = AirWindOf(AirMapAt(rel, false)).xz * (strength > 0.0 ? 1.0 : 0.0);
        if (g_View.airCount.x > 0u)
        {
            const float ground = GrassGroundHeight(g, clamp(rel, g.mapCorner + 1.0, g.mapCorner + 254.0));
            v += AirPushesAt(float3(rel.x, ground + 0.5 * g.height, rel.y)).xz;
        }
        wind[id] = float4(v / 12.0, saturate(AirMapAt(rel, false).z * strength + length(v) / 30.0), 0.0);
        return;
    }
    const float2 moved = p * 0.055 - dir * (t * 0.58);
    const float low = WindNoise(moved * 0.65), high = WindNoise(moved * 1.95 + float2(t * 0.14, -t * 0.11));
    const float gust = saturate(0.12 + low * 0.62 + high * 0.34);
    const float swirl = sin(dot(p, dir) * 0.24 - t * 2.1 + low * 3.2) * 0.30;
    wind[id] = float4((dir * (0.25 + 1.1 * gust) + float2(-dir.y, dir.x) * swirl) * strength, gust, 0.0);
}

// ---- culling ------------------------------------------------------------------------------------
struct GrassBlock { int2 cell; uint level; uint pad; };

// push: [1] args UAV
[numthreads(1, 1, 1)]
void GrassArgsCS() { RWByteAddressBuffer args = ResourceDescriptorHeap[PushU(1)]; args.Store4(0, uint4(0, 0, 1, 1)); }

// One group per block, one lane per mesh shader group (level 4: 1280 at full density; the far ones never get past 128).
// push: [1] grass SRV  [2] blocks SRV  [3] blocks  [4] list UAV  [5] args UAV  [6] list capacity  [7] Hi-Z SRV  [8] Hi-Z mips
[numthreads(128, 1, 1)]
void GrassCullCS(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
    if (gid.x >= PushU(3)) return;
    const GrassView g = LoadGrass(PushU(1));
    StructuredBuffer<GrassBlock> blocks = ResourceDescriptorHeap[PushU(2)];
    const GrassBlock b = blocks[gid.x];
    const uint side = 1u << b.level, cells = side * side;

    // Ground under the block: a few samples, and room for what lies between them.
    const float2 lo = g.mapCorner + float2(b.cell), mid = lo + 0.5 * float(side);
    float yLo = 1e9, yHi = -1e9, most = 0.0;
    Texture2D<float> heights = ResourceDescriptorHeap[g.heightSrv];
    Texture2D<float4> ground = ResourceDescriptorHeap[g.groundSrv];
    [unroll]
    for (uint i = 0; i < 25; ++i)
    {
        const int2 t = int2((float2(b.cell) + float2(i % 5u, i / 5u) * 0.25 * float(side)) / kGrassTexel + 0.5);
        const float y = heights[GrassMapTexel(g, t)];
        yLo = min(yLo, y);
        yHi = max(yHi, y);
        most = max(most, ground[GrassMapTexel(g, t)].z);
    }
    if (most <= 0.0) return;
    const float slack = 0.06 * float(side);
    const float3 center = float3(mid.x, 0.5 * (yLo + yHi) + 0.5 * g.height, mid.y);
    const float3 halfSize = float3(0.5 * float(side) + g.height, 0.5 * (yHi - yLo + g.height) + slack + 0.1, 0.5 * float(side) + g.height);
    const float nearest = length(max(abs(center - g_View.cameraPos.xyz) - halfSize, 0.0));
    if (nearest >= g.reach) return;
    // The first rank in this group against the densest place of the block.
    const uint blades = kGrassBlades[b.level];
    if (float(gi * blades / cells) >= GrassDensityAt(g, nearest) * min(most + 0.15, 1.0) * float(kGrassRanks)) return;
    [unroll]
    for (uint p = 0; p < 6; ++p)
    {
        const float4 pl = g_Cull.planes[p];
        if (dot(pl.xyz, center) + pl.w < -dot(abs(pl.xyz), halfSize)) return;
    }
    if (PushU(7) != kInvalidIndex)
    {
        Texture2D<float> hzb = ResourceDescriptorHeap[PushU(7)];
        if (SphereOccluded(center, length(halfSize), hzb, PushU(8))) return;
    }
    RWByteAddressBuffer args = ResourceDescriptorHeap[PushU(5)];
    uint at;
    args.InterlockedAdd(4, 1u, at);
    if (at >= PushU(6)) { args.InterlockedMin(4, PushU(6)); return; }
    RWStructuredBuffer<GrassItem> list = ResourceDescriptorHeap[PushU(4)];
    GrassItem o;
    o.cell = b.cell;
    o.info = b.level | (gi << 4);
    o.pad  = 0u;
    list[at] = o;
}

// ---- drawing --------------------------------------------------------------------------------------
struct GrassPosition { float4 position : SV_Position; };
struct GrassPrimitive { nointerpolation uint2 id : ID; };

groupshared uint gs_Alive;      // blades of this group so far

// push: [1] grass SRV  [2] list SRV
[outputtopology("triangle")]
[numthreads(80, 1, 1)]
void GrassMS(uint gtid : SV_GroupThreadID, uint gid : SV_GroupID, out vertices GrassPosition verts[240], out indices uint3 tris[160], out primitives GrassPrimitive prims[160])
{
    const GrassView g = LoadGrass(PushU(1));
    StructuredBuffer<GrassItem> list = ResourceDescriptorHeap[PushU(2)];
    const GrassItem item = list[gid];
    const uint level = item.info & 15u, segments = kGrassSegments[level], perBlade = segments * 2u + 1u, triangles = segments * 2u - 1u;
    GrassBlade b = (GrassBlade)0;
    const bool alive = gtid < kGrassBlades[level] && MakeGrassBlade(g, item, gtid, g.time, b);
    const uint index = WavePrefixCountBits(alive), count = WaveActiveCountBits(alive);
    // Waves of 32 lanes on this hardware: gather the counts of all waves through group memory.
    if (gtid == 0u) gs_Alive = 0u;
    GroupMemoryBarrierWithGroupSync();
    uint base = 0u;
    if (WaveIsFirstLane()) InterlockedAdd(gs_Alive, count, base);
    base = WaveReadLaneFirst(base);
    GroupMemoryBarrierWithGroupSync();
    const uint total = gs_Alive;
    SetMeshOutputCounts(total * perBlade, total * triangles);
    if (!alive) return;
    const uint at = base + index;
    float2 uv;
    for (uint v = 0; v < perBlade; ++v) verts[at * perBlade + v].position = mul(float4(GrassVertex(b, v, uv), 1.0), g_View.viewProj);
    for (uint t = 0; t < triangles; ++t)
    {
        tris[at * triangles + t] = GrassTriangle(t) + at * perBlade;
        prims[at * triangles + t].id = uint2(kGrassVis, 0x80000000u | (gid << 12) | (gtid << 4) | t);
    }
}

uint2 GrassPS(GrassPosition v, GrassPrimitive prim) : SV_Target0 { return prim.id; }
