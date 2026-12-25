// =====================================================================================
// Virtual shadow maps — page management and rendering (see VsmCommon.hlsli).
// Per frame:
//   VsmResetCS      (on light change) clear tables, fill the free-page stack
//   VsmMarkCS       every visible pixel requests the pages its shadow lookup will touch
//   VsmFreeCS       release pages that scrolled out of their level or were unused for 4 s
//   VsmInvalidateCS mark cached pages under moved shadow casters dirty
//   VsmAllocCS      allocate requested pages from the free stack, list the dirty ones
//   VsmFinalizeCS   indirect arguments for the page clear
//   VsmCullCS       (dirty page x caster) pairs -> DispatchMesh commands
//   VsmClearMS      clear the dirty physical pages (depth 0 = farthest)
//   VsmAS / VsmMS   per-meshlet page culling, render into the physical pages
//                   (SV_ClipDistance clips each triangle to its 128 x 128 page)
// Only dirty pages are ever rendered: a static scene with a still camera costs ~nothing.
//
// T9.10 static layer: a second pool (same page layout) keeps the depth of the casters that do not move.
// A dirty page is rendered in one of three ways, chosen in VsmAllocCS and stored in the dirty list:
//   direct  its static casters changed (or it is new): clear, draw everything, as without the layer
//   build   only movers touched it and the layer is empty: draw the static casters into the layer, then reuse
//   reuse   copy the layer into the page, draw the movers
// =====================================================================================
// A page is kept for seconds while plants sway on. One that holds a plant as it stood in some frame throws the shadow of that pose on
// the lit side of the plant now. So the pages hold plants at rest, and the surface of a plant asks for the place it has at rest
// (SurfaceInput::toRest).
#define PLANTS_AT_REST
#include "VsmCommon.hlsli"
#include "AreaLights.hlsli"
#include "Impostor.hlsli"
#include "TextureStreaming.hlsli"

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

static const uint kMaxDirtyPages = 512;
static const uint kMaxVsmCommands = 65536;
static const uint kVsmEntryMask   = 0x3FFFFFFFu;  // dirty list: bits 30..31 are the mode
static const uint kVsmModeDirect  = 0u;
static const uint kVsmModeBuild   = 1u;
static const uint kVsmModeReuse   = 2u;
static const uint kInstanceMover  = 4096u;        // Instance.flags bit12: moved in the last frames or sways in the wind, not in the static layer
static const uint kInstanceTravels = 512u;       // bit9: of a plant (bit2): it does not only sway (T16.8)
// counters (raw): [0] dirty pages, [1] render commands, [2] free pages, [3] pages allocated this frame,
//                 [4] commands for the static layer (second half of the command buffers), [5] pages built, [6] pages reused

// push: [1] page table UAV  [2] tags UAV  [3] requests UAV  [4] free stack UAV  [5] free count UAV
//       [6] entry count  [7] pool page count
[numthreads(64, 1, 1)]
void VsmResetCS(uint3 id : SV_DispatchThreadID)
{
    RWByteAddressBuffer table    = ResourceDescriptorHeap[PushU(1)];
    RWByteAddressBuffer tags     = ResourceDescriptorHeap[PushU(2)];
    RWByteAddressBuffer requests = ResourceDescriptorHeap[PushU(3)];
    RWByteAddressBuffer stack    = ResourceDescriptorHeap[PushU(4)];
    if (id.x < PushU(6))
    {
        table.Store(id.x * 4, 0);
        tags.Store(id.x * 4, 0);
        requests.Store(id.x * 4, 0);
    }
    if (id.x < PushU(7)) stack.Store(id.x * 4, id.x);
    if (id.x == 0)
    {
        RWByteAddressBuffer freeCount = ResourceDescriptorHeap[PushU(5)];
        freeCount.Store(0, PushU(7));
    }
}

void VsmRequest(RWByteAddressBuffer requests, uint level, float2 virtualTexel, uint frame)
{
    const int2 page = int2(floor(virtualTexel / float(kVsmPageTexels)));
    requests.Store(VsmEntry(level, page) * 4, frame);
}

// push: [1] depth SRV  [2] requests UAV  [3] frame stamp
[numthreads(8, 8, 1)]
void VsmMarkCS(uint3 id : SV_DispatchThreadID)
{
    if (any(float2(id.xy) >= g_View.viewport)) return;
    Texture2D<float> depthTex = ResourceDescriptorHeap[PushU(1)];
    const float depth = depthTex.Load(int3(id.xy, 0));
    if (depth <= 0.0) return;  // sky

    const float2 uv = (float2(id.xy) + 0.5) * g_View.invViewport;
    const float4 p = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0), g_View.invViewProj);
    const float3 worldPos = p.xyz / p.w;
    RWByteAddressBuffer requests = ResourceDescriptorHeap[PushU(2)];
    const uint frame = PushU(3);
    uint level;
    if (VsmSelectLevel(worldPos, VsmLightPosNew(worldPos), level))
    {
        const float texel = VsmPageWorld(level) / float(kVsmPageTexels);
        const float2 vt = VsmLightPos(worldPos, level).xy / texel;
        // 4-texel margin covers the normal offset (2 texels) and the 3x3 PCF footprint.
        VsmRequest(requests, level, vt + float2(-4, -4), frame);
        VsmRequest(requests, level, vt + float2( 4, -4), frame);
        VsmRequest(requests, level, vt + float2(-4,  4), frame);
        VsmRequest(requests, level, vt + float2( 4,  4), frame);
    }
}

