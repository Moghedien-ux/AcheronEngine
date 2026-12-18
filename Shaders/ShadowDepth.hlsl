#define ACHERON_CUSTOM_B0
#include "Common.hlsli"

cbuffer ShadowCB : register(b0)
{
    row_major float4x4 gShadowLightViewProj;
    float4 gShadowTimeAndWind; // x: elapsedTime, y: windStrength, z: alphaCutoff, w: unused
};

StructuredBuffer<GpuBoneMatrix>      gBoneMatrices : register(t2, space0);
StructuredBuffer<GpuInstanceData>    gInstances    : register(t6, space0);
Texture2D<float4> gBindlessTextures[] : register(t0, space1);
SamplerState      gAnisoWrap          : register(s0);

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
    float2 uv  : TEXCOORD0;
};

VSOut VSMain(VSInput input, uint instId : SV_InstanceID)
{
    float4 localPos = float4(input.position, 1.0);
    if ((gTextureIndices.w & MAT_FLAG_SKINNED) != 0)
    {
        float4x4 skin =
            gBoneMatrices[min(input.boneIndices.x, 255u)].m * input.boneWeights.x +
            gBoneMatrices[min(input.boneIndices.y, 255u)].m * input.boneWeights.y +
            gBoneMatrices[min(input.boneIndices.z, 255u)].m * input.boneWeights.z +
            gBoneMatrices[min(input.boneIndices.w, 255u)].m * input.boneWeights.w;
        localPos = mul(localPos, skin);
    }

    float4x4 worldMat = gWorld;
    if ((gTextureIndices.w & MAT_FLAG_INSTANCED) != 0u)
    {
        worldMat = gInstances[(uint)(gSpecialParams.w + 0.5) + instId].world;
    }

    float4 worldPos = mul(localPos, worldMat);

    if ((gTextureIndices.w & MAT_FLAG_FOLIAGE_WIND) != 0)
    {
        float t = gShadowTimeAndWind.x;
        float w = input.color.a * gSpecialParams.y * gShadowTimeAndWind.y;
        float trunkW   = saturate(input.color.a) * w;
        float branchPh = worldPos.x * 0.45 + worldPos.z * 0.37;
        float leafPh   = dot(worldPos.xyz, float3(2.3, 1.7, 2.9));
        float2 pushXZ  = float2(0.86, 0.51) * 0.60
                       + float2(sin(t * 2.1 + branchPh), cos(t * 1.7 + worldPos.z * 0.48)) * 0.38
                       + float2(sin(t * 6.4 + leafPh),   cos(t * 5.9 - leafPh * 0.8)) * 0.14;
        worldPos.x += pushXZ.x * trunkW * 0.24;
        worldPos.z += pushXZ.y * trunkW * 0.24;
        worldPos.y -= abs(sin(t * 2.1 + branchPh)) * 0.035 * trunkW;
    }

    VSOut o;
    o.pos = mul(worldPos, gShadowLightViewProj);
    o.uv  = input.texCoord * gUvAndSelection.xy + gClearcoatAndUvOffset.zw;
    return o;
}

// Optional alpha-tested shadow pixel shader for perforated foliage, vines, and tattered banners
void PSMain_AlphaTest(VSOut input)
{
    float texAlpha = gBindlessTextures[NonUniformResourceIndex(gTextureIndices.x)].Sample(gAnisoWrap, input.uv).a;
    float cutoff   = (gShadowTimeAndWind.z > 0.01) ? gShadowTimeAndWind.z : 0.45;
    clip(texAlpha * gBaseColor.a - cutoff);
}
