// =====================================================================================
// T11.1 large terrain - culling, the visibility-buffer draw and shadow casters (see Terrain.hlsli).
//   TerrainArgsCS         empty indirect arguments
//   TerrainCullCS         one group per 64 patches of a candidate tile: level selection, frustum, Hi-Z.
//                         Two phases like the meshlets: first what was visible last frame, then what
//                         the depth pyramid of that shows to be visible now
//   TerrainMS / PS        one patch per group, 81 vertices, 128 triangles
//   TerrainShadowTileCS   (page, tile) pairs for the dirty virtual shadow map pages
//   TerrainShadowPatchCS  (page, patch) pairs of those
//   TerrainShadowMS       one patch into one page
//   TerrainCascadeVS      cascaded shadow maps (no mesh shader needed)
// =====================================================================================
#include "GroundDeform.hlsli"
#include "VsmCommon.hlsli"

struct CullConstants
{
    float4 planes[kMaxViews * 6];
    uint viewCount;
    uint instanceCount;
    uint maxPerView;
    uint pad0;
    uint4 viewFlags[2];
};
ConstantBuffer<CullConstants> g_Cull : register(b1);

// push: [1] args UAV  [2] commands  [3] 0: DispatchMesh (16 bytes: id, x, y, z)  1: Draw (20 bytes: id, vertices, instances, 0, 0)  2: Dispatch (16, y, 1)
[numthreads(8, 1, 1)]
void TerrainArgsCS(uint id : SV_DispatchThreadID)
{
    if (id >= PushU(2)) return;
    RWByteAddressBuffer args = ResourceDescriptorHeap[PushU(1)];
    if (PushU(3) == 0u) args.Store4(id * 16, uint4(id, 0, 1, 1));
    else if (PushU(3) == 1u)
    {
        args.Store4(id * 20, uint4(id, 384, 0, 0));
        args.Store(id * 20 + 16, 0);
    }
    else args.Store3(id * 12, uint3(16, 0, 1));
}

bool BoxOccluded(TerrainBox b, Texture2D<float> hzb, uint mipCount)
{
    float2 mn = 1e9, mx = -1e9;
    float nearest = 0.0;
    [unroll]
    for (uint c = 0; c < 8; ++c)
    {
        const float3 p = float3((c & 1) ? b.hi.x : b.lo.x, (c & 2) ? b.hi.y : b.lo.y, (c & 4) ? b.hi.z : b.lo.z);
        const float4 clip = mul(float4(p, 1.0), g_View.viewProjNoJitter);
        if (clip.w <= g_View.cameraForward.w) return false;  // reaches behind the near plane
        const float3 ndc = clip.xyz / clip.w;
        mn = min(mn, ndc.xy);
        mx = max(mx, ndc.xy);
        nearest = max(nearest, ndc.z);
    }
    const float2 size = g_View.viewport;
    float2 pxMin = (float2(mn.x, -mx.y) * 0.5 + 0.5) * size - 1.0;  // 1 px margin for jitter
    float2 pxMax = (float2(mx.x, -mn.y) * 0.5 + 0.5) * size + 1.0;
    pxMin = clamp(pxMin, 0.0, size - 1.0);
    pxMax = clamp(pxMax, 0.0, size - 1.0);
    const float2 extent = max(pxMax - pxMin, 1.0);
    const uint level = min(uint(ceil(log2(max(extent.x, extent.y)))), mipCount - 1);
    uint w, h, levels;
    hzb.GetDimensions(level, w, h, levels);
    const int2 last = int2(w, h) - 1;
    const int2 a = min(int2(pxMin) >> level, last), z = min(int2(pxMax) >> level, last);
    const float far = min(min(hzb.Load(int3(a, level)), hzb.Load(int3(z.x, a.y, level))),
                          min(hzb.Load(int3(a.x, z.y, level)), hzb.Load(int3(z, level))));
    return nearest < far;
}