// T20.1: pages for the air that god rays pass through. A few points along one ray per 16x16 pixels, other ones every frame: pages stay for
// kVsmEvictFrames, so all that is needed is there after some frames. push: [1] depth SRV  [2] requests UAV  [3] frame stamp  [4] range (m)
[numthreads(8, 8, 1)]
void VsmMarkAirCS(uint3 id : SV_DispatchThreadID)
{
    const uint h = id.x * 73856093u ^ id.y * 19349663u ^ PushU(3) * 83492791u;
    const uint2 px = id.xy * 16u + uint2((h >> 4) & 15u, (h >> 12) & 15u);
    if (any(float2(id.xy * 16u) >= g_View.viewport)) return;
    Texture2D<float> depthTex = ResourceDescriptorHeap[PushU(1)];
    RWByteAddressBuffer requests = ResourceDescriptorHeap[PushU(2)];
    const uint2 at = min(px, uint2(g_View.viewport) - 1u);
    const float2 uv = (float2(at) + 0.5) * g_View.invViewport;
    const float depth = depthTex.Load(int3(at, 0));
    const float4 p = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, max(depth, 1e-6), 1.0), g_View.invViewProj);
    const float3 d = p.xyz / p.w - g_View.cameraPos.xyz;
    const float len = length(d);
    const float end = depth > 0.0 ? min(len, PushF(4)) : PushF(4);
    const float texel = VsmPageWorld(kVsmAirLevel) / float(kVsmPageTexels);
    for (uint i = 0; i < 8; ++i)
    {
        const float t = end * (float(i) + frac(float((h >> 16) & 255u) / 256.0)) / 8.0;
        VsmRequest(requests, kVsmAirLevel, VsmLightPos(g_View.cameraPos.xyz + d / len * t, kVsmAirLevel).xy / texel, PushU(3) | kVsmAirOnly);  // surfaces overwrite this
    }
}

// T9.1 local lights: one page (+ a 6-texel margin) per shadowed light in range.
// Runs at half resolution (one thread per 2x2 pixels, decision 6): a skipped pixel is <= 2 texels
// from a marked one at the selected mip, so the margin is 6 texels instead of the sun's 4.
// Walks the pixel's light-grid cluster (only lights whose range touches it), not all 64 slots.
// push: [1] depth SRV  [2] requests UAV  [3] frame stamp  [4] cluster grid SRV  [5] cluster list SRV
[numthreads(8, 8, 1)]
void VsmMarkLocalCS(uint3 id : SV_DispatchThreadID)
{
    const uint2 px = id.xy * 2;
    if (any(float2(px) >= g_View.viewport)) return;
    Texture2D<float> depthTex = ResourceDescriptorHeap[PushU(1)];
    const float depth = depthTex.Load(int3(px, 0));
    if (depth <= 0.0) return;  // sky

    const float2 uv = (float2(px) + 0.5) * g_View.invViewport;
    const float4 p = mul(float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0), g_View.invViewProj);
    const float3 worldPos = p.xyz / p.w;
    RWByteAddressBuffer requests = ResourceDescriptorHeap[PushU(2)];
    const uint frame = PushU(3);
    StructuredBuffer<LocalShadowView> views = ResourceDescriptorHeap[g_View.localShadowViewSrv];
    StructuredBuffer<Light> lights = ResourceDescriptorHeap[g_View.lightSrv];
    StructuredBuffer<uint2> grid   = ResourceDescriptorHeap[PushU(4)];
    StructuredBuffer<uint> list    = ResourceDescriptorHeap[PushU(5)];
    const uint2 cell = grid[ClusterIndex(float2(px), mul(float4(worldPos, 1.0), g_View.view).z)];
    for (uint k = 0; k < cell.y; ++k)
    {
        const Light L = lights[list[cell.x + k]];
        const uint s = L.shadowSlot;
        if (s >= kVsmLocalSlots) continue;
        if (AreaLight(L) && L.spotScale > 0.0 && dot(worldPos - L.position, L.direction) <= 0.0) continue;  // behind a one-sided area light
        const LocalShadowView v = views[s];
        if (v.faces == 0) continue;
        const float3 d = worldPos - v.position;
        if (dot(d, d) >= v.range * v.range) continue;
        const uint face = VsmLocalFaceOf(v, worldPos);
        float3 uvd;
        if (!VsmLocalProject(v, face, worldPos, uvd)) continue;
        const uint mip = VsmLocalSelectMip(v, worldPos, VsmLocalViewPos(v, face, worldPos).z);
        const float2 vt = uvd.xy * float((kVsmLocalPages0 * kVsmPageTexels) >> mip);
        const int last = int(VsmLocalPagesPerAxis(mip)) - 1;
        // Corner pages of the margin box; store each distinct page once (usually just one).
        const uint2 lo = uint2(clamp(int2(floor((vt - 6.0) / float(kVsmPageTexels))), 0, last));
        const uint2 hi = uint2(clamp(int2(floor((vt + 6.0) / float(kVsmPageTexels))), 0, last));
        requests.Store(VsmLocalEntry(s, face, mip, lo) * 4, frame);
        if (hi.x != lo.x) requests.Store(VsmLocalEntry(s, face, mip, uint2(hi.x, lo.y)) * 4, frame);
        if (hi.y != lo.y) requests.Store(VsmLocalEntry(s, face, mip, uint2(lo.x, hi.y)) * 4, frame);
        if (hi.x != lo.x && hi.y != lo.y) requests.Store(VsmLocalEntry(s, face, mip, hi) * 4, frame);
    }
}

