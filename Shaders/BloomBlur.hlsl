// Compute Shader — Separable 9-tap Gaussian Bloom Blur (Horizontal / Vertical)

cbuffer BloomParams : register(b0)
{
    float2 gInvDstSize;
    float  gThreshold;
    float  gSoftKnee;
    float2 gBlurDirection; // (1, 0) for Horizontal, (0, 1) for Vertical
    float  gRadius;
    float  gPad;
};

Texture2D<float4>   gSource : register(t0);
RWTexture2D<float4> gDest   : register(u0);
SamplerState        gLinear : register(s0);

static const float kOffsets[5] = { 0.0, 1.38461538, 3.23076923, 5.10, 7.0 };
static const float kWeights[5] = { 0.20416369, 0.30400507, 0.09391306, 0.01750, 0.0025 };

[numthreads(8, 8, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID)
{
    uint dstW, dstH;
    gDest.GetDimensions(dstW, dstH);
    if (dtid.x >= dstW || dtid.y >= dstH) return;

    float2 uv   = (float2(dtid.xy) + 0.5) * gInvDstSize;
    float2 step = gBlurDirection * gInvDstSize * gRadius;

    float3 acc = gSource.SampleLevel(gLinear, uv, 0).rgb * kWeights[0];
    float totalW = kWeights[0];

    [unroll]
    for (int i = 1; i < 5; ++i)
    {
        float2 off = step * kOffsets[i];
        acc += gSource.SampleLevel(gLinear, uv + off, 0).rgb * kWeights[i];
        acc += gSource.SampleLevel(gLinear, uv - off, 0).rgb * kWeights[i];
        totalW += 2.0 * kWeights[i];
    }

    gDest[dtid.xy] = float4(acc / totalW, 1.0);
}
