// Multi-view GPU culling: one dispatch culls every instance against the camera and all
// shadow cascades (SV_GroupID.y = view), writing per-view ExecuteIndirect command lists.
#include "Occlusion.hlsli"
#include "Impostor.hlsli"
#include "TextureStreaming.hlsli"

struct CullConstants
{
    float4 planes[kMaxViews * 6];
    uint viewCount;
    uint instanceCount;
    uint maxPerView;
    uint pad0;
    uint4 viewFlags[2];  // per view: 1 = shadow casters only
};
ConstantBuffer<CullConstants> g_Cull : register(b1);

// push: [1] commands UAV, [2] counts UAV (one uint per view + slot 5 for phase 2),
//       [3] mesh-shader commands UAV (kInvalidIndex = indexed draws); when set, every view
//           gets DispatchMesh commands (camera + shadow cascades)
//       [4] phase: 0 = frustum only, 1 = camera keeps instances visible last frame,
//           2 = camera Hi-Z test of every frustum-visible instance (writes region/slot 5)
//       [5] instance visibility bits UAV  [6] Hi-Z SRV  [7] Hi-Z mip count
static const uint kPhase2Slot = 5;
static const uint kFadeSlot   = 6;  // T10.6: camera list of the instances that cross-fade into their impostor
static const uint kFwdBinSlot = 8;  // T8.6: 9 forward-binning count slots 8..16 (second and third ClearCounts group)
static const uint kDynCascadeSlot       = 17u; // T17.3: 4 split-rebuild dynamic cascade count slots 17..20
static const uint kDynCascadeMeshRegion = 7u;  // T17.3: MeshletDispatches regions 7..10
static const uint kDynCascadeDrawRegion = 14u; // T17.3: DrawCommands regions 14..17

// viewFlags bits (bit0 = shadow casters only; bits 1..5 = T17.3 cascade caching & sub-texel culling)
static const uint kCullShadowOnly  = 1u;
static const uint kCullSkip        = 2u;
static const uint kCullSubTexel    = 4u;
static const uint kCullStaticOnly  = 8u;
static const uint kCullDynamicOnly = 16u;
static const uint kCullSplit       = 32u;
static const uint kCullStays       = 64u;  // T26.1: no plants (4), nobody who moves (512, 4096)

bool IsDynamicShadowCaster(Instance inst)
{
    return (inst.flags & 4096u) != 0u || SkinVertexDelta(inst) != 0 || ((inst.flags & 4u) != 0u && inst.normal[2].w != 0.0);
}

[numthreads(8, 1, 1)]  // kMaxViews + phase-2 slot (+ spare)
void ClearCountsCS(uint id : SV_DispatchThreadID)
{
    RWByteAddressBuffer counts = ResourceDescriptorHeap[PushU(2)];
    counts.Store(id * 4, 0u);
}

uint ViewFlags(uint v) { return g_Cull.viewFlags[v >> 2][v & 3]; }