// push: [1] page table UAV  [2] tags UAV  [3] requests UAV  [4] free stack UAV  [5] free count UAV
//       [6] frame stamp  [7] eviction age (frames)  [8] bit per level: the sun turned there, its pages show the old direction
[numthreads(64, 1, 1)]
void VsmFreeCS(uint3 id : SV_DispatchThreadID)
{
    const uint entry = id.x;
    if (entry >= kVsmTotalEntries || (!VsmIsLocalEntry(entry) && entry >= VsmLevelCount() * kVsmEntriesPerLevel)) return;
    RWByteAddressBuffer table = ResourceDescriptorHeap[PushU(1)];
    const uint e = table.Load(entry * 4);
    if ((e & kVsmValid) == 0) return;

    RWByteAddressBuffer tags     = ResourceDescriptorHeap[PushU(2)];
    RWByteAddressBuffer requests = ResourceDescriptorHeap[PushU(3)];
    uint level;
    const int2 page = VsmEntryPage(entry, level);
    // Local entries never scroll: only the LRU age frees them.
    const bool scrolled = !VsmIsLocalEntry(entry) && tags.Load(entry * 4) != VsmTag(level, page);
    const bool unused = PushU(6) - (requests.Load(entry * 4) & ~kVsmAirOnly) > PushU(7);
    if (!scrolled && !unused)
    {
        if (!VsmIsLocalEntry(entry) && ((PushU(8) >> level) & 1u) != 0u) table.Store(entry * 4, e | kVsmDirty | kVsmStaticDirty);
        return;
    }

    RWByteAddressBuffer stack     = ResourceDescriptorHeap[PushU(4)];
    RWByteAddressBuffer freeCount = ResourceDescriptorHeap[PushU(5)];
    uint slot;
    freeCount.InterlockedAdd(0, 1, slot);
    stack.Store(slot * 4, e & kVsmPageMask);
    table.Store(entry * 4, 0);
}

// push: [1] page table UAV  [2] tags UAV  [3] changed-caster spheres SRV (float4, w < 0: also changes the static layer)  [4] sphere count
//       [5] [6] local slot reset mask (low, high 32 bits)
// One group per (sphere, level): every valid cached page under the sphere becomes dirty.
// Groups with y >= kVsmSunLevels handle local shadow slot y - kVsmSunLevels (C++ adds them only
// when local views exist): every mapped page of that slot whose frustum touches the sphere.
static const uint kVsmSunLevels = kVsmSunEntries / kVsmEntriesPerLevel;

static const float kVsmSoftChange = 65536.0 * 32.0;  // T16.8: added to the radius: see kVsmSoft (WorldRenderer.cpp has the same)
uint VsmChangedBits(float w) { return w > 0.0 ? kVsmDirty : w <= -kVsmSoftChange ? kVsmSoft : kVsmDirty | kVsmStaticDirty; }

// Radius of a changed caster for one clipmap level, < 0: that level does not use it. T11.1: a terrain tile
// casts in the levels up to n; it sends radius + 65536 (n + 1).
float VsmChangedRadius(float w, uint level)
{
    w = abs(w);
    if (w >= kVsmSoftChange) w -= kVsmSoftChange;
    const float n = floor(w / 65536.0);
    return n > 0.0 && float(level) > n - 1.0 ? -1.0 : w - n * 65536.0;
}

