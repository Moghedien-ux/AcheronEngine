// =====================================================================================
// T10.3: cluster LOD selection (cluster DAG cut, Karis et al. SIGGRAPH 2021).
// One thread group per instance stays on that instance until its whole hierarchy is
// walked (persistent per instance: no global queue, no spin-wait):
//   1. all 512 threads test the hierarchy groups in parallel: a group whose own error (the
//      error of the clusters made from it) is too coarse for the view is "refined" and goes
//      to a shared list;
//   2. teams of 32 threads take the listed groups, one thread per member cluster: a member
//      whose own error fits the view is part of the cut.
// A cluster's error and sphere are copies of its parent group's, so the two tests of every
// cluster pair agree and the cut is crack-free (Phase10.md). Far instances refine few
// groups, so step 2 is short for them.
//   camera cut: projected error  error / (distance to the LOD sphere - its radius) <= tau
//   shadow cut: world error <= a power of two picked per instance on the CPU (stable while
//               the camera moves, so cached shadow pages stay valid)
// The first pass counts, the second writes (the same set; the order within an instance's
// range comes from atomics and may differ between frames).
// Output per instance (16 B): camera cut (offset, count), shadow cut (offset, count) into
// the cut list (meshlet indices). Header of the cut buffer (16 uints): [0] allocated
// entries, [1] camera clusters, [2] camera triangles, [3] shadow clusters, [4] shadow
// triangles, [5] instances that did not fit.
// T10.5: with streaming, a group whose page is not resident is not refined, and the clusters made from it are then the
// finest there are (they stay in the cut). A resident page has the pages of its parent groups, so the cut has no holes.
// The pass also writes how much each page is wanted (PagePriority) for the streamer.
// =====================================================================================
#include "WorldShared.hlsli"

struct DagGroup
{
    float4 lodSphere;
    float error;
    uint firstMember;
    uint memberCount;
    uint page;  // T10.5: page of the members (bit 31: and the next one), all ones = always resident
};

static const uint kCutHeader = 16;  // uints before the first cut entry
static const uint kThreads   = 512;
static const uint kTeam      = 32;  // threads per listed group: one per member cluster
static const uint kTeams     = kThreads / kTeam;
static const uint kChunk     = 4096;  // groups tested per round (shared list size)

groupshared uint s_List[kChunk];  // refined groups of the round: index in the round | camera << 30 | shadow << 31
groupshared uint s_ListCount;
groupshared uint s_Count[4];      // pass 0: camera clusters, shadow clusters, camera triangles, shadow triangles
groupshared uint s_Cursor[2];     // pass 1: next camera / shadow entry
groupshared uint s_Fits;

// Error per unit of distance (the view threshold is pixels / focal length). `precise` keeps
// the arithmetic identical wherever it is inlined: the cluster and its parent group must
// compute the same value from the same numbers.
float ProjectedError(Instance inst, float scale, float4 sphere, float error)
{
    if (error <= 0.0) return 0.0;  // level 0 (and exact simplifications) fit any threshold, even from inside the sphere
    precise const float4 p = float4(sphere.xyz, 1.0);
    precise const float3 c = float3(dot(inst.world[0], p), dot(inst.world[1], p), dot(inst.world[2], p));
    precise const float3 d = c - g_View.cameraPos.xyz;
    precise const float dist = sqrt(dot(d, d)) - sphere.w * scale;
    return dist > 0.0 ? (error * scale) / dist : 3.0e38;
}

// T10.5: page table lookup of a page code.
bool PageResident(uint code)
{
    if (code == kInvalidIndex || g_View.clusterStream.x == kInvalidIndex) return true;
    StructuredBuffer<uint> pageTable = ResourceDescriptorHeap[g_View.clusterStream.y];
    const uint page = code & 0x7FFFFFFFu;
    return pageTable[page] != kInvalidIndex && ((code >> 31) == 0u || pageTable[page + 1u] != kInvalidIndex);
}