// push: [1] candidate slots SRV  [2] candidates  [3] list UAV  [4] list offset  [5] list capacity  [6] args UAV  [7] byte offset of the count
//       [8] phase: 0 everything in view, 1 visible last frame, 2 newly visible  [9] visibility bits UAV  [10] Hi-Z SRV  [11] Hi-Z mips
//       [12] first frustum plane
[numthreads(64, 1, 1)]
void TerrainCullCS(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
    if (gid.y >= PushU(2)) return;
    StructuredBuffer<uint> candidates = ResourceDescriptorHeap[PushU(1)];
    const uint slot = candidates[gid.y], patch = gid.x * 64u + gi;
    const TerrainView t = LoadTerrain();
    StructuredBuffer<TerrainSlot> slots = ResourceDescriptorHeap[t.slotSrv];
    const TerrainSlot s = slots[slot];
    const uint2 at = uint2(patch % kTerrainPatches, patch / kTerrainPatches);

    TerrainBox box = TerrainPatchBox(t, s, slot, at);
    if (s.level > 0u && TerrainBoxDistance(box) < t.range[s.level - 1u].x) return;  // its children are drawn
    if (s.level + 1u < t.levels)
    {
        const TerrainBox up = TerrainPatchBox(t, slots[s.parent], s.parent, (uint2(s.tile & 1) * kTerrainPatches + at) >> 1);
        if (TerrainBoxDistance(up) >= t.range[s.level].x) return;  // its parent is drawn
        box.lo.y = min(box.lo.y, up.lo.y);  // vertices slide onto the parent's surface
        box.hi.y = max(box.hi.y, up.hi.y);
    }
    const float3 center = 0.5 * (box.lo + box.hi), halfSize = 0.5 * (box.hi - box.lo);
    [unroll]
    for (uint p = 0; p < 6; ++p)
    {
        const float4 pl = g_Cull.planes[PushU(12) + p];
        if (dot(pl.xyz, center) + pl.w < -dot(abs(pl.xyz), halfSize)) return;
    }

    const uint phase = PushU(8);
    if (phase != 0u)
    {
        RWByteAddressBuffer bits = ResourceDescriptorHeap[PushU(9)];
        const uint word = (slot * 32u + (patch >> 5)) * 4u, bit = 1u << (patch & 31u);
        const bool was = (bits.Load(word) & bit) != 0u;
        if (phase == 1u) { if (!was) return; }
        else
        {
            Texture2D<float> hzb = ResourceDescriptorHeap[PushU(10)];
            const bool hidden = BoxOccluded(box, hzb, PushU(11));
            uint old;
            if (hidden) { if (was) bits.InterlockedAnd(word, ~bit, old); return; }
            if (was) return;
            bits.InterlockedOr(word, bit, old);
        }
    }
    RWByteAddressBuffer args = ResourceDescriptorHeap[PushU(6)];
    uint index;
    args.InterlockedAdd(PushU(7), 1u, index);
    if (index >= PushU(5)) { args.InterlockedMin(PushU(7), PushU(5)); return; }
    RWByteAddressBuffer list = ResourceDescriptorHeap[PushU(3)];
    list.Store((PushU(4) + index) * 4u, (slot << 10) | patch);
}

struct TerrainPosition { float4 position : SV_Position; };
struct TerrainPrimitive { nointerpolation uint2 id : ID; };