// T16.5: w = kVsmPieceMarker stands for a piece of cloth: x = its meshlet's bounds in the vertex pool (SkinBoundsCS), y = its instance.
// One sphere around where it was and where it is.
static const uint kVsmPieceMarker = 0x7F800000u;
float4 VsmChangedSphere(uint index)
{
    StructuredBuffer<uint4> changes = ResourceDescriptorHeap[PushU(3)];
    const uint4 c = changes[index];
    if (c.w != kVsmPieceMarker) return asfloat(c);
    StructuredBuffer<Instance> instances = ResourceDescriptorHeap[g_View.instanceSrv];
    StructuredBuffer<Vertex> vertices    = ResourceDescriptorHeap[g_View.vertexSrv];
    const Instance inst = instances[c.y];
    const Vertex b = vertices[c.x];
    const float4 now = float4(InstancePoint(inst.world, b.position), b.uv.x * MaxScale(inst)), old = float4(InstancePoint(inst.prevWorld, b.normal), b.uv.y * MaxScale(inst));
    const float3 way = old.xyz - now.xyz;
    const float d = length(way);
    if (d + old.w <= now.w) return now;
    if (d + now.w <= old.w) return old;
    const float r = 0.5 * (d + now.w + old.w);
    return float4(now.xyz + way * ((r - now.w) / d), r);
}

[numthreads(64, 1, 1)]
void VsmInvalidateCS(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
    const uint movedCount = PushU(4);
    RWByteAddressBuffer table = ResourceDescriptorHeap[PushU(1)];
    RWByteAddressBuffer tags  = ResourceDescriptorHeap[PushU(2)];
    if (gid.y >= kVsmSunLevels)
    {
        const uint slot = gid.y - kVsmSunLevels;
        if (slot >= kVsmLocalSlots) return;
        const LocalShadowView v = VsmLocalView(slot);
        if (v.faces == 0) return;
        // [5..6] 64-bit mask of slots whose view changed: group x = 0 dirties every mapped page of the slot.
        if (((slot < 32 ? PushU(5) : PushU(6)) >> (slot & 31)) & 1)
        {
            if (gid.x != 0) return;
            const uint first = VsmLocalEntry(slot, 0, 0, uint2(0, 0));
            for (uint i = gi; i < v.faces * kVsmLocalEntriesPerFace; i += 64)
            {
                uint old;
                table.InterlockedOr((first + i) * 4, kVsmDirty | kVsmStaticDirty, old);
                if ((old & kVsmValid) == 0) table.InterlockedAnd((first + i) * 4, ~(kVsmDirty | kVsmStaticDirty), old);  // not resident: undo
            }
            return;
        }
        if (gid.x >= movedCount) return;
        const float4 changed = VsmChangedSphere(gid.x);
        const float4 s = float4(changed.xyz, VsmChangedRadius(changed.w, 0u));
        const uint bits = VsmChangedBits(changed.w);
        if (distance(s.xyz, v.position) - s.w > v.range) return;
        const uint count = v.faces * kVsmLocalEntriesPerFace;
        for (uint i = gi; i < count; i += 64)
        {
            const uint entry = VsmLocalEntry(slot, 0, 0, uint2(0, 0)) + i;
            if ((table.Load(entry * 4) & kVsmValid) == 0) continue;
            uint sl, face, mip; uint2 page;
            VsmLocalDecode(entry, sl, face, mip, page);
            if (!VsmLocalSphereInPage(v, face, mip, page, s.xyz, s.w)) continue;
            uint old;
            table.InterlockedOr(entry * 4, bits, old);
            if ((old & kVsmValid) == 0) table.InterlockedAnd(entry * 4, ~bits, old);  // freed meanwhile: undo
        }
        return;
    }
    if (gid.x >= movedCount || gid.y >= VsmLevelCount()) return;
    const float4 changed = VsmChangedSphere(gid.x);
    const uint level = gid.y;
    const float4 s = float4(changed.xyz, VsmChangedRadius(changed.w, level));
    if (s.w < 0.0) return;
    const uint bits = VsmChangedBits(changed.w);
    const float pw = VsmPageWorld(level);
    const float3 lp = VsmLightPos(s.xyz, level);
    const int2 center = VsmCenterPage(level);
    const int2 lo = max(int2(floor((lp.xy - s.w) / pw)), center - 64);
    const int2 hi = min(int2(floor((lp.xy + s.w) / pw)), center + 63);
    if (any(hi < lo)) return;
    const uint2 size = uint2(hi - lo + 1);
    const uint count = size.x * size.y;  // <= 128 x 128 (clamped to the level window)
    for (uint i = gi; i < count; i += 64)
    {
        const int2 page = lo + int2(i % size.x, i / size.x);
        const uint entry = VsmEntry(level, page);
        if (tags.Load(entry * 4) == VsmTag(level, page))
        {
            uint old;
            table.InterlockedOr(entry * 4, bits, old);
            if ((old & kVsmValid) == 0) table.InterlockedAnd(entry * 4, ~bits, old);  // not resident: undo
        }
    }
}

