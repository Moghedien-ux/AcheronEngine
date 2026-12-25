// =====================================================================================
// GPU Skeletal Skinning compute pass — transforms rest-pose vertices + 4-bone weights
// directly into an entity's dynamic slice of the global GeometryPool.Vertices buffer.
// =====================================================================================
#include "FurCoat.hlsli"

struct SkinWeight  // 32 bytes — matches Content/Phase3Assets.h
{
    uint4  joints;
    float4 weights;
};

struct SkinPassCB
{
    uint srcVertexOffset;
    uint dstVertexOffset;
    uint skinOffset;
    uint vertexCount;
    uint skinWeightSrv;
    uint bonePaletteSrv;
    uint vertexUav;
    uint freshFrom;        // from this vertex on the slice holds no pose of last frame
    uint morphSrv;         // T13.6: deltas of the morph targets by vertex; all ones = none
    uint morphWeightSrv;
    uint skinCount;        // T13.7: the vertices the level of detail uses
    uint coatSrv;          // T13.8: FurCoat by vertex; all ones = none
    float coatLift;        // share of its height the skin is lifted by
    uint3 pad;
};
ConstantBuffer<SkinPassCB> g_Skin : register(b1);

[numthreads(64, 1, 1)]
void SkinningCS(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= g_Skin.skinCount) return;

    RWStructuredBuffer<Vertex> vertices   = ResourceDescriptorHeap[g_Skin.vertexUav];
    StructuredBuffer<SkinWeight> weights  = ResourceDescriptorHeap[g_Skin.skinWeightSrv];
    StructuredBuffer<float4x4> bones      = ResourceDescriptorHeap[g_Skin.bonePaletteSrv];

    Vertex src = vertices[g_Skin.srcVertexOffset + id.x];
    [branch] if (g_Skin.morphSrv != 0xFFFFFFFFu)
    {
        // Entries of this vertex: half3 position, half3 normal, target.
        StructuredBuffer<uint> morphs  = ResourceDescriptorHeap[g_Skin.morphSrv];
        StructuredBuffer<float> weight = ResourceDescriptorHeap[g_Skin.morphWeightSrv];
        const uint end = morphs[id.x + 1u];
        float3 move = 0.0, turn = 0.0;
        [loop] for (uint e = morphs[id.x]; e < end; e += 4u)
        {
            const float w = weight[morphs[e + 3u]];
            if (w == 0.0) continue;
            const uint3 h = uint3(morphs[e], morphs[e + 1u], morphs[e + 2u]);
            move += w * float3(f16tof32(h.x), f16tof32(h.x >> 16), f16tof32(h.y));
            turn += w * float3(f16tof32(h.y >> 16), f16tof32(h.z), f16tof32(h.z >> 16));
        }
        src.position += move;
        const float3 n = src.normal + turn;
        src.normal = dot(n, n) > 1e-6 ? normalize(n) : src.normal;
        const float3 t = src.tangent.xyz - src.normal * dot(src.tangent.xyz, src.normal);
        if (dot(t, t) > 1e-6) src.tangent.xyz = normalize(t);
    }
    SkinWeight sw = { uint4(0, 0, 0, 0), float4(1, 0, 0, 0) };
    if (g_Skin.skinOffset != 0xFFFFFFFFu) sw = weights[g_Skin.skinOffset + id.x];  // else cloth without bones (T13.5)

    float4x4 skinMat =
        bones[sw.joints.x] * sw.weights.x +
        bones[sw.joints.y] * sw.weights.y +
        bones[sw.joints.z] * sw.weights.z +
        bones[sw.joints.w] * sw.weights.w;

    Vertex dst;
    dst.position = mul(float4(src.position, 1.0), skinMat).xyz;
    dst.normal   = normalize(mul(float4(src.normal, 0.0), skinMat).xyz);
    dst.tangent  = float4(normalize(mul(float4(src.tangent.xyz, 0.0), skinMat).xyz), src.tangent.w);
    dst.uv       = src.uv;
    [branch] if (g_Skin.coatSrv != 0xFFFFFFFFu)
    {
        StructuredBuffer<uint2> coat = ResourceDescriptorHeap[g_Skin.coatSrv];
        dst.position += dst.normal * (CoatHeight(DecodeCoat(coat[id.x])) * g_Skin.coatLift);
    }

    // Last frame's position for motion vectors: four to a vertex slot behind the vertices (SkinPrevPosition).
    const uint slot = g_Skin.dstVertexOffset + g_Skin.vertexCount + id.x / 4u;
    const float3 before = id.x >= g_Skin.freshFrom ? dst.position : vertices[g_Skin.dstVertexOffset + id.x].position;
    switch (id.x & 3u)
    {
        case 0u: vertices[slot].position = before; break;
        case 1u: vertices[slot].normal = before; break;
        case 2u: vertices[slot].tangent.xyz = before; break;
        default: vertices[slot].tangent.w = before.x; vertices[slot].uv = before.yz; break;
    }
    vertices[g_Skin.dstVertexOffset + id.x] = dst;
}

// Bounding spheres of the meshlets in the pose just written, for culling (MeshletBounds). g_Skin.srcVertexOffset = first
// meshlet, skinOffset = meshlet count, dstVertexOffset = where the spheres go, vertexCount = skinned minus rest vertex index.
[numthreads(32, 1, 1)]
void SkinBoundsCS(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= g_Skin.skinOffset) return;
    RWStructuredBuffer<Vertex> vertices = ResourceDescriptorHeap[g_Skin.vertexUav];
    StructuredBuffer<Meshlet> meshlets = ResourceDescriptorHeap[g_View.meshletSrv];
    StructuredBuffer<uint> list        = ResourceDescriptorHeap[g_View.meshletVertexSrv];
    const Meshlet m = meshlets[g_Skin.srcVertexOffset + id.x];
    float3 lo = 1e9, hi = -1e9;
    uint i;
    for (i = 0; i < m.vertexCount; ++i)
    {
        const float3 p = vertices[uint(int(list[m.vertexOffset + i]) + asint(g_Skin.vertexCount))].position;
        lo = min(lo, p);
        hi = max(hi, p);
    }
    const float3 centre = 0.5 * (lo + hi);
    float r2 = 0.0;
    for (i = 0; i < m.vertexCount; ++i)
    {
        const float3 d = vertices[uint(int(list[m.vertexOffset + i]) + asint(g_Skin.vertexCount))].position - centre;
        r2 = max(r2, dot(d, d));
    }
    const Vertex before = vertices[g_Skin.dstVertexOffset + id.x];
    Vertex b = (Vertex)0;
    b.position = centre;
    b.normal   = before.position;  // T16.5: last frame's sphere, for the shadow pages the piece left (VsmChangedSphere)
    b.uv       = float2(sqrt(r2) * 1.0001 + 1e-5, before.uv.x);
    vertices[g_Skin.dstVertexOffset + id.x] = b;
}
