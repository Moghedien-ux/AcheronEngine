// Acheron Engine 10.0 — General-Purpose Per-Material Ink Silhouette Outline Pass (vs_6_0 / ps_6_0)
// Renders crisp distance-scaled inverted-hull outlines ONLY for materials with outlineWidth > 0.
// Supports both Skinned skeletal characters and Hardware-Instanced meshes with zero cost on PBR assets!

#include "Common.hlsli"

StructuredBuffer<GpuBoneMatrix>      gBoneMatrices : register(t2, space0);
StructuredBuffer<GpuInstanceData>    gInstances    : register(t6, space0);

struct VSInput
{
    float3 position    : POSITION;
    float3 normal      : NORMAL;
    float4 tangent     : TANGENT;
    float2 texCoord    : TEXCOORD0;
    float4 color       : COLOR0;
    uint4  boneIndices : BLENDINDICES0;
    float4 boneWeights : BLENDWEIGHT0;
};

struct VSOut
{
    float4 pos : SV_Position;
};

VSOut VSMain(VSInput input, uint instId : SV_InstanceID)
{
    float4 localPos = float4(input.position, 1.0);
    float3 localN   = input.normal;

    if ((gTextureIndices.w & MAT_FLAG_SKINNED) != 0u)
    {
        float4x4 skin =
            gBoneMatrices[min(input.boneIndices.x, 255u)].m * input.boneWeights.x +
            gBoneMatrices[min(input.boneIndices.y, 255u)].m * input.boneWeights.y +
            gBoneMatrices[min(input.boneIndices.z, 255u)].m * input.boneWeights.z +
            gBoneMatrices[min(input.boneIndices.w, 255u)].m * input.boneWeights.w;
        localPos = mul(localPos, skin);
        localN   = mul(float4(localN, 0.0), skin).xyz;
    }

    float4x4 worldMat  = gWorld;
    float4x4 normalMat = gNormalMatrix;
    if ((gTextureIndices.w & MAT_FLAG_INSTANCED) != 0u)
    {
        GpuInstanceData idata = gInstances[(uint)(gSpecialParams.w + 0.5) + instId];
        worldMat  = idata.world;
        normalMat = idata.normalMatrix;
    }

    float4 wp = mul(localPos, worldMat);
    float3 N  = normalize(mul(float4(localN, 0.0), normalMat).xyz + float3(0.0, 1e-5, 0.0));

    // Distance-compensated world extrusion keeps ink line thickness crisp near & far!
    float viewDist = length(gCameraPosAndTime.xyz - wp.xyz);
    float extrude  = gStyleParams1.w * clamp(viewDist * 0.0026, 0.005, 0.028);
    wp.xyz += N * extrude;

    VSOut o;
    o.pos = mul(wp, gViewProj);
    return o;
}

float4 PSMain(VSOut input) : SV_Target
{
    return float4(gStyleParams1.rgb, 1.0);
}