// push: [1] list SRV  [2] list offset
[outputtopology("triangle")]
[numthreads(128, 1, 1)]
void TerrainMS(uint gtid : SV_GroupThreadID, uint gid : SV_GroupID, out vertices TerrainPosition verts[81], out indices uint3 tris[128],
               out primitives TerrainPrimitive prims[128])
{
    ByteAddressBuffer list = ResourceDescriptorHeap[PushU(1)];
    const uint item = list.Load((PushU(2) + gid) * 4u), slot = item >> 10, patch = item & 1023u;
    SetMeshOutputCounts(81, 128);
    if (gtid < 81u)
    {
        const TerrainView t = LoadTerrain();
        StructuredBuffer<TerrainSlot> slots = ResourceDescriptorHeap[t.slotSrv];
        const float3 p = TerrainVertex(t, slots[slot], slot, TerrainPatchOrigin(patch) + int2(gtid % 9u, gtid / 9u));
        verts[gtid].position = mul(float4(p, 1.0), g_View.viewProj);
    }
    int2 a, b, c;
    TerrainTriangle(gtid, a, b, c);
    tris[gtid] = uint3(a.y * 9 + a.x, b.y * 9 + b.x, c.y * 9 + c.x);
    prims[gtid].id = PackTerrainVis(slot, patch, gtid);
    {
        // T11.6: DeformMS draws the quads that something stepped on.
        const TerrainView t = LoadTerrain();
        StructuredBuffer<TerrainSlot> slots = ResourceDescriptorHeap[t.slotSrv];
        const TerrainSlot s = slots[slot];
        const int2 at = TerrainPatchOrigin(patch);
        if (t.deformSrv != kInvalidIndex && s.level == 0u && DeformFine(t, LoadDeform(t), s, slot, at + a)) tris[gtid] = 0u;
        [branch] if (TerrainGone(t, s, slot, at + a, at + b, at + c)) tris[gtid] = 0u;
    }
}

uint2 TerrainPS(TerrainPosition v, TerrainPrimitive prim) : SV_Target0 { return prim.id; }

// ---- virtual shadow map casters -----------------------------------------------------------
// Casters use one level per clipmap level, so a cached page never depends on the camera. Where
// that level is not resident, its finest resident ancestor casts.
static const uint kVsmEntryMask = 0x3FFFFFFFu;

uint TerrainCasterLevel(uint entry)
{
    if (VsmIsLocalEntry(entry)) return 0u;
    const uint clip = entry / kVsmEntriesPerLevel;
    return clip > 6u ? clip - 6u : 0u;  // quads of about 8 shadow texels
}

struct ShadowPage
{
    bool local;
    float2 lo, hi;       // sun: page rectangle in light space
    uint level;
    uint slot, face, mip;
    uint2 page;
    LocalShadowView view;
};

ShadowPage OpenShadowPage(uint entry)
{
    ShadowPage p = (ShadowPage)0;
    p.local = VsmIsLocalEntry(entry);
    if (p.local)
    {
        VsmLocalDecode(entry, p.slot, p.face, p.mip, p.page);
        p.view = VsmLocalView(p.slot);
    }
    else
    {
        uint level;
        const int2 page = VsmEntryPage(entry, level);
        const float pw = VsmPageWorld(level);
        p.level = level;
        p.lo = float2(page) * pw;
        p.hi = p.lo + pw;
    }
    return p;
}

bool BoxInShadowPage(ShadowPage p, float3 lo, float3 hi)
{
    const float3 center = 0.5 * (lo + hi), e = 0.5 * (hi - lo);
    if (p.local) return VsmLocalSphereInPage(p.view, p.face, p.mip, p.page, center, length(e));
    const float3 l = VsmLightPos(center, p.level);
    const float3 r = mul(e, abs(VsmLightRotation(p.level)));
    return all(l.xy + r.xy >= p.lo) && all(l.xy - r.xy <= p.hi) && l.z + r.z >= g_View.vsmParams.y && l.z - r.z <= g_View.vsmParams.z;
}

