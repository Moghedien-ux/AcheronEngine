#ifndef ACHERON_GFX_BINDLESS_HLSLI
#define ACHERON_GFX_BINDLESS_HLSLI
// =====================================================================================
// Acheron Gfx — shader side of the global bindless root signature (SM 6.6).
// Must match GfxDevice::createRootSignature():
//   b0      : 16 root constants ("push constants"). Dword 0 = draw id (written by
//             ExecuteIndirect), dwords 1..15 = per-pass arguments (bindless indices, ...)
//   b1      : per-pass constant buffer (root CBV)
//   b2      : per-view / per-frame constant buffer (root CBV)
//   s0..s7  : static samplers
//   every SRV/UAV/CBV/sampler: ResourceDescriptorHeap[i] / SamplerDescriptorHeap[i]
// Compile with -HV 2021 -Zpr (row-major matrices, mul(v, M) like DirectXMath).
// =====================================================================================

cbuffer AcheronPushConstants : register(b0)
{
    uint4 g_PushData[4];
};

uint PushU(uint i)   { return g_PushData[i >> 2][i & 3]; }
float PushF(uint i)  { return asfloat(PushU(i)); }
uint DrawId()        { return g_PushData[0].x; }

SamplerState           g_LinearWrap      : register(s0);
SamplerState           g_LinearClamp     : register(s1);
SamplerState           g_PointWrap       : register(s2);
SamplerState           g_PointClamp      : register(s3);
SamplerState           g_AnisoWrap       : register(s4);
SamplerState           g_AnisoClamp      : register(s5);
SamplerComparisonState g_ShadowCmp       : register(s6);
SamplerState           g_LinearMirror    : register(s7);

static const uint kInvalidIndex = 0xFFFFFFFFu;

// Bindless access pattern:
//     Texture2D<float4> albedo = ResourceDescriptorHeap[index];
//     StructuredBuffer<Foo> foos = ResourceDescriptorHeap[index];
// Wrap the index in NonUniformResourceIndex() when it can differ between lanes of a wave
// (e.g. per-material textures in a pixel shader).

float4 UnpackRGBA8(uint c)
{
    return float4(c & 0xFF, (c >> 8) & 0xFF, (c >> 16) & 0xFF, c >> 24) / 255.0;
}

#endif