// push: [1] page table UAV  [2] tags UAV  [3] requests UAV  [4] free stack UAV  [5] free count UAV
//       [6] frame stamp  [7] dirty list UAV  [8] counters UAV  [9] first entry  [10] end entry
//       [11] 0 = flat range [9, 10); m + 1 = only local mip m entries (thread = (slot*face, page in mip))
//       [12] 1 = keep a static layer (0: every page is rendered directly)
// Dispatched sun first, then local mips 3..0, so the sun and then coarse local pages get free pages and
// dirty-list slots first: an over-budget frame shows blurrier local shadows, not missing ones.
[numthreads(64, 1, 1)]
void VsmAllocCS(uint3 id : SV_DispatchThreadID)
{
    uint entry = PushU(9) + id.x;
    if (PushU(11) != 0)
    {
        const uint mip = PushU(11) - 1;
        const uint n = VsmLocalPagesPerAxis(mip) * VsmLocalPagesPerAxis(mip);
        entry = kVsmLocalBase + (id.x / n) * kVsmLocalEntriesPerFace + VsmLocalMipOffset(mip) + id.x % n;
    }
    if (entry >= PushU(10) || (!VsmIsLocalEntry(entry) && entry >= VsmLevelCount() * kVsmEntriesPerLevel)) return;
    RWByteAddressBuffer requests = ResourceDescriptorHeap[PushU(3)];
    const uint request = requests.Load(entry * 4);
    if ((request & ~kVsmAirOnly) != PushU(6)) return;  // not needed this frame

    RWByteAddressBuffer table    = ResourceDescriptorHeap[PushU(1)];
    RWByteAddressBuffer counters = ResourceDescriptorHeap[PushU(8)];
    uint e = table.Load(entry * 4);
    if ((e & kVsmValid) == 0)
    {
        RWByteAddressBuffer stack     = ResourceDescriptorHeap[PushU(4)];
        RWByteAddressBuffer freeCount = ResourceDescriptorHeap[PushU(5)];
        uint old;
        freeCount.InterlockedAdd(0, 0xFFFFFFFFu, old);  // pop
        if (int(old) <= 0)
        {
            freeCount.InterlockedAdd(0, 1u, old);       // pool exhausted: undo, try next frame
            return;
        }
        e = kVsmValid | kVsmDirty | kVsmStaticDirty | stack.Load((old - 1) * 4);
        if (!VsmIsLocalEntry(entry))
        {
            RWByteAddressBuffer tags = ResourceDescriptorHeap[PushU(2)];
            uint level;
            const int2 page = VsmEntryPage(entry, level);
            tags.Store(entry * 4, VsmTag(level, page));
        }
        counters.InterlockedAdd(12, 1u, old);
    }
    // T16.8: a sixteenth of the pages that a new tile touched, every frame.
    if ((e & kVsmSoft) != 0u && ((entry * 0x9E3779B1u) >> 28) == (PushU(6) & 15u)) e = (e & ~kVsmSoft) | kVsmDirty | kVsmStaticDirty;
    // Only air, and only moving casters changed: its turn comes every kVsmAirRefresh frames. SunInAir reads the page as it is until then.
    const bool later = (request & kVsmAirOnly) != 0 && (e & kVsmStaticDirty) == 0 && ((entry ^ (entry >> 5) ^ PushU(6)) & (kVsmAirRefresh - 1u)) != 0;
    if ((e & kVsmDirty) != 0 && !later)
    {
        uint index;
        counters.InterlockedAdd(0, 1u, index);
        if (index < kMaxDirtyPages)
        {
            RWByteAddressBuffer dirty = ResourceDescriptorHeap[PushU(7)];
            uint mode = kVsmModeDirect;
            if (PushU(12) != 0 && (e & kVsmStaticDirty) == 0)
            {
                mode = (e & kVsmStaticStale) != 0 ? kVsmModeBuild : kVsmModeReuse;
                uint count;
                counters.InterlockedAdd(mode == kVsmModeBuild ? 20 : 24, 1u, count);
            }
            dirty.Store(index * 4, entry | (mode << 30));
            e &= ~(kVsmDirty | kVsmStaticDirty | kVsmStaticStale);  // rendered this frame
            if (mode == kVsmModeDirect) e = (e & ~kVsmSoft) | kVsmStaticStale;
        }
    }
    table.Store(entry * 4, e);
}

