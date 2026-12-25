// =====================================================================================
// GPU-driven instance culling: frustum + previous-frame Hi-Z occlusion.
// One thread per instance; survivors append a D3D12 DrawIndexed command (with draw id)
// that ExecuteIndirect consumes directly — the CPU never touches per-object data.
// =====================================================================================
#include "GfxBindless.hlsli"
#include "GpuDrivenShared.hlsli"

ConstantBuffer<SceneView> g_View : register(b2);

// push: [1] draw command UAV (RWStructuredBuffer<GpuDrawCommand>), [2] draw count UAV (raw)

[numthreads(1, 1, 1)]
void ClearCountCS()
{
    RWByteAddressBuffer drawCount = ResourceDescriptorHeap[PushU(2)];
    drawCount.Store(0, 0u);
}

bool FrustumVisible(float3 center, float radius)
{
    [unroll]
    for (uint i = 0; i < 6; ++i)
    {
        const float4 p = g_View.frustumPlanes[i];
        if (dot(p.xyz, center) + p.w < -radius) return false;
    }
    return true;
}

// Reversed-Z: larger depth = closer. The Hi-Z pyramid stores the *farthest* (minimum)
// depth of each region, so an object is hidden if even its closest point lies behind it.
bool OcclusionVisible(float3 center, float radius)
{
    if (g_View.occlusionCulling == 0 || g_View.hizMipCount == 0) return true;

    float2 uvMin = float2(1.0, 1.0);
    float2 uvMax = float2(0.0, 0.0);
    float closestDepth = 0.0;

    [unroll]
    for (uint i = 0; i < 8; ++i)
    {
        const float3 corner = center + radius * float3((i & 1) != 0 ? 1.0 : -1.0, (i & 2) != 0 ? 1.0 : -1.0, (i & 4) != 0 ? 1.0 : -1.0);
        const float4 clip = mul(float4(corner, 1.0), g_View.prevViewProj);
        if (clip.w <= 1e-3) return true;  // box crosses the camera plane: can't reason, keep it
        const float3 ndc = clip.xyz / clip.w;
        const float2 uv = ndc.xy * float2(0.5, -0.5) + 0.5;
        uvMin = min(uvMin, uv);
        uvMax = max(uvMax, uv);
        closestDepth = max(closestDepth, ndc.z);
    }

    if (closestDepth >= 1.0) return true;                               // touches the near plane
    if (any(uvMax < 0.0) || any(uvMin > 1.0)) return true;              // off-screen last frame: no data
    uvMin = saturate(uvMin);
    uvMax = saturate(uvMax);

    // Pick the mip where the footprint is at most one texel wide -> at most 2x2 texels.
    const float2 sizeTexels = (uvMax - uvMin) * g_View.hizSize;
    const float mipF = ceil(log2(max(max(sizeTexels.x, sizeTexels.y), 1.0)));
    const uint mip = (uint)clamp(mipF, 0.0, (float)(g_View.hizMipCount - 1));

    Texture2D<float> hiz = ResourceDescriptorHeap[g_View.hizSrv];
    const uint2 mipSize = max(uint2(g_View.hizSize) >> mip, uint2(1, 1));
    const uint2 p0 = min(uint2(uvMin * float2(mipSize)), mipSize - 1);
    const uint2 p1 = min(uint2(uvMax * float2(mipSize)), mipSize - 1);

    const float d0 = hiz.Load(int3(p0.x, p0.y, mip));
    const float d1 = hiz.Load(int3(p1.x, p0.y, mip));
    const float d2 = hiz.Load(int3(p0.x, p1.y, mip));
    const float d3 = hiz.Load(int3(p1.x, p1.y, mip));
    const float farthestOccluder = min(min(d0, d1), min(d2, d3));

    return closestDepth >= farthestOccluder;
}

[numthreads(64, 1, 1)]
void CullCS(uint id : SV_DispatchThreadID)
{
    StructuredBuffer<GpuInstance> instances = ResourceDescriptorHeap[g_View.instanceBufferSrv];
    StructuredBuffer<GpuMesh> meshes        = ResourceDescriptorHeap[g_View.meshBufferSrv];

    bool visible = id < g_View.instanceCount;
    GpuInstance inst = (GpuInstance)0;
    GpuMesh mesh = (GpuMesh)0;
    if (visible)
    {
        inst = instances[id];
        mesh = meshes[inst.meshIndex];
        const float4 local = float4(mesh.boundingSphere.xyz, 1.0);
        const float3 center = float3(dot(inst.worldRow0, local), dot(inst.worldRow1, local), dot(inst.worldRow2, local));
        const float radius = mesh.boundingSphere.w * inst.maxScale;
        visible = FrustumVisible(center, radius) && OcclusionVisible(center, radius);
    }

    // Wave-level compaction: one atomic per wave instead of one per visible instance.
    const uint laneSlot  = WavePrefixCountBits(visible);
    const uint waveCount = WaveActiveCountBits(visible);
    uint waveBase = 0;
    if (WaveIsFirstLane() && waveCount > 0)
    {
        RWByteAddressBuffer drawCount = ResourceDescriptorHeap[PushU(2)];
        drawCount.InterlockedAdd(0, waveCount, waveBase);
    }
    waveBase = WaveReadLaneFirst(waveBase);

    if (visible)
    {
        RWStructuredBuffer<GpuDrawCommand> commands = ResourceDescriptorHeap[PushU(1)];
        GpuDrawCommand cmd;
        cmd.drawId                = id;
        cmd.indexCountPerInstance = mesh.indexCount;
        cmd.instanceCount         = 1;
        cmd.startIndexLocation    = mesh.firstIndex;
        cmd.baseVertexLocation    = 0;  // vertices are pulled manually with mesh.baseVertex
        cmd.startInstanceLocation = 0;
        commands[waveBase + laneSlot] = cmd;
    }
}
