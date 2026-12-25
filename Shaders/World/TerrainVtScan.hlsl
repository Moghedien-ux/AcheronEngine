// =====================================================================================
// T16.8 ground layers from textures: one layer of the terrain's virtual texture is taken from a material instead of
// being computed (VtLayerCS). The picture is repeated once over the layer's 2 m, so it must tile.
// =====================================================================================
#include "Shading.hlsli"

static const uint  kSide  = 512u;    // == TerrainVt.hlsl
static const float kSlope = 2.0;

// push: [1] colour + height UAV  [2] slope + roughness + occlusion UAV  [3] layer  [4] material
[numthreads(8, 8, 1)]
void VtScanCS(uint3 id : SV_DispatchThreadID)
{
    RWTexture2DArray<unorm float4> colourOut = ResourceDescriptorHeap[PushU(1)];
    RWTexture2DArray<unorm float4> reliefOut = ResourceDescriptorHeap[PushU(2)];
    StructuredBuffer<Material> materials = ResourceDescriptorHeap[g_View.materialSrv];
    const Material m = materials[PushU(4)];
    const float e = m.uvScale / float(kSide);
    const float2 uv = (float2(id.xy) + 0.5) * e, dx = float2(e, 0.0), dy = float2(0.0, e);
    float3 colour = m.baseColor.rgb;
    float roughness = m.roughness, occlusion = 1.0, height = 0.4;
    float2 slope = 0.0;
    if (m.baseColorTex != kInvalidIndex) colour *= SampleMaterialTexture(m.baseColorTex, m.baseColorSlot, uv, dx, dy, 1.0.xxxx).rgb;
    if (m.mrTex != kInvalidIndex)
    {
        const float3 orm = SampleMaterialTexture(m.mrTex, m.mrSlot, uv, dx, dy, 1.0.xxxx).rgb;
        occlusion  = orm.r;
        roughness *= orm.g;
    }
    if (m.normalTex != kInvalidIndex)
    {
        const float2 n = (SampleMaterialTexture(m.normalTex, m.normalSlot, uv, dx, dy, float4(0.5, 0.5, 1.0, 1.0)).xy * 2.0 - 1.0) * m.normalStrength;
        slope = float2(-n.x, n.y) / max(sqrt(saturate(1.0 - dot(n, n))), 0.2);  // v runs down the picture, green points up
    }
    if (m.heightTex != kInvalidIndex) height = SampleMaterialTexture(m.heightTex, m.heightSlot, uv, dx, dy, 0.4.xxxx).r;
    const uint3 at = uint3(id.xy, PushU(3));
    colourOut[at] = float4(sqrt(saturate(colour)), height);
    reliefOut[at] = float4(slope / kSlope * 0.5 + 0.5, clamp(roughness, 0.05, 1.0), occlusion);
}
