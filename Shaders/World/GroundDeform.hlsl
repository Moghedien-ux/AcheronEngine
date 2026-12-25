// =====================================================================================
// T11.6 deformable snow and mud (see GroundDeform.hlsli)
//   DeformTilesCS  which tiles of 16 x 16 texels have anything to do; clears those that scrolled in
//   DeformCS       one group per such tile: fills up again, presses the stamps in
//   DeformArgsCS   empty indirect arguments
//   DeformListCS   touched tiles near the camera -> mesh shader groups
//   DeformMS / PS  four groups of 8 x 8 texels per tile into the visibility buffer
// =====================================================================================
#include "GroundDeform.hlsli"

struct DeformStamp { float3 a; float radius; float3 b; float rim; };  // a capsule that touches the ground; relative to the render origin

bool StampHits(DeformStamp s, float2 lo)
{
    const float r = s.radius * 1.5 + 0.06;
    return all(min(s.a.xz, s.b.xz) - r <= lo + 0.5) && all(max(s.a.xz, s.b.xz) + r >= lo);
}

// push: [1] mask UAV  [2] list UAV  [3] stamps SRV  [4] stamps  [5] args UAV  [6, 7] tiles the window moved (4096 = start over)
[numthreads(8, 8, 1)]
void DeformTilesCS(uint2 id : SV_DispatchThreadID)
{
    const DeformView v = LoadDeform(LoadTerrain());
    RWTexture2D<uint> mask = ResourceDescriptorHeap[PushU(1)];
    StructuredBuffer<DeformStamp> stamps = ResourceDescriptorHeap[PushU(3)];
    const uint2 name = uint2(v.tile + int2(id)) & (kDeformTiles - 1u);
    const int2 before = int2(id) + int2(PushU(6), PushU(7));
    const bool fresh = any(before < 0) || any(before >= int(kDeformTiles));
    bool work = mask[name] != 0u || (fresh && PushU(6) == 4096u);  // what scrolled in is wiped, its neighbours look at it
    const float2 lo = v.corner + float2(id) * 0.5;
    for (uint i = 0; i < min(PushU(4), 64u) && !work; ++i) work = StampHits(stamps[i], lo);
    if (!work) return;
    RWByteAddressBuffer list = ResourceDescriptorHeap[PushU(2)], args = ResourceDescriptorHeap[PushU(5)];
    uint index;
    args.InterlockedAdd(0, 1u, index);
    list.Store(index * 4u, (fresh ? 0x80000000u : 0u) | (id.y << 7) | id.x);
}

groupshared uint s_Touched;

// push: [1] map UAV  [2] mask UAV  [3] stamps SRV  [4] stamps  [5] refill of this frame  [6] list SRV
[numthreads(16, 16, 1)]
void DeformCS(uint3 group : SV_GroupID, uint3 gtid : SV_GroupThreadID, uint gi : SV_GroupIndex)
{
    ByteAddressBuffer list = ResourceDescriptorHeap[PushU(6)];
    const uint tile = list.Load(group.x * 4u);
    const uint2 gid = uint2(tile & 127u, (tile >> 7) & 127u);
    const TerrainView t = LoadTerrain();
    const DeformView v = LoadDeform(t);
    RWTexture2D<float> map = ResourceDescriptorHeap[PushU(1)];
    RWTexture2D<uint> mask = ResourceDescriptorHeap[PushU(2)];
    StructuredBuffer<DeformStamp> stamps = ResourceDescriptorHeap[PushU(3)];
    const int2 g = v.tile + int2(gid);
    const uint2 name = uint2(g) & (kDeformTiles - 1u), at = name * 16u + gtid.xy;
    const uint old = (tile & 0x80000000u) != 0u ? 0u : mask[name];

    const float2 lo = v.corner + float2(gid) * 0.5;
    uint hits[2] = { 0u, 0u };
    bool hit = false;
    for (uint i = 0; i < min(PushU(4), 64u); ++i)
    {
        if (!StampHits(stamps[i], lo)) continue;
        hits[i >> 5] |= 1u << (i & 31u);
        hit = true;
    }
    if (gi == 0u) s_Touched = 0u;
    GroupMemoryBarrierWithGroupSync();
    float d = old != 0u ? map[at] : 0.0;
    d = d > 0.0 ? max(d - PushF(5), 0.0) : min(d + PushF(5), 0.0);

    const uint slot = hit ? TerrainPage(t, 0u, g >> 8) : kInvalidIndex;
    if (slot != kInvalidIndex)
    {
        float ground, cover;
        DeformGround(t, v, slot, g & (kTerrainQuads - 1), float2(gtid.xy) / 16.0, ground, cover);
        ground += t.corner.y;
        const float2 p = lo + float2(gtid.xy) * kDeformTexel;
        for (uint w = 0; w < 2; ++w)
        {
            uint bits = cover > 0.01 ? hits[w] : 0u;
            while (bits != 0u)
            {
                const uint k = firstbitlow(bits);
                bits &= bits - 1u;
                const DeformStamp s = stamps[w * 32u + k];
                const float2 along = s.b.xz - s.a.xz;
                const float u = saturate(dot(p - s.a.xz, along) / max(dot(along, along), 1e-8)), r = distance(p, s.a.xz + along * u);
                const float y = lerp(s.a.y, s.b.y, u), bottom = y - s.radius;
                const float deepest = saturate((ground + cover - bottom) / cover);  // how far it reaches in at its lowest point
                if (deepest <= 0.0 || r >= s.radius * 1.5 + 0.06) continue;
                const float low = y - sqrt(max(s.radius * s.radius - r * r, 0.0));
                float press = saturate((ground + cover - low) / cover);
                press *= smoothstep(s.radius + 0.07, s.radius * 0.9 - 0.02, r);  // a wall of three texels: a steeper one shows them
                press *= smoothstep(0.25, 0.95, deepest);  // what only skims the surface hardly leaves a mark: steps stay apart
                if (press > 0.004) d = max(d, press);
                else if (d <= 0.0)
                {
                    const float x = (r - s.radius) / (s.radius * 0.5 + 0.06);
                    d = min(d, -s.rim * deepest * 4.0 * x * (1.0 - x));
                }
            }
        }
    }
    if (abs(d) < 0.004) d = 0.0;
    map[at] = d;
    if (d != 0.0) InterlockedOr(s_Touched, 1u);
    GroupMemoryBarrierWithGroupSync();
    if (gi == 0u) mask[name] = s_Touched;
}