// push: [1] dirty list SRV  [2] VSM counters SRV  [3] pairs UAV  [4] dispatch args UAV  [5] pair capacity
[numthreads(64, 1, 1)]
void TerrainShadowTileCS(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
    ByteAddressBuffer counters = ResourceDescriptorHeap[PushU(2)];
    if (gid.x >= counters.Load(0)) return;
    ByteAddressBuffer dirty = ResourceDescriptorHeap[PushU(1)];
    const uint item = dirty.Load(gid.x * 4u), mode = item >> 30;
    if (mode == 2u) return;  // reuse: the static layer has the terrain
    const uint entry = item & kVsmEntryMask;
    const ShadowPage page = OpenShadowPage(entry);
    const uint want = TerrainCasterLevel(entry);
    const TerrainView t = LoadTerrain();
    StructuredBuffer<TerrainSlot> slots = ResourceDescriptorHeap[t.slotSrv];
    for (uint slot = gi; slot < kTerrainMaxSlots; slot += 64u)
    {
        const TerrainSlot s = slots[slot];
        if (s.used == 0u || s.level < min(want, t.levels - 1u)) continue;
        const float size = TerrainSpacing(s.level) * float(kTerrainQuads);
        uint mask = 0;
        [unroll]
        for (uint q = 0; q < 4; ++q)
        {
            if (s.level > want && ((s.children >> q) & 1u) != 0u) continue;  // the finer tile casts
            const float2 lo = t.corner.xz + (float2(s.tile) + 0.5 * float2(q & 1u, q >> 1u)) * size;
            const float drop = t.shadowDrop * TerrainSpacing(s.level);
            if (BoxInShadowPage(page, float3(lo.x, t.corner.y + s.minY - drop, lo.y), float3(lo.x + 0.5 * size, t.corner.y + s.maxY, lo.y + 0.5 * size))) mask |= 1u << q;
        }
        if (mask == 0u) continue;
        RWByteAddressBuffer args  = ResourceDescriptorHeap[PushU(4)];
        RWByteAddressBuffer pairs = ResourceDescriptorHeap[PushU(3)];
        uint index;
        args.InterlockedAdd(4, 1u, index);
        if (index < PushU(5)) pairs.Store2(index * 8u, uint2(item, slot | (mask << 8)));
        else args.InterlockedMin(4, PushU(5));
    }
}

// push: [1] pairs SRV  [2] list UAV  [3] args UAV (two DispatchMesh commands: pages, static layer)  [4] list capacity of each half
[numthreads(64, 1, 1)]
void TerrainShadowPatchCS(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
    ByteAddressBuffer pairs = ResourceDescriptorHeap[PushU(1)];
    const uint2 pair = pairs.Load2(gid.y * 8u);
    const uint entry = pair.x & kVsmEntryMask, slot = pair.y & 255u, patch = gid.x * 64u + gi;
    const uint2 at = uint2(patch % kTerrainPatches, patch / kTerrainPatches), quadrant = at / (kTerrainPatches / 2u);
    if (((pair.y >> (8u + quadrant.y * 2u + quadrant.x)) & 1u) == 0u) return;
    const TerrainView t = LoadTerrain();
    StructuredBuffer<TerrainSlot> slots = ResourceDescriptorHeap[t.slotSrv];
    TerrainBox box = TerrainPatchBox(t, slots[slot], slot, at);
    box.lo.y -= t.shadowDrop * TerrainSpacing(slots[slot].level);
    if (!BoxInShadowPage(OpenShadowPage(entry), box.lo, box.hi)) return;
    const uint half_ = (pair.x >> 30) == 1u ? 1u : 0u;
    RWByteAddressBuffer args = ResourceDescriptorHeap[PushU(3)];
    RWByteAddressBuffer list = ResourceDescriptorHeap[PushU(2)];
    uint index;
    args.InterlockedAdd(half_ * 16u + 4u, 1u, index);
    if (index < PushU(4)) list.Store2((half_ * PushU(4) + index) * 8u, uint2(entry, (slot << 10) | patch));
    else args.InterlockedMin(half_ * 16u + 4u, PushU(4));
}

struct TerrainShadowVertex
{
    float4 position : SV_Position;
    float4 clip     : SV_ClipDistance0;
};