[numthreads(64, 1, 1)]
void CullCS(uint3 tid : SV_DispatchThreadID, uint3 gid : SV_GroupID)
{
    const uint view = gid.y;
    const uint id = tid.x;
    if (view >= g_Cull.viewCount) return;
    const uint vf = ViewFlags(view);
    if ((vf & kCullSkip) != 0u) return;

    StructuredBuffer<Instance> instances = ResourceDescriptorHeap[g_View.instanceSrv];
    StructuredBuffer<MeshInfo> meshes    = ResourceDescriptorHeap[g_View.meshSrv];

    bool visible = id < g_Cull.instanceCount;
    Instance inst = (Instance)0;
    MeshInfo mesh = (MeshInfo)0;
    bool dynCaster = false;
    if (visible)
    {
        inst = instances[id];
        mesh = meshes[inst.mesh];
        if ((vf & kCullShadowOnly) != 0u && (inst.flags & 1u) == 0u) visible = false;
        if ((vf & kCullStays) != 0u && (inst.flags & (4u | 512u | 4096u)) != 0u) visible = false;
        if ((vf & kCullShadowOnly) == 0u && (inst.flags & 256u) != 0u) visible = false;  // translucent: forward translucent pass (T8.3)
        if (visible && (vf & (kCullStaticOnly | kCullDynamicOnly | kCullSplit)) != 0u)
        {
            dynCaster = IsDynamicShadowCaster(inst);
            if ((vf & kCullStaticOnly) != 0u && dynCaster) visible = false;
            if ((vf & kCullDynamicOnly) != 0u && !dynCaster) visible = false;
        }
        const float r = visible ? InstanceCullRadius(inst) : 0.0;
        if (visible && (vf & kCullSubTexel) != 0u && view > 0u && 2.0 * r < g_View.cascadeTexelWorld[view - 1u])
            visible = false;
        if (visible)
        {
            [unroll]
            for (uint p = 0; p < 6; ++p)
            {
                const float4 pl = g_Cull.planes[view * 6 + p];
                if (dot(pl.xyz, inst.sphere.xyz) + pl.w < -r) visible = false;
            }
        }
    }

    // T17.3: split-rebuild cascade emits static casters into slot `view` and dynamic casters into `kDynCascadeSlot + cascade`.
    if (view > 0u && (vf & kCullSplit) != 0u)
    {
        const bool isStatic = visible && !dynCaster;
        const bool isDyn    = visible && dynCaster;
        const uint laneS    = WavePrefixCountBits(isStatic);
        const uint totalS   = WaveActiveCountBits(isStatic);
        uint baseS = 0;
        if (WaveIsFirstLane() && totalS > 0)
        {
            RWByteAddressBuffer counts = ResourceDescriptorHeap[PushU(2)];
            counts.InterlockedAdd(view * 4, totalS, baseS);
        }
        baseS = WaveReadLaneFirst(baseS);

        const uint laneD  = WavePrefixCountBits(isDyn);
        const uint totalD = WaveActiveCountBits(isDyn);
        uint baseD = 0;
        const uint dynSlot = kDynCascadeSlot + (view - 1u);
        if (WaveIsFirstLane() && totalD > 0)
        {
            RWByteAddressBuffer counts = ResourceDescriptorHeap[PushU(2)];
            counts.InterlockedAdd(dynSlot * 4, totalD, baseD);
        }
        baseD = WaveReadLaneFirst(baseD);

        if (visible)
        {
            const uint dst = dynCaster ? (baseD + laneD) : (baseS + laneS);
            if (dst < g_Cull.maxPerView)
            {
                if (PushU(3) != kInvalidIndex)
                {
                    const uint mRegion = dynCaster ? (kDynCascadeMeshRegion + (view - 1u)) : view;
                    RWByteAddressBuffer meshCommands = ResourceDescriptorHeap[PushU(3)];
                    const uint count = InstanceMeshlets(id, mesh, true).count;
                    meshCommands.Store4((mRegion * g_Cull.maxPerView + dst) * 16, uint4(id, (count + 31) / 32, 1, 1));
                }
                else
                {
                    const uint dRegion = dynCaster ? (kDynCascadeDrawRegion + (view - 1u)) : view;
                    RWStructuredBuffer<DrawCommand> commands = ResourceDescriptorHeap[PushU(1)];
                    DrawCommand c;
                    c.drawId        = id;
                    c.indexCount    = mesh.indexCount;
                    c.instanceCount = 1;
                    c.startIndex    = mesh.firstIndex;
                    c.baseVertex    = 0;
                    c.startInstance = 0;
                    commands[dRegion * g_Cull.maxPerView + dst] = c;
                }
            }
        }
        return;
    }

    const uint phase = PushU(4);
    uint drawWord = id;
    if (view == 0 && phase != 0 && id < g_Cull.instanceCount)
    {
        RWByteAddressBuffer bits = ResourceDescriptorHeap[PushU(5)];
        const uint address = (id >> 5) * 4, mask = 1u << (id & 31);
        if (phase == 1)
        {
            visible = visible && (bits.Load(address) & mask) != 0;
        }
        else
        {
            Texture2D<float> hzb = ResourceDescriptorHeap[PushU(6)];
            const bool now = visible && !SphereOccluded(inst.sphere.xyz, InstanceCullRadius(inst), hzb, PushU(7));
            uint old;
            if (now) bits.InterlockedOr(address, mask, old);
            else     bits.InterlockedAnd(address, ~mask, old);
            // phase 1 processed this instance iff its bit was set (and it passed the frustum)
            if ((old & mask) != 0) drawWord |= 0x80000000u;
            visible = now;
        }
    }
    // T10.6: the impostor swap. Past the fade the impostor stands in; within it the mesh goes to its own list,
    // drawn once, after the occlusion test, with the noise that leaves the other pixels to the impostor.
    bool fading = false;
    if (view == 0 && visible && PushU(3) != kInvalidIndex)
    {
        const float fade = InstanceImpostorFade(inst);
        fading = fade > 0.0 && fade < 1.0 && phase != 1;
        const bool close = fade <= 0.0 && NearFoliageInstance(inst);  // T16.2: the same list
        StructuredBuffer<Material> materials = ResourceDescriptorHeap[g_View.materialSrv];
        const bool special = close || (materials[inst.material].flags & kMaterialCutout) != 0u;  // T16.7: cut-out leaves go there too
        fading = fading || (fade < 1.0 && special && phase != 1);
        if (fade >= 1.0 || ((fade > 0.0 || special) && phase == 1)) visible = false;
        if (fading) drawWord = id;
    }
    uint slot = (phase == 2) ? kPhase2Slot : view;
    uint region = view;

    // T8.6 forward binning: the camera list of the indexed (forward) path is split into one
    // region per shading permutation (count slot kFwdBinSlot + perm, command region kMaxViews + perm).
    // push [8] = material -> bin SRV (kInvalidIndex = off), [9..12] = permEnd[0..7] as 2 x 16 bit.
    const bool binned = view == 0 && PushU(8) != kInvalidIndex && PushU(3) == kInvalidIndex;  // group-uniform
    uint lane = 0, base = 0;
    if (binned)
    {
        if (visible)
        {
            StructuredBuffer<uint> binOf = ResourceDescriptorHeap[PushU(8)];
            const uint bin = binOf[inst.material];
            uint perm = 0;
            [unroll]
            for (uint p = 0; p < 8; ++p) perm += bin >= ((PushU(9 + p / 2) >> ((p & 1) * 16)) & 0xFFFFu) ? 1u : 0u;
            slot   = kFwdBinSlot + perm;
            region = kMaxViews + perm;
            RWByteAddressBuffer counts = ResourceDescriptorHeap[PushU(2)];
            counts.InterlockedAdd(slot * 4, 1u, base);  // shortcut: one atomic per visible instance, wave-aggregate per perm if cull shows up
        }
    }
    else
    {
        lane = WavePrefixCountBits(visible && !fading);
        const uint total = WaveActiveCountBits(visible && !fading);
        if (WaveIsFirstLane() && total > 0)
        {
            RWByteAddressBuffer counts = ResourceDescriptorHeap[PushU(2)];
            counts.InterlockedAdd(slot * 4, total, base);
        }
        base = WaveReadLaneFirst(base);
        if (fading)
        {
            slot = kFadeSlot;
            lane = 0;
            RWByteAddressBuffer counts = ResourceDescriptorHeap[PushU(2)];
            counts.InterlockedAdd(slot * 4, 1u, base);
        }
    }

    if (visible && base + lane < g_Cull.maxPerView && PushU(3) != kInvalidIndex)
    {
        // Meshlet path: one amplification group per 32 meshlets of the instance.
        RWByteAddressBuffer meshCommands = ResourceDescriptorHeap[PushU(3)];
        const uint count = InstanceMeshlets(id, mesh, view != 0).count;  // T10.3: the camera or shadow cut for hierarchy meshes
        meshCommands.Store4((slot * g_Cull.maxPerView + base + lane) * 16, uint4(drawWord, (count + 31) / 32, 1, 1));
    }
    else if (visible && base + lane < g_Cull.maxPerView)
    {
        RWStructuredBuffer<DrawCommand> commands = ResourceDescriptorHeap[PushU(1)];
        DrawCommand c;
        c.drawId        = id;
        c.indexCount    = mesh.indexCount;
        c.instanceCount = 1;
        c.startIndex    = mesh.firstIndex;
        c.baseVertex    = 0;
        c.startInstance = 0;
        commands[region * g_Cull.maxPerView + base + lane] = c;
    }
}