// push: [1] counters UAV  [2] clear indirect args UAV  [3] free count UAV
[numthreads(1, 1, 1)]
void VsmFinalizeCS()
{
    RWByteAddressBuffer counters  = ResourceDescriptorHeap[PushU(1)];
    RWByteAddressBuffer args      = ResourceDescriptorHeap[PushU(2)];
    RWByteAddressBuffer freeCount = ResourceDescriptorHeap[PushU(3)];
    const uint dirty = min(counters.Load(0), kMaxDirtyPages);
    counters.Store(0, dirty);
    counters.Store(8, freeCount.Load(0));
    args.Store4(0, uint4(0, dirty, 1, 1));  // root constant, DispatchMesh(x, y, z)
}

// push: [1] dirty list SRV  [2] counters UAV  [3] page table SRV  [4] commands UAV  [5] info UAV
//       [6] T16.8: 1 = plants that only sway count as standing still
// One group per dirty page: every shadow caster whose bounds touch the page gets a command.
[numthreads(64, 1, 1)]
void VsmCullCS(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
    RWByteAddressBuffer counters = ResourceDescriptorHeap[PushU(2)];
    if (gid.x >= counters.Load(0)) return;
    ByteAddressBuffer dirty = ResourceDescriptorHeap[PushU(1)];
    const uint item = dirty.Load(gid.x * 4);
    const uint entry = item & kVsmEntryMask, mode = item >> 30;
    const bool isLocal = VsmIsLocalEntry(entry);
    uint level = 0, slot = 0, face = 0, mip = 0;
    uint2 lpage = 0;
    int2 page = 0;
    LocalShadowView lv = (LocalShadowView)0;
    if (isLocal)
    {
        VsmLocalDecode(entry, slot, face, mip, lpage);
        lv = VsmLocalView(slot);
    }
    else page = VsmEntryPage(entry, level);
    const float pw = VsmPageWorld(level);
    const float2 lo = float2(page) * pw, hi = lo + pw;

    StructuredBuffer<Instance> instances = ResourceDescriptorHeap[g_View.instanceSrv];
    StructuredBuffer<MeshInfo> meshes    = ResourceDescriptorHeap[g_View.meshSrv];
    StructuredBuffer<Material> materials = ResourceDescriptorHeap[g_View.materialSrv];
    RWByteAddressBuffer commands = ResourceDescriptorHeap[PushU(4)];
    RWByteAddressBuffer info     = ResourceDescriptorHeap[PushU(5)];
    for (uint i = gi; i < g_Cull.instanceCount; i += 64)
    {
        const Instance inst = instances[i];
        if ((inst.flags & 1) == 0) continue;
        if (!isLocal && (inst.flags & (kInstanceImpostor | 4u)) == (kInstanceImpostor | 4u) && InstanceImpostorFade(inst) >= 1.0) continue;  // T10.6: foliage past the swap casts as an impostor
        const bool still = (inst.flags & kInstanceMover) == 0u || (PushU(6) != 0u && (inst.flags & (4u | kInstanceTravels)) == 4u);
        const bool toLayer = mode == kVsmModeBuild && still;
        if (mode == kVsmModeReuse && still) continue;  // already in the layer
        const float r = InstanceCullRadius(inst);
        if (isLocal)
        {
            if (!VsmLocalSphereInPage(lv, face, mip, lpage, inst.sphere.xyz, r)) continue;
        }
        else
        {
            const float3 lp = VsmLightPos(inst.sphere.xyz, level);
            if (lp.x + r < lo.x || lp.x - r > hi.x || lp.y + r < lo.y || lp.y - r > hi.y) continue;
            if (lp.z + r < g_View.vsmParams.y || lp.z - r > g_View.vsmParams.z) continue;
        }
        // T16.7: cut-out casters have lists of their own, drawn with a pixel shader.
        const bool cut = (materials[inst.material].flags & kMaterialCutout) != 0u;
        uint index;
        counters.InterlockedAdd((cut ? 32 : 4) + (toLayer ? (cut ? 4 : 12) : 0), 1u, index);
        if (index >= kMaxVsmCommands) continue;
        index += ((toLayer ? 1u : 0u) + (cut ? 2u : 0u)) * kMaxVsmCommands;
        commands.Store4(index * 16, uint4(index, (InstanceMeshlets(i, meshes[inst.mesh], true).count + 31) / 32, 1, 1));
        info.Store2(index * 8, uint2(i, entry));
    }
}

// ---- page clear (mesh shader, one group per dirty page) -----------------------------------
struct VsmVertex
{
    float4 position : SV_Position;
};

struct VsmClipVertex
{
    float4 position : SV_Position;
    float4 clip     : SV_ClipDistance0;
};

float4 VsmPoolClip(float2 pixel, float depth)
{
    return float4(pixel.x / kVsmPoolWidth * 2.0 - 1.0, 1.0 - pixel.y / kVsmPoolHeight * 2.0, depth, 1.0);
}

