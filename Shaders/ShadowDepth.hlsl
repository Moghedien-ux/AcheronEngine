#define ACHERON_CUSTOM_B0
#include "Common.hlsli"

cbuffer ShadowCB : register(b0)
{
    row_major float4x4 gShadowLightViewProj;
    float4 gShadowTimeAndWind; // x: elapsedTime, y: windStrength, z: alphaCutoff, w: unused
};

StructuredBuffer<row_major float4x4> gBoneMatrices : register(t2, space0);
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
            gBoneMatrices[min(input.boneIndices.x, 63u)] * input.boneWeights.x +
            gBoneMatrices[min(input.boneIndices.y, 63u)] * input.boneWeights.y +
            gBoneMatrices[min(input.boneIndices.z, 63u)] * input.boneWeights.z +
            gBoneMatrices[min(input.boneIndices.w, 63u)] * input.boneWeights.w;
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
        float wave = sin(t * 2.1 + worldPos.x * 0.45 + worldPos.z * 0.35);
        worldPos.x += wave * w * 0.28;
        worldPos.z += cos(t * 1.7 + worldPos.z * 0.5) * w * 0.20;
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
