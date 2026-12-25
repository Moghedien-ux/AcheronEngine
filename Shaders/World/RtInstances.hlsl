// T18.4 — GPU-driven DXR TLAS instance descriptor builder & sparse dirty patcher.
// Reads transforms from the already-uploaded GPU scene (StructuredBuffer<Instance>) and
// writes 64-byte D3D12_RAYTRACING_INSTANCE_DESC records directly into persistent VRAM.
//  * RtInstanceDescsCS: full build on layout change (frame 0, compaction, add/remove).
//  * RtPatchDescsCS:    sparse patch of only the K instances whose transform or dynamic
//                       BLAS address changed this frame (avoids reading unchanged instances).
#include "WorldShared.hlsli"

struct RtInstanceBind  // 16 bytes (matches RaytracingWorld::GpuRtBind)
{
    uint instanceIndex;  // index into StructuredBuffer<Instance>; InstanceID = instanceIndex & 0x00FFFFFF
    uint flagsAndMask;   // bits 0..7: InstanceMask, bits 8..15: D3D12_RAYTRACING_INSTANCE_FLAGS, bits 16..31: HitGroup
    uint blasAddrLo;
    uint blasAddrHi;
};

struct RtPatchEntry  // 20 bytes (matches RaytracingWorld::GpuRtPatch)
{
    uint rtIndex;        // destination slot in RWStructuredBuffer<RtInstanceDescGpu>
    uint instanceIndex;  // source index in StructuredBuffer<Instance>
    uint flagsAndMask;
    uint blasAddrLo;
    uint blasAddrHi;
};

struct RtInstanceDescGpu  // 64 bytes (exact D3D12_RAYTRACING_INSTANCE_DESC binary layout)
{
    float4 row0;
    float4 row1;
    float4 row2;
    uint   idAndMask;     // InstanceID : 24 | InstanceMask : 8
    uint   hitAndFlags;   // InstanceContributionToHitGroupIndex : 24 | Flags : 8
    uint   blasAddrLo;
    uint   blasAddrHi;
};

RtInstanceDescGpu PackRtDesc(Instance inst, uint instanceIndex, uint flagsAndMask, uint blasLo, uint blasHi)
{
    RtInstanceDescGpu d;
    d.row0        = inst.world[0];
    d.row1        = inst.world[1];
    d.row2        = inst.world[2];
    d.idAndMask   = (instanceIndex & 0x00FFFFFFu) | ((flagsAndMask & 0xFFu) << 24);
    d.hitAndFlags = ((flagsAndMask >> 16) & 0x00FFFFFFu) | (((flagsAndMask >> 8) & 0xFFu) << 24);
    d.blasAddrLo  = blasLo;
    d.blasAddrHi  = blasHi;
    return d;
}

// Push constants: [1] instanceSrv, [2] bindSrv, [3] outDescsUav, [4] count
[numthreads(64, 1, 1)]
void RtInstanceDescsCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;
    const uint count = PushU(4);
    if (i >= count) return;

    StructuredBuffer<Instance> instances = ResourceDescriptorHeap[PushU(1)];
    StructuredBuffer<RtInstanceBind> binds = ResourceDescriptorHeap[PushU(2)];
    RWStructuredBuffer<RtInstanceDescGpu> outDescs = ResourceDescriptorHeap[PushU(3)];

    const RtInstanceBind b = binds[i];
    outDescs[i] = PackRtDesc(instances[b.instanceIndex], b.instanceIndex, b.flagsAndMask, b.blasAddrLo, b.blasAddrHi);
}

// Push constants: [1] instanceSrv, [2] patchSrv, [3] outDescsUav, [4] patchCount
[numthreads(64, 1, 1)]
void RtPatchDescsCS(uint3 tid : SV_DispatchThreadID)
{
    const uint i = tid.x;
    const uint count = PushU(4);
    if (i >= count) return;

    StructuredBuffer<Instance> instances = ResourceDescriptorHeap[PushU(1)];
    StructuredBuffer<RtPatchEntry> patches = ResourceDescriptorHeap[PushU(2)];
    RWStructuredBuffer<RtInstanceDescGpu> outDescs = ResourceDescriptorHeap[PushU(3)];

    const RtPatchEntry p = patches[i];
    outDescs[p.rtIndex] = PackRtDesc(instances[p.instanceIndex], p.instanceIndex, p.flagsAndMask, p.blasAddrLo, p.blasAddrHi);
}