// push: [1] dirty list SRV  [2] page table SRV  [3] mask of the page modes to cover  [4] static layer SRV (VsmCopyPS)
[outputtopology("triangle")]
[numthreads(4, 1, 1)]
void VsmClearMS(uint gtid : SV_GroupThreadID, uint gid : SV_GroupID, out vertices VsmVertex verts[4], out indices uint3 tris[2])
{
    ByteAddressBuffer dirty = ResourceDescriptorHeap[PushU(1)];
    ByteAddressBuffer table = ResourceDescriptorHeap[PushU(2)];
    const uint item = dirty.Load(gid * 4);
    const bool wanted = ((PushU(3) >> (item >> 30)) & 1u) != 0u;
    SetMeshOutputCounts(wanted ? 4 : 0, wanted ? 2 : 0);
    if (!wanted) return;
    const uint2 origin = VsmPhysicalOrigin(table.Load((item & kVsmEntryMask) * 4) & kVsmPageMask);
    const float2 corner = float2(gtid & 1, gtid >> 1) * float(kVsmPageTexels);
    verts[gtid].position = VsmPoolClip(float2(origin) + corner, 0.0);
    if (gtid < 2) tris[gtid] = gtid == 0 ? uint3(0, 1, 2) : uint3(2, 1, 3);
}

// T9.10: starts a page with the depth of its static casters. Both pools are D32, so the copy is exact.
float VsmCopyPS(float4 position : SV_Position) : SV_Depth
{
    Texture2D<float> layer = ResourceDescriptorHeap[PushU(4)];
    return layer.Load(int3(position.xy, 0));
}

// ---- page rendering ----------------------------------------------------------------------
struct VsmPayload
{
    uint instance;
    uint entry;
    uint meshlets[32];
};
groupshared VsmPayload s_Vsm;
groupshared uint s_VsmCount;

// push: [1] info SRV
[numthreads(32, 1, 1)]
void VsmAS(uint gtid : SV_GroupThreadID, uint gid : SV_GroupID)
{
    ByteAddressBuffer info = ResourceDescriptorHeap[PushU(1)];
    const uint2 work = info.Load2(DrawId() * 8);  // (instance, page entry)
    if (gtid == 0) s_VsmCount = 0;
    GroupMemoryBarrierWithGroupSync();

    StructuredBuffer<Instance> instances = ResourceDescriptorHeap[g_View.instanceSrv];
    StructuredBuffer<MeshInfo> meshes    = ResourceDescriptorHeap[g_View.meshSrv];
    StructuredBuffer<Meshlet> meshlets   = ResourceDescriptorHeap[g_View.meshletSrv];
    const Instance inst = instances[work.x];
    const MeshInfo mesh = meshes[inst.mesh];
    const uint local = gid * 32 + gtid;
    const MeshletList list = InstanceMeshlets(work.x, mesh, true);
    bool visible = local < list.count;
    const uint meshletIndex = visible ? ListMeshlet(list, local) : 0u;
    if (visible)
    {
        const Meshlet m = meshlets[meshletIndex];
        const float4 bounds = MeshletBounds(inst, mesh, m, meshletIndex);
        const float3 center = bounds.xyz;
        const float r = bounds.w;
        if (VsmIsLocalEntry(work.y))
        {
            uint slot, face, mip;
            uint2 lpage;
            VsmLocalDecode(work.y, slot, face, mip, lpage);
            visible = VsmLocalSphereInPage(VsmLocalView(slot), face, mip, lpage, center, r);
        }
        else
        {
            uint level;
            const int2 page = VsmEntryPage(work.y, level);
            const float pw = VsmPageWorld(level);
            const float2 lo = float2(page) * pw, hi = lo + pw;
            const float3 lp = VsmLightPos(center, level);
            visible = !(lp.x + r < lo.x || lp.x - r > hi.x || lp.y + r < lo.y || lp.y - r > hi.y);
        }
    }
    if (visible)
    {
        uint slot;
        InterlockedAdd(s_VsmCount, 1, slot);
        s_Vsm.meshlets[slot] = meshletIndex;
    }
    if (gtid == 0)
    {
        s_Vsm.instance = work.x;
        s_Vsm.entry = work.y;
    }
    GroupMemoryBarrierWithGroupSync();
    DispatchMesh(s_VsmCount, 1, 1, s_Vsm);
}