// push: [1] args UAV  [2] y
[numthreads(1, 1, 1)]
void DeformArgsCS() { RWByteAddressBuffer args = ResourceDescriptorHeap[PushU(1)]; args.Store4(0, uint4(0, PushU(2), 1, 1)); }

struct CullConstants { float4 planes[kMaxViews * 6]; };
ConstantBuffer<CullConstants> g_Cull : register(b1);

// push: [1] list UAV  [2] args UAV  [3] list capacity
[numthreads(8, 8, 1)]
void DeformListCS(uint2 id : SV_DispatchThreadID)
{
    const TerrainView t = LoadTerrain();
    const DeformView v = LoadDeform(t);
    const int2 g = v.tile + int2(id);
    if (!DeformTouched(v, g)) return;
    const uint slot = TerrainPage(t, 0u, g >> 8);
    if (slot == kInvalidIndex) return;
    StructuredBuffer<TerrainSlot> slots = ResourceDescriptorHeap[t.slotSrv];
    const int2 q = g & (kTerrainQuads - 1);
    if (!DeformFine(t, v, slots[slot], slot, q)) return;
    Texture2DArray<float> heights = ResourceDescriptorHeap[t.heightSrv];
    const float a = heights.Load(int4(q + 1, slot, 0)), b = heights.Load(int4(q + int2(2, 1), slot, 0)), c = heights.Load(int4(q + int2(1, 2), slot, 0)), d = heights.Load(int4(q + 2, slot, 0));
    const float2 y = t.corner.y + float2(min(min(a, b), min(c, d)), max(max(a, b), max(c, d)) + 0.6);
    const float3 center = float3(v.corner + (float2(id) + 0.5) * 0.5, 0.5 * (y.x + y.y)).xzy, e = float3(0.25, 0.5 * (y.y - y.x), 0.25);
    [unroll]
    for (uint p = 0; p < 6; ++p) if (dot(g_Cull.planes[p].xyz, center) + g_Cull.planes[p].w < -dot(abs(g_Cull.planes[p].xyz), e)) return;
    RWByteAddressBuffer args = ResourceDescriptorHeap[PushU(2)];
    uint index;
    args.InterlockedAdd(4, 4u, index);
    if (index + 4u > PushU(3) * 4u) { args.InterlockedMin(4, PushU(3) * 4u); return; }
    RWByteAddressBuffer list = ResourceDescriptorHeap[PushU(1)];
    list.Store(index, (slot << 14) | (id.y << 7) | id.x);
}

struct DeformPosition { float4 position : SV_Position; };
struct DeformPrimitive { nointerpolation uint2 id : ID; };

// push: [1] list SRV
[outputtopology("triangle")]
[numthreads(128, 1, 1)]
void DeformMS(uint gtid : SV_GroupThreadID, uint gid : SV_GroupID, out vertices DeformPosition verts[81], out indices uint3 tris[128], out primitives DeformPrimitive prims[128])
{
    ByteAddressBuffer list = ResourceDescriptorHeap[PushU(1)];
    const uint item = list.Load((gid >> 2) * 4u), slot = item >> 14;
    const TerrainView t = LoadTerrain();
    const DeformView v = LoadDeform(t);
    const int2 g = v.tile + int2(item & 127u, (item >> 7) & 127u), from = int2(gid & 1u, (gid >> 1) & 1u) * 8;
    SetMeshOutputCounts(81, 128);
    if (gtid < 81u) verts[gtid].position = mul(float4(DeformVertex(t, v, slot, g, from + int2(gtid % 9u, gtid / 9u)), 1.0), g_View.viewProj);
    int2 a, b, c;
    TerrainTriangle(gtid, a, b, c);
    tris[gtid] = uint3(a.y * 9 + a.x, b.y * 9 + b.x, c.y * 9 + c.x);
    prims[gtid].id = PackDeformVis(g, (uint((from.y + a.y) * 16 + from.x + a.x) << 1) | (gtid & 1u));
}

uint2 DeformPS(DeformPosition v, DeformPrimitive prim) : SV_Target0 { return prim.id; }
