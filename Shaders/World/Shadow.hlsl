// Depth-only cascade rendering. push: [1] cascade index
#include "WorldShared.hlsli"
#include "TextureStreaming.hlsli"

float4 ShadowVS(uint vertexId : SV_VertexID) : SV_Position
{
    StructuredBuffer<Instance> instances = ResourceDescriptorHeap[g_View.instanceSrv];
    StructuredBuffer<MeshInfo> meshes    = ResourceDescriptorHeap[g_View.meshSrv];
    StructuredBuffer<Vertex> vertices    = ResourceDescriptorHeap[g_View.vertexSrv];
    const Instance inst = instances[DrawId()];
    const Vertex v = vertices[uint(int(meshes[inst.mesh].baseVertex + vertexId) + SkinVertexDelta(inst))];
    const float3 world = TransformVertex(inst, v);
    return mul(float4(world, 1.0), g_View.cascadeViewProj[PushU(1)]);
}

// T16.7: the cascades of a scene with cut-out materials.
struct ShadowCutVertex
{
    float4 position : SV_Position;
    float2 uv       : TEXCOORD0;
    nointerpolation uint material : MATERIAL;
};

ShadowCutVertex ShadowCutVS(uint vertexId : SV_VertexID)
{
    StructuredBuffer<Instance> instances = ResourceDescriptorHeap[g_View.instanceSrv];
    StructuredBuffer<MeshInfo> meshes    = ResourceDescriptorHeap[g_View.meshSrv];
    StructuredBuffer<Vertex> vertices    = ResourceDescriptorHeap[g_View.vertexSrv];
    const Instance inst = instances[DrawId()];
    ShadowCutVertex o;
    o.position = ShadowVS(vertexId);
    o.uv       = vertices[uint(int(meshes[inst.mesh].baseVertex + vertexId) + SkinVertexDelta(inst))].uv;
    o.material = inst.material;
    return o;
}

void ShadowCutPS(ShadowCutVertex v)
{
    StructuredBuffer<Material> materials = ResourceDescriptorHeap[g_View.materialSrv];
    if (!CutoutSolid(materials[v.material], v.uv, ddx(v.uv), ddy(v.uv))) discard;
}

// T17.3: exact D32 depth copy between the cached static cascade atlas and the composed atlas.
// Drawn with viewport = cascade quadrant and scissor = quadrant or dirty mover rect.
// push: [1] source depth texture SRV
float4 CascadeCopyVS(uint id : SV_VertexID) : SV_Position
{
    const float2 uv = float2((id << 1) & 2, id & 2);
    return float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
}

float CascadeCopyPS(float4 position : SV_Position) : SV_Depth
{
    Texture2D<float> src = ResourceDescriptorHeap[PushU(1)];
    return src.Load(int3(position.xy, 0));
}