// Importance of a wanted group: 1..1023 = log2 of its projected error over the threshold, in 1/32 octaves (the camera
// cut), + 1024 when its sphere touches the camera frustum; 1 = only the shadow cut wants it.
uint PagePriority(Instance inst, float scale, float4 sphere, float ratio)
{
    const uint q = uint(clamp(log2(max(ratio, 1.0)) * 32.0, 1.0, 1023.0));
    const float4 clip = mul(float4(TransformPoint(inst, sphere.xyz), 1.0), g_View.viewProjNoJitter);
    const float4x4 vp = transpose(g_View.viewProjNoJitter);  // rows = clip x, y, z, w as planes
    const float r = sphere.w * scale;
    const float2 slack = float2(length(vp[3].xyz) + length(vp[0].xyz), length(vp[3].xyz) + length(vp[1].xyz)) * r;
    const bool visible = clip.w > -r * length(vp[3].xyz) && all(abs(clip.xy) < clip.w + slack);
    return visible ? q + 1024u : q;
}

// push: [1] groups SRV  [2] members SRV  [3] clusters SRV  [4] table UAV  [5] cut UAV
//       [6] cut capacity (entries)  [7] camera threshold (asfloat, error per unit of distance)
//       [8] instance count  [9] groups per dispatch row  [10] page feedback UAV (kInvalidIndex = none)
//       [11] camera threshold of plants (T16.8)  [12] T16.8: 1 = no camera cut outside the view (perspective views)
[numthreads(kThreads, 1, 1)]
void ClusterLodSelectCS(uint gi : SV_GroupIndex, uint3 gid : SV_GroupID)
{
    const uint id = gid.y * PushU(9) + gid.x;
    if (id >= PushU(8)) return;
    StructuredBuffer<Instance> instances = ResourceDescriptorHeap[g_View.instanceSrv];
    StructuredBuffer<MeshInfo> meshes    = ResourceDescriptorHeap[g_View.meshSrv];
    const Instance inst = instances[id];
    const MeshInfo mesh = meshes[inst.mesh];
    if (mesh.dag.y == 0u) return;  // group-uniform: no hierarchy, the plain meshlets are drawn

    StructuredBuffer<DagGroup> groups     = ResourceDescriptorHeap[PushU(1)];
    StructuredBuffer<uint> members        = ResourceDescriptorHeap[PushU(2)];
    StructuredBuffer<DagCluster> clusters = ResourceDescriptorHeap[PushU(3)];
    RWByteAddressBuffer table = ResourceDescriptorHeap[PushU(4)];
    RWByteAddressBuffer cut   = ResourceDescriptorHeap[PushU(5)];

    const float scale = MaxScale(inst);
    const float tauCamera = asfloat((inst.flags & 4u) != 0u ? PushU(11) : PushU(7));
    // Shadow threshold: 2^e metres, e = flags bits 16..23 - 128 (WorldRenderer), in mesh units.
    const float tauShadow = exp2(float(int((inst.flags >> 16) & 0xFFu) - 128)) / max(scale, 1e-6);

    // T16.8: nothing outside the view is drawn for the camera: such an instance gets a shadow cut only. Its pages stay wanted (feedback below).
    bool inView = true;
    if (PushU(12) != 0u)
    {
        const float r = InstanceCullRadius(inst) * 1.05 + 0.1;
        const float4 clip = mul(float4(inst.sphere.xyz, 1.0), g_View.viewProjNoJitter);
        const float4x4 vp = transpose(g_View.viewProjNoJitter);
        const float2 slack = float2(length(vp[3].xyz) + length(vp[0].xyz), length(vp[3].xyz) + length(vp[1].xyz)) * r;
        inView = clip.w > -r * length(vp[3].xyz) && all(abs(clip.xy) < clip.w + slack);
    }

    const bool casts = (inst.flags & 1u) != 0u;  // T16.8: no shadow, no shadow cut

    if (gi < 4) s_Count[gi] = 0;
    uint camCount = 0, shadowCount = 0, camTris = 0, shadowTris = 0;
    for (uint pass = 0; pass < 2; ++pass)
    {
        for (uint start = 0; start < mesh.dag.y; start += kChunk)
        {
            const bool listed0 = pass == 1 && mesh.dag.y <= kChunk;  // T16.8: one round holds the whole mesh: its list is still there
            if (gi == 0 && !listed0) s_ListCount = 0;
            GroupMemoryBarrierWithGroupSync();
            const uint end = listed0 ? 0u : min(start + kChunk, mesh.dag.y);
            for (uint g = start + gi; g < end; g += kThreads)
            {
                const DagGroup G = groups[mesh.dag.x + g];
                const float projected = ProjectedError(inst, scale, G.lodSphere, G.error);
                uint refine = (projected > tauCamera ? 1u : 0u) | (casts && G.error > tauShadow ? 2u : 0u);
                if (refine != 0u && G.page != kInvalidIndex)
                {
                    if (pass == 0 && PushU(10) != kInvalidIndex)
                    {
                        RWByteAddressBuffer feedback = ResourceDescriptorHeap[PushU(10)];
                        const uint priority = (refine & 1u) != 0u ? PagePriority(inst, scale, G.lodSphere, min(projected, 1.0e30) / tauCamera) : 1u;
                        uint before;
                        feedback.InterlockedMax((G.page & 0x7FFFFFFFu) * 4u, priority, before);
                        if ((G.page >> 31) != 0u) feedback.InterlockedMax((G.page & 0x7FFFFFFFu) * 4u + 4u, priority, before);
                    }
                    if (!PageResident(G.page)) refine = 0u;
                }
                if (!inView) refine &= 2u;
                if (refine != 0u)
                {
                    uint slot;
                    InterlockedAdd(s_ListCount, 1u, slot);
                    s_List[slot] = (g - start) | (refine << 30);
                }
            }
            GroupMemoryBarrierWithGroupSync();
            const uint listed = s_ListCount;
            for (uint i = gi / kTeam; i < listed; i += kTeams)
            {
                const uint e = s_List[i];
                const DagGroup G = groups[mesh.dag.x + start + (e & 0x3FFFFFFFu)];
                const bool camRefine = (e & (1u << 30)) != 0u, shadowRefine = (e & (1u << 31)) != 0u;
                for (uint k = gi % kTeam; k < G.memberCount; k += kTeam)  // the roots' pseudo-group may hold more than 32
                {
                    const uint local = members[G.firstMember + k];
                    const DagCluster C = clusters[mesh.dag.z + local];
                    const bool finest   = !PageResident(C.generatingPage);  // T10.5: the finer clusters are missing
                    const bool inCam    = camRefine && (finest || ProjectedError(inst, scale, C.lodSphere, C.lodError) <= tauCamera);
                    const bool inShadow = shadowRefine && (finest || C.lodError <= tauShadow);
                    if (pass == 0)
                    {
                        camCount += inCam ? 1u : 0u;
                        shadowCount += inShadow ? 1u : 0u;
                        camTris += inCam ? C.triangleCount : 0u;
                        shadowTris += inShadow ? C.triangleCount : 0u;
                    }
                    else
                    {
                        uint at;
                        if (inCam)
                        {
                            InterlockedAdd(s_Cursor[0], 1u, at);
                            cut.Store(at * 4, mesh.dag.w + local);
                        }
                        if (inShadow)
                        {
                            InterlockedAdd(s_Cursor[1], 1u, at);
                            cut.Store(at * 4, mesh.dag.w + local);
                        }
                    }
                }
            }
            GroupMemoryBarrierWithGroupSync();  // the list is reused by the next round
        }
        if (pass == 1) break;

        // Allocate the instance's range: camera entries first, then shadow entries.
        if (camCount) InterlockedAdd(s_Count[0], camCount);
        if (shadowCount) InterlockedAdd(s_Count[1], shadowCount);
        if (camTris) InterlockedAdd(s_Count[2], camTris);
        if (shadowTris) InterlockedAdd(s_Count[3], shadowTris);
        GroupMemoryBarrierWithGroupSync();
        if (gi == 0)
        {
            const uint totalCam = s_Count[0], totalShadow = s_Count[1];
            uint base;
            cut.InterlockedAdd(0, totalCam + totalShadow, base);
            const bool fits = base + totalCam + totalShadow <= PushU(6);
            s_Fits = fits ? 1u : 0u;
            base += kCutHeader;  // table offsets are uint indices into the whole buffer
            s_Cursor[0] = base;
            s_Cursor[1] = base + totalCam;
            // An instance that does not fit draws nothing this frame (counted in [5]; the CPU grows the list).
            table.Store4(id * 16, fits ? uint4(base, totalCam, base + totalCam, totalShadow) : uint4(0, 0, 0, 0));
            uint ignored;
            if (fits)
            {
                cut.InterlockedAdd(4, totalCam, ignored);
                cut.InterlockedAdd(8, s_Count[2], ignored);
                cut.InterlockedAdd(12, totalShadow, ignored);
                cut.InterlockedAdd(16, s_Count[3], ignored);
            }
            else cut.InterlockedAdd(20, 1u, ignored);
        }
        GroupMemoryBarrierWithGroupSync();
        if (s_Fits == 0u) return;
    }
}
