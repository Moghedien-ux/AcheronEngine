// =====================================================================================
// T10.6 impostor bake (ImpostorSystem::bake): draws the mesh's finest LOD once per frame of the
// octahedral grid, orthographic on its bounding sphere, 4 x 4 supersampled, then averages the
// covered samples of each atlas texel. The CPU adds mips and compresses (Content/ImpostorAsset).
// =====================================================================================
#include "Shading.hlsli"
#include "Impostor.hlsli"

struct BakeConstants
{
    float4 sphere;    // mesh space
    uint mesh;        // mesh table entry
    uint material;
    uint frames;
    uint flags;       // ImpostorInfo.flags
};
ConstantBuffer<BakeConstants> g_Bake : register(b1);

struct BakeVaryings
{
    float4 position : SV_Position;
    float3 normal   : NORMAL;
    float4 tangent  : TANGENT;
    float2 uv       : TEXCOORD0;
    float  depth    : DEPTH;
};

// push: [1] frame x  [2] frame y
BakeVaryings ImpostorBakeVS(uint vertexId : SV_VertexID)
{
    StructuredBuffer<MeshInfo> meshes = ResourceDescriptorHeap[g_View.meshSrv];
    StructuredBuffer<Vertex> vertices = ResourceDescriptorHeap[g_View.vertexSrv];
    const Vertex v = vertices[meshes[g_Bake.mesh].baseVertex + vertexId];
    const float3 F = ImpostorDirection(float2(PushU(1), PushU(2)), g_Bake.frames, (g_Bake.flags & 1u) != 0u);
    float3 U, V;
    ImpostorBasis(F, U, V);
    const float3 p = (v.position - g_Bake.sphere.xyz) / g_Bake.sphere.w;
    BakeVaryings o;
    o.depth    = dot(p, F) * 0.5 + 0.5;
    o.position = float4(dot(p, U), dot(p, V), o.depth, 1.0);
    o.normal   = v.normal;
    o.tangent  = v.tangent;
    o.uv       = v.uv;
    return o;
}

struct BakeTargets
{
    float4 color   : SV_Target0;  // base colour, roughness
    float4 surface : SV_Target1;  // normal, depth (0 = empty)
    float metallic : SV_Target2;
};

BakeTargets ImpostorBakePS(BakeVaryings i, bool front : SV_IsFrontFace)
{
    StructuredBuffer<Material> materials = ResourceDescriptorHeap[g_View.materialSrv];
    const Material m = materials[g_Bake.material];
    const float2 uv = i.uv * m.uvScale, dx = ddx(uv), dy = ddy(uv);
    if ((m.flags & kMaterialCutout) == 0u ? !front : !CutoutSolid(m, i.uv, ddx(i.uv), ddy(i.uv))) discard;  // T16.7
    float3 color = m.baseColor.rgb;
    float roughness = m.roughness, metallic = m.metallic;
    if (m.baseColorTex != kInvalidIndex) color *= SampleMaterialTexture(m.baseColorTex, m.baseColorSlot, uv, dx, dy, 1.0.xxxx).rgb;
    if (m.mrTex != kInvalidIndex)
    {
        const float4 mr = SampleMaterialTexture(m.mrTex, m.mrSlot, uv, dx, dy, 1.0.xxxx);
        roughness *= mr.g;
        metallic  *= mr.b;
    }
    float3 n = normalize(front ? i.normal : -i.normal);
    if (m.normalTex != kInvalidIndex)
    {
        float3 tn = SampleMaterialTexture(m.normalTex, m.normalSlot, uv, dx, dy, float4(0.5, 0.5, 1.0, 1.0)).xyz * 2.0 - 1.0;
        tn.xy *= m.normalStrength;
        tn.z = sqrt(saturate(1.0 - dot(tn.xy, tn.xy)));
        const float3 T = normalize(i.tangent.xyz - n * dot(n, i.tangent.xyz));
        n = normalize(tn.x * T + tn.y * cross(n, T) * sign(i.tangent.w) + tn.z * n);
    }
    BakeTargets o;
    o.color    = float4(color, clamp(roughness, 0.03, 1.0));
    o.surface  = float4(n, max(i.depth, 1.0 / 1024.0));
    o.metallic = metallic;
    return o;
}

// push: [1..3] colour, surface, metallic SRVs  [4..6] atlas UAVs: colour, surface, (coverage, metallic)
//       [7] samples per texel and axis  [8] first atlas row  [9] atlas width  [10] rows
[numthreads(8, 8, 1)]
void ImpostorDownsampleCS(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= PushU(9) || id.y >= PushU(10)) return;
    Texture2D<float4> color   = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float4> surface = ResourceDescriptorHeap[PushU(2)];
    Texture2D<float> metallic = ResourceDescriptorHeap[PushU(3)];
    const uint n = PushU(7);
    float4 c = 0.0, s = 0.0;
    float m = 0.0, hits = 0.0;
    for (uint y = 0; y < n; ++y)
    {
        for (uint x = 0; x < n; ++x)
        {
            const int3 at = int3(id.xy * n + uint2(x, y), 0);
            const float4 v = surface.Load(at);
            if (v.w <= 0.0) continue;
            s += v;
            c += color.Load(at);
            m += metallic.Load(at);
            hits += 1.0;
        }
    }
    const float inv = 1.0 / max(hits, 1.0);
    const uint2 dst = uint2(id.x, id.y + PushU(8));
    RWTexture2D<float4> outColor   = ResourceDescriptorHeap[PushU(4)];
    RWTexture2D<float4> outSurface = ResourceDescriptorHeap[PushU(5)];
    RWTexture2D<float2> outExtra   = ResourceDescriptorHeap[PushU(6)];
    outColor[dst]   = c * inv;
    outSurface[dst] = s * inv;
    outExtra[dst]   = float2(hits / float(n * n), m * inv);
}
