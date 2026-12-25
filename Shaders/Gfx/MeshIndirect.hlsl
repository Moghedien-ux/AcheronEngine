// =====================================================================================
// Bindless, vertex-pulling mesh rendering for ExecuteIndirect.
// No input layout, no vertex buffer bindings: the draw id (root constant written by the
// indirect command) selects the instance, the instance selects the mesh, SV_VertexID
// selects the vertex in the single global vertex buffer.
// =====================================================================================
#include "GfxBindless.hlsli"
#include "GpuDrivenShared.hlsli"

ConstantBuffer<SceneView> g_View : register(b2);

struct VSOut
{
    float4 position : SV_Position;
    float3 worldPos : WORLDPOS;
    float3 normal   : NORMAL;
    nointerpolation float4 color : COLOR;
};

VSOut MainVS(uint vertexId : SV_VertexID)
{
    StructuredBuffer<GpuInstance> instances = ResourceDescriptorHeap[g_View.instanceBufferSrv];
    StructuredBuffer<GpuMesh> meshes        = ResourceDescriptorHeap[g_View.meshBufferSrv];
    StructuredBuffer<GpuVertex> vertices    = ResourceDescriptorHeap[g_View.vertexBufferSrv];

    const GpuInstance inst = instances[DrawId()];
    const GpuMesh mesh     = meshes[inst.meshIndex];
    const GpuVertex v      = vertices[mesh.baseVertex + vertexId];

    const float4 p = float4(v.position, 1.0);
    const float3 world = float3(dot(inst.worldRow0, p), dot(inst.worldRow1, p), dot(inst.worldRow2, p));
    const float3 n = float3(dot(inst.worldRow0.xyz, v.normal), dot(inst.worldRow1.xyz, v.normal), dot(inst.worldRow2.xyz, v.normal));

    VSOut o;
    o.position = mul(float4(world, 1.0), g_View.viewProj);
    o.worldPos = world;
    o.normal   = n;
    o.color    = UnpackRGBA8(inst.colorRGBA8);
    return o;
}

float4 MainPS(VSOut i) : SV_Target0
{
    const float3 n = normalize(i.normal);
    const float3 l = normalize(g_View.sunDirection.xyz);
    const float3 v = normalize(g_View.cameraPosition.xyz - i.worldPos);
    const float3 h = normalize(l + v);

    const float3 albedo = i.color.rgb * i.color.rgb;  // stored sRGB-ish -> approx linear
    const float ndl = saturate(dot(n, l));
    const float3 sky = g_View.ambientColor.rgb;
    const float3 ground = sky * float3(0.35, 0.30, 0.25);
    const float3 ambient = lerp(ground, sky, n.y * 0.5 + 0.5);

    const float fresnel = 0.04 + 0.96 * pow(1.0 - saturate(dot(h, v)), 5.0);
    const float spec = pow(saturate(dot(n, h)), 96.0) * fresnel * 8.0;

    float3 color = albedo * (g_View.sunColor.rgb * ndl + ambient) + g_View.sunColor.rgb * spec * ndl;

    // Exponential height-less distance fog
    const float dist = length(g_View.cameraPosition.xyz - i.worldPos);
    const float fog = 1.0 - exp(-dist * g_View.fogColorDensity.a);
    color = lerp(color, g_View.fogColorDensity.rgb, fog);

    return float4(color, 1.0);
}
