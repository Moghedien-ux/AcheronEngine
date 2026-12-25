// T16.7: inline rays through cut-out materials. Their instances are not opaque (RaytracingWorld): the ray stops at each
// triangle and goes on where the leaf has a hole. Everything else is opaque and never enters the loop.
#ifndef ACHERON_RT_CUTOUT_HLSLI
#define ACHERON_RT_CUTOUT_HLSLI
#include "TextureStreaming.hlsli"

bool RayMeetsCutout(uint instanceId, uint primitive, float2 bary)
{
    StructuredBuffer<Instance> instances = ResourceDescriptorHeap[g_View.instanceSrv];
    StructuredBuffer<MeshInfo> meshes    = ResourceDescriptorHeap[g_View.meshSrv];
    StructuredBuffer<Material> materials = ResourceDescriptorHeap[g_View.materialSrv];
    StructuredBuffer<Vertex> vertices    = ResourceDescriptorHeap[g_View.vertexSrv];
    ByteAddressBuffer indices            = ResourceDescriptorHeap[g_View.indexSrv];
    const Instance inst = instances[instanceId];
    const Material m = materials[inst.material];
    if (m.baseColorTex == kInvalidIndex) return true;
    const MeshInfo mesh = meshes[RayMesh(inst)];
    const uint3 i = indices.Load3((mesh.firstIndex + primitive * 3u) * 4u) + uint(int(mesh.baseVertex) + SkinVertexDelta(inst));
    const float2 uv = vertices[i.x].uv * (1.0 - bary.x - bary.y) + vertices[i.y].uv * bary.x + vertices[i.z].uv * bary.y;
    Texture2D<float4> t = ResourceDescriptorHeap[NonUniformResourceIndex(m.baseColorTex)];
    const float finest = StreamCoarseClamp(m.baseColorSlot);
    if (finest < 0.0) return true;
    const float lod = max(2.0, finest);
    return t.SampleLevel(g_LinearWrap, uv * m.uvScale, lod).a * CutoutGain(lod) >= 0.5;
}

#define TRACE_RAY(q) while (q.Proceed()) { if (q.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE && RayMeetsCutout(q.CandidateInstanceID(), q.CandidatePrimitiveIndex(), q.CandidateTriangleBarycentrics())) q.CommitNonOpaqueTriangleHit(); }

#endif
