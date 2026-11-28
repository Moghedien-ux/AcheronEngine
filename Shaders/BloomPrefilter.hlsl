// Compute Shader — HDR Bloom Bright-Pass Prefilter (Karis-weighted 4-tap downsample)

cbuffer BloomParams : register(b0)
{
    float2 gInvDstSize;
    float  gThreshold;
    float  gSoftKnee;
    float2 gBlurDirection;
    float  gRadius;
    float  gPad;
};

Texture2D<float4>   gSource : register(t0);
RWTexture2D<float4> gDest   : register(u0);
SamplerState        gLinear : register(s0);

float Luminance(float3 c)
{
    return dot(c, float3(0.2126, 0.7152, 0.0722));
}

float3 Prefilter(float3 color)
{
    float brightness = max(color.r, max(color.g, color.b));
    float knee = gThreshold * gSoftKnee + 1e-5;
    float soft = brightness - gThreshold + knee;
    soft = clamp(soft, 0.0, 2.0 * knee);
    soft = (soft * soft) / (4.0 * knee + 1e-5);
    float contrib = max(soft, brightness - gThreshold) / max(brightness, 1e-5);
    return min(color * contrib, float3(20.0, 20.0, 20.0));
}

[numthreads(8, 8, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID)
{
    uint dstW, dstH;
    gDest.GetDimensions(dstW, dstH);
    if (dtid.x >= dstW || dtid.y >= dstH) return;

    float2 uv = (float2(dtid.xy) + 0.5) * gInvDstSize;
    float2 d  = gInvDstSize * 0.5;

    float3 s0 = gSource.SampleLevel(gLinear, uv + float2(-d.x, -d.y), 0).rgb;
    float3 s1 = gSource.SampleLevel(gLinear, uv + float2( d.x, -d.y), 0).rgb;
    float3 s2 = gSource.SampleLevel(gLinear, uv + float2(-d.x,  d.y), 0).rgb;
    float3 s3 = gSource.SampleLevel(gLinear, uv + float2( d.x,  d.y), 0).rgb;

    // Karis weighting prevents firefly aliasing on specular highlights
    float w0 = 1.0 / (1.0 + Luminance(s0));
    float w1 = 1.0 / (1.0 + Luminance(s1));
    float w2 = 1.0 / (1.0 + Luminance(s2));
    float w3 = 1.0 / (1.0 + Luminance(s3));

    float3 avg = (s0 * w0 + s1 * w1 + s2 * w2 + s3 * w3) / max(w0 + w1 + w2 + w3, 1e-5);
    gDest[dtid.xy] = float4(Prefilter(avg), 1.0);
}
