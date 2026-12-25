// =====================================================================================
// Forward path (vertex-shader pipeline; used when mesh shaders are unavailable or the
// meshlet path is turned off): shades with Shading.hlsli and writes HDR radiance, entity id
// (editor picking & selection outline) and motion vectors.
// =====================================================================================
#include "Shading.hlsli"

struct VSOut
{
    float4 position : SV_Position;
    float3 worldPos : WORLDPOS;
    float3 normal   : NORMAL;
    float4 tangent  : TANGENT;
    float2 uv       : TEXCOORD0;
    float4 curClip  : CURCLIP;   // unjittered, for motion vectors
    float4 prevClip : PREVCLIP;
    nointerpolation uint material : MATERIAL;
    nointerpolation uint entity   : ENTITY;
    nointerpolation uint instFlags : INSTFLAGS;  // T8.4 decal masking
};

VSOut ForwardVS(uint vertexId : SV_VertexID)
{
    StructuredBuffer<Instance> instances = ResourceDescriptorHeap[g_View.instanceSrv];
    StructuredBuffer<MeshInfo> meshes    = ResourceDescriptorHeap[g_View.meshSrv];
    StructuredBuffer<Vertex> vertices    = ResourceDescriptorHeap[g_View.vertexSrv];
    const Instance inst = instances[DrawId()];
    const Vertex v = vertices[uint(int(meshes[inst.mesh].baseVertex + vertexId) + SkinVertexDelta(inst))];

    VSOut o;
    o.worldPos = TransformVertex(inst, v);
    o.position = mul(float4(o.worldPos, 1.0), g_View.viewProj);
    o.normal   = TransformNormal(inst, v.normal);
    o.tangent  = float4(TransformDir(inst, v.tangent.xyz), v.tangent.w);
    o.uv       = v.uv;
    o.curClip  = mul(float4(o.worldPos, 1.0), g_View.viewProjNoJitter);
    Vertex before = v;
    if (SkinVertexDelta(inst) != 0) before.position = SkinPrevPosition(inst, meshes[inst.mesh], vertexId);
    o.prevClip = mul(float4(TransformPrevVertex(inst, before), 1.0), g_View.prevViewProj);
    o.material = inst.material;
    o.entity   = inst.entityId;
    o.instFlags = inst.flags;
    return o;
}

// Depth-only variant for the forward depth prepass (T17.1): position only, same jittered view.
float4 ForwardDepthVS(uint vertexId : SV_VertexID) : SV_Position
{
    StructuredBuffer<Instance> instances = ResourceDescriptorHeap[g_View.instanceSrv];
    StructuredBuffer<MeshInfo> meshes    = ResourceDescriptorHeap[g_View.meshSrv];
    StructuredBuffer<Vertex> vertices    = ResourceDescriptorHeap[g_View.vertexSrv];
    const Instance inst = instances[DrawId()];
    const Vertex v = vertices[uint(int(meshes[inst.mesh].baseVertex + vertexId) + SkinVertexDelta(inst))];
    return mul(float4(TransformVertex(inst, v), 1.0), g_View.viewProj);
}

// T16.7: the prepass of a scene with cut-out materials, and the test of its shading pass (CUTOUTS).
struct DepthCutVertex
{
    float4 position : SV_Position;
    float2 uv       : TEXCOORD0;
    nointerpolation uint material : MATERIAL;
};

DepthCutVertex ForwardDepthCutVS(uint vertexId : SV_VertexID)
{
    StructuredBuffer<Instance> instances = ResourceDescriptorHeap[g_View.instanceSrv];
    StructuredBuffer<MeshInfo> meshes    = ResourceDescriptorHeap[g_View.meshSrv];
    StructuredBuffer<Vertex> vertices    = ResourceDescriptorHeap[g_View.vertexSrv];
    const Instance inst = instances[DrawId()];
    DepthCutVertex o;
    o.position = ForwardDepthVS(vertexId);
    o.uv       = vertices[uint(int(meshes[inst.mesh].baseVertex + vertexId) + SkinVertexDelta(inst))].uv;
    o.material = inst.material;
    return o;
}