// A world position in the pool, for a page. push: [2] page table SRV
VsmClipVertex VsmPageVertex(uint entry, float3 world)
{
    ByteAddressBuffer table = ResourceDescriptorHeap[PushU(2)];
    VsmClipVertex o;
    if (VsmIsLocalEntry(entry))
    {
        // Local page (perspective): homogeneous pool position with w = face depth z and
        // z_clip = near, so depth = near / z interpolates exactly. Everything is affine in
        // (x, y, z) of face space, so the page-rect clip distances are too.
        uint slot, face, mip;
        uint2 lpage;
        VsmLocalDecode(entry, slot, face, mip, lpage);
        const LocalShadowView lv = VsmLocalView(slot);
        const uint2 origin = VsmPhysicalOrigin(table.Load(entry * 4) & kVsmPageMask);
        const float3 q = VsmLocalViewPos(lv, face, world);
        const float2 uvH = float2(q.x / lv.tanHalfFov * 0.5 + 0.5 * q.z, 0.5 * q.z - q.y / lv.tanHalfFov * 0.5);  // uv * z
        const float2 localH = uvH * float(VsmLocalPagesPerAxis(mip)) - float2(lpage) * q.z;                    // [0,1] * z in the page
        const float2 pixelH = float2(origin) * q.z + localH * float(kVsmPageTexels);
        o.position = float4(pixelH.x / kVsmPoolWidth * 2.0 - q.z, q.z - pixelH.y / kVsmPoolHeight * 2.0, kVsmLocalNear, q.z);
        o.clip = float4(localH.x, q.z - localH.x, localH.y, q.z - localH.y);
    }
    else
    {
        uint level;
        const int2 page = VsmEntryPage(entry, level);
        const float pw = VsmPageWorld(level);
        const uint2 origin = VsmPhysicalOrigin(table.Load(entry * 4) & kVsmPageMask);
        const float3 lp = VsmLightPos(world, level);
        const float2 local = (lp.xy - float2(page) * pw) / pw;  // [0,1] inside the page
        const float2 pixel = float2(origin) + float2(local.x, 1.0 - local.y) * float(kVsmPageTexels);
        o.position = VsmPoolClip(pixel, VsmDepth(lp.z));
        o.clip = float4(local.x, 1.0 - local.x, local.y, 1.0 - local.y);
    }
    return o;
}

// push: [1] info SRV  [2] page table SRV
[outputtopology("triangle")]
[numthreads(128, 1, 1)]
void VsmMS(uint gtid : SV_GroupThreadID, uint gid : SV_GroupID, in payload VsmPayload p,
           out vertices VsmClipVertex verts[64], out indices uint3 tris[124])
{
    StructuredBuffer<Instance> instances = ResourceDescriptorHeap[g_View.instanceSrv];
    StructuredBuffer<Meshlet> meshlets   = ResourceDescriptorHeap[g_View.meshletSrv];

    const Meshlet m = meshlets[p.meshlets[gid]];
    const Instance inst = instances[p.instance];
    const ClusterGeometry geo = OpenCluster(m, inst);
    SetMeshOutputCounts(m.vertexCount, m.triangleCount);

    if (gtid < m.vertexCount) verts[gtid] = VsmPageVertex(p.entry, TransformVertex(inst, ClusterVertex(geo, gtid)));
    if (gtid < m.triangleCount)
    {
        const uint packed = ClusterTriangle(geo, gtid);
        tris[gtid] = uint3(packed & 0xFF, (packed >> 8) & 0xFF, (packed >> 16) & 0xFF);
    }
}

// T16.7: the same for cut-out materials.
struct VsmCutVertex
{
    float4 position : SV_Position;
    float4 clip     : SV_ClipDistance0;
    float2 uv       : TEXCOORD0;
    nointerpolation uint material : MATERIAL;
};

[outputtopology("triangle")]
[numthreads(128, 1, 1)]
void VsmCutMS(uint gtid : SV_GroupThreadID, uint gid : SV_GroupID, in payload VsmPayload p,
              out vertices VsmCutVertex verts[64], out indices uint3 tris[124])
{
    StructuredBuffer<Instance> instances = ResourceDescriptorHeap[g_View.instanceSrv];
    StructuredBuffer<Meshlet> meshlets   = ResourceDescriptorHeap[g_View.meshletSrv];

    const Meshlet m = meshlets[p.meshlets[gid]];
    const Instance inst = instances[p.instance];
    const ClusterGeometry geo = OpenCluster(m, inst);
    SetMeshOutputCounts(m.vertexCount, m.triangleCount);
    if (gtid < m.vertexCount)
    {
        const Vertex v = ClusterVertex(geo, gtid);
        const VsmClipVertex c = VsmPageVertex(p.entry, TransformVertex(inst, v));
        verts[gtid].position = c.position;
        verts[gtid].clip     = c.clip;
        verts[gtid].uv       = v.uv;
        verts[gtid].material = inst.material;
    }
    if (gtid < m.triangleCount)
    {
        const uint packed = ClusterTriangle(geo, gtid);
        tris[gtid] = uint3(packed & 0xFF, (packed >> 8) & 0xFF, (packed >> 16) & 0xFF);
    }
}

void VsmCutPS(VsmCutVertex v)
{
    StructuredBuffer<Material> materials = ResourceDescriptorHeap[g_View.materialSrv];
    if (!CutoutSolid(materials[v.material], v.uv, ddx(v.uv), ddy(v.uv))) discard;
}