// push: [1] list SRV  [2] list offset  [3] page table SRV
[outputtopology("triangle")]
[numthreads(128, 1, 1)]
void TerrainShadowMS(uint gtid : SV_GroupThreadID, uint gid : SV_GroupID, out vertices TerrainShadowVertex verts[81], out indices uint3 tris[128])
{
    ByteAddressBuffer list  = ResourceDescriptorHeap[PushU(1)];
    ByteAddressBuffer table = ResourceDescriptorHeap[PushU(3)];
    const uint2 item = list.Load2((PushU(2) + gid) * 8u);
    const uint entry = item.x, slot = item.y >> 10, patch = item.y & 1023u;
    SetMeshOutputCounts(81, 128);
    if (gtid < 81u)
    {
        const TerrainView t = LoadTerrain();
        StructuredBuffer<TerrainSlot> slots = ResourceDescriptorHeap[t.slotSrv];
        const float3 p = TerrainCasterVertex(t, slots[slot], slot, TerrainPatchOrigin(patch) + int2(gtid % 9u, gtid / 9u));
        const uint2 origin = VsmPhysicalOrigin(table.Load(entry * 4u) & kVsmPageMask);
        if (VsmIsLocalEntry(entry))
        {
            // As in VsmMS (Vsm.hlsl): homogeneous pool position, depth = near / z
            uint ls, face, mip;
            uint2 lpage;
            VsmLocalDecode(entry, ls, face, mip, lpage);
            const LocalShadowView lv = VsmLocalView(ls);
            const float3 q = VsmLocalViewPos(lv, face, p);
            const float2 uvH = float2(q.x / lv.tanHalfFov * 0.5 + 0.5 * q.z, 0.5 * q.z - q.y / lv.tanHalfFov * 0.5);
            const float2 localH = uvH * float(VsmLocalPagesPerAxis(mip)) - float2(lpage) * q.z;
            const float2 pixelH = float2(origin) * q.z + localH * float(kVsmPageTexels);
            verts[gtid].position = float4(pixelH.x / kVsmPoolWidth * 2.0 - q.z, q.z - pixelH.y / kVsmPoolHeight * 2.0, kVsmLocalNear, q.z);
            verts[gtid].clip = float4(localH.x, q.z - localH.x, localH.y, q.z - localH.y);
        }
        else
        {
            uint level;
            const int2 page = VsmEntryPage(entry, level);
            const float pw = VsmPageWorld(level);
            const float3 lp = VsmLightPos(p, level);
            const float2 local = (lp.xy - float2(page) * pw) / pw;
            const float2 pixel = float2(origin) + float2(local.x, 1.0 - local.y) * float(kVsmPageTexels);
            verts[gtid].position = float4(pixel.x / kVsmPoolWidth * 2.0 - 1.0, 1.0 - pixel.y / kVsmPoolHeight * 2.0, VsmDepth(lp.z), 1.0);
            verts[gtid].clip = float4(local.x, 1.0 - local.x, local.y, 1.0 - local.y);
        }
    }
    int2 a, b, c;
    TerrainTriangle(gtid, a, b, c);
    tris[gtid] = uint3(a.y * 9 + a.x, b.y * 9 + b.x, c.y * 9 + c.x);
    {
        const TerrainView t = LoadTerrain();
        StructuredBuffer<TerrainSlot> slots = ResourceDescriptorHeap[t.slotSrv];
        const int2 at = TerrainPatchOrigin(patch);
        [branch] if (TerrainGone(t, slots[slot], slot, at + a, at + b, at + c, false)) tris[gtid] = 0u;
    }
}

// ---- cascaded shadow maps -----------------------------------------------------------------
// push: [0] cascade  [1] list SRV  [2] list entries per cascade
float4 TerrainCascadeVS(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID) : SV_Position
{
    ByteAddressBuffer list = ResourceDescriptorHeap[PushU(1)];
    const uint cascade = DrawId();
    const uint item = list.Load((cascade * PushU(2) + instanceId) * 4u), slot = item >> 10;
    int2 c[3];
    TerrainTriangle(vertexId / 3u, c[0], c[1], c[2]);
    const TerrainView t = LoadTerrain();
    StructuredBuffer<TerrainSlot> slots = ResourceDescriptorHeap[t.slotSrv];
    const int2 at = TerrainPatchOrigin(item & 1023u);
    [branch] if (TerrainGone(t, slots[slot], slot, at + c[0], at + c[1], at + c[2])) return float4(2.0, 2.0, 2.0, 1.0);
    const float3 p = TerrainVertex(t, slots[slot], slot, at + c[vertexId % 3u], false);  // no snow: it would shade its own footprints
    return mul(float4(p - float3(0.0, t.shadowDrop * TerrainSpacing(slots[slot].level), 0.0), 1.0), g_View.cascadeViewProj[cascade]);
}