void CutForward(uint material, bool front, float2 uv, float2 dx, float2 dy)
{
    StructuredBuffer<Material> materials = ResourceDescriptorHeap[g_View.materialSrv];
    const Material m = materials[material];
    if ((m.flags & kMaterialCutout) == 0u && !front) discard;
    if (!CutoutSolid(m, uv, dx, dy)) discard;
}

void ForwardDepthCutPS(DepthCutVertex v, bool front : SV_IsFrontFace) { CutForward(v.material, front, v.uv, ddx(v.uv), ddy(v.uv)); }

struct PSOut
{
    float4 color    : SV_Target0;
    uint entity     : SV_Target1;
    float2 velocity : SV_Target2;  // previous UV - current UV
#ifdef FORWARD_SSS
    float4 sssDiff   : SV_Target3;  // rgb diffuse irradiance, a = linear view depth
    float4 sssMask   : SV_Target4;
    float4 sssAlbedo : SV_Target5;
#endif
};

float2 MotionVector(float4 curClip, float4 prevClip)
{
    const float2 cur  = curClip.xy / curClip.w;
    const float2 prev = prevClip.xy / max(prevClip.w, 1e-5);
    return (prev - cur) * float2(0.5, -0.5);
}

PSOut ForwardPS(VSOut i, bool frontFace : SV_IsFrontFace, uint primitive : SV_PrimitiveID)
{
    float3 normalDdx = 0.0, normalDdy = 0.0;
    if ((g_View.meshletFlags & kMeshletFlagSpecularAa) != 0u)  // T17.2: before any discard
    {
        normalDdx = ddx(i.normal);
        normalDdy = ddy(i.normal);
    }
#ifdef CUTOUTS
    CutForward(i.material, frontFace, i.uv, ddx(i.uv), ddy(i.uv));
#endif
#ifdef CUSTOM_MATERIAL_GRAPH
    // MaterialGraph permutation (T17.1): this PSO evaluates ONE graph, but the forward
    // bin list holds every graph material, so keep only the pixels of this graph's bin.
    // push [1] = material -> bin SRV, [2] = this graph's bin.
    StructuredBuffer<uint> graphBinOf = ResourceDescriptorHeap[PushU(1)];
    if (graphBinOf[i.material] != PushU(2)) discard;
#endif
    SurfaceInput s;
    s.toRest = 0.0;
    s.worldPos  = i.worldPos;
    s.normal    = i.normal;
    s.tangent   = i.tangent;
    s.uv        = i.uv;
    s.uvDdx     = ddx(i.uv);
    s.uvDdy     = ddy(i.uv);
    s.pixel     = i.position.xy;
    s.velocity  = MotionVector(i.curClip, i.prevClip);
    s.material  = i.material;
    s.debugId   = i.entity * 65536u + primitive / 64u;
    s.lod       = 0;
    s.frontFace = frontFace;
    {
        const float3 fn = cross(ddx(i.worldPos), ddy(i.worldPos));  // T9.2: triangle normal from screen derivatives
        s.faceNormal = dot(fn, fn) > 1e-20 ? normalize(fn) : normalize(i.normal);
        if (dot(s.faceNormal, g_View.cameraPos.xyz - i.worldPos) < 0.0) s.faceNormal = -s.faceNormal;
    }
    s.instFlags = i.instFlags;
    s.baked     = false;
    s.bakedColor = 0.0;
    s.bakedMetallic = 0.0;
    s.terrain   = false;
    s.terrainSplat = 0.0;
    s.footprint = 0.0;
    s.terrainDdx = s.terrainDdy = 0.0;
    s.normalDdx = normalDdx;  // T17.2: geometric specular AA
    s.normalDdy = normalDdy;

    PSOut o;
#ifdef FORWARD_SSS
    float3 diffIrr, sssAlbedo;
    float4 sssMask;
    o.color     = float4(ShadeSurfaceEx(s, diffIrr, sssMask, sssAlbedo), 1.0);
    o.sssDiff   = float4(diffIrr, i.curClip.w);
    o.sssMask   = sssMask;
    o.sssAlbedo = float4(sssAlbedo, 1.0);
#else
    o.color    = float4(ShadeSurface(s), 1.0);
#endif
    o.entity   = i.entity;
    o.velocity = s.velocity;
    return o;
}

// ---- T11.1: large terrain (Terrain.hlsli) ---------------------------------------------------
struct TerrainVSOut
{
    float4 position : SV_Position;
    float3 worldPos : WORLDPOS;
    nointerpolation uint level : LEVEL;
};

// push: [1] list SRV
TerrainVSOut TerrainForwardVS(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    ByteAddressBuffer list = ResourceDescriptorHeap[PushU(1)];
    const uint item = list.Load(instanceId * 4u), slot = item >> 10;
    int2 c[3];
    TerrainTriangle(vertexId / 3u, c[0], c[1], c[2]);
    const TerrainView t = LoadTerrain();
    StructuredBuffer<TerrainSlot> slots = ResourceDescriptorHeap[t.slotSrv];
    TerrainVSOut o;
    o.worldPos = TerrainVertex(t, slots[slot], slot, TerrainPatchOrigin(item & 1023u) + c[vertexId % 3u]);
    o.position = mul(float4(o.worldPos, 1.0), g_View.viewProj);
    o.level    = slots[slot].level;
    const int2 at = TerrainPatchOrigin(item & 1023u);
    [branch] if (TerrainGone(t, slots[slot], slot, at + c[0], at + c[1], at + c[2])) o.position = float4(2.0, 2.0, 2.0, 1.0);  // T26.10
    return o;
}

PSOut TerrainForwardPS(TerrainVSOut i, uint primitive : SV_PrimitiveID)
{
    const TerrainView t = LoadTerrain();
    const TerrainSurface surface = TerrainSurfaceAt(t, i.worldPos);
    const float4 cur = mul(float4(i.worldPos, 1.0), g_View.viewProjNoJitter);
    const float3 dx = ddx(i.worldPos), dy = ddy(i.worldPos);
    SurfaceInput s;
    s.toRest = 0.0;
    s.worldPos  = i.worldPos;
    s.normal    = surface.normal;
    s.tangent   = float4(1, 0, 0, 1);
    s.uv = s.uvDdx = s.uvDdy = 0.0;
    s.pixel     = i.position.xy;
    s.velocity  = MotionVector(cur, mul(float4(i.worldPos, 1.0), g_View.prevViewProj));
    s.material  = t.material;
    s.debugId   = primitive / 128u;
    s.lod       = i.level;
    s.frontFace = true;
    const float3 fn = cross(dx, dy);
    s.faceNormal = dot(fn, fn) > 1e-20 ? normalize(fn) : surface.normal;
    if (dot(s.faceNormal, g_View.cameraPos.xyz - i.worldPos) < 0.0) s.faceNormal = -s.faceNormal;
    s.instFlags = 0u;
    s.baked     = false;
    s.bakedColor = 0.0;
    s.bakedMetallic = 0.0;
    s.terrain   = true;
    s.terrainSplat = surface.splat;
    s.footprint = sqrt(max(length(dx) * length(dy), 1e-8));
    s.terrainDdx = dx.xz;
    s.terrainDdy = dy.xz;
    s.normalDdx = s.normalDdy = 0.0;  // T17.2: the terrain normal comes from the heightfield, not from vertex interpolation

    PSOut o;
#ifdef FORWARD_SSS
    float3 diffIrr, sssAlbedo;
    float4 sssMask;
    o.color     = float4(ShadeSurfaceEx(s, diffIrr, sssMask, sssAlbedo), 1.0);
    o.sssDiff   = float4(diffIrr, cur.w);
    o.sssMask   = sssMask;
    o.sssAlbedo = float4(sssAlbedo, 1.0);
#else
    o.color    = float4(ShadeSurface(s), 1.0);
#endif
    o.entity   = t.entityId;
    o.velocity = s.velocity;
    return o;
}
