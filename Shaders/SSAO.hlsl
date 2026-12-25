// Acheron Engine 4.0 — Compute Screen-Space Horizon Ambient Occlusion (GTAO) + Bilateral Blur

cbuffer SsaoCB : register(b0)
{
    row_major float4x4 gInvProj;
    float4 gTexSizeAndRadius; // xy: width/height, z: worldRadius, w: intensity
    float4 gBlurDirAndDepth;  // xy: blur direction (1/w, 0) or (0, 1/h), z: bias, w: pad
};

Texture2D<float>    gDepthTex : register(t0);
Texture2D<float>    gSsaoIn   : register(t1);
RWTexture2D<float>  gSsaoOut  : register(u0);
SamplerState        gLinear   : register(s0);

float3 ReconstructViewPos(float2 uv, float depth)
{
    float4 ndc = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0);
    float4 vp = mul(ndc, gInvProj);
    return vp.xyz / max(vp.w, 1e-5);
}

static const float2 kDirs[8] =
{
    float2( 1.000,  0.000), float2( 0.707,  0.707),
    float2( 0.000,  1.000), float2(-0.707,  0.707),
    float2(-1.000,  0.000), float2(-0.707, -0.707),
    float2( 0.000, -1.000), float2( 0.707, -0.707)
};

[numthreads(8, 8, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID)
{
    uint2 dim = uint2(gTexSizeAndRadius.xy);
    if (dtid.x >= dim.x || dtid.y >= dim.y) return;

    float2 uv = (float2(dtid.xy) + 0.5) / gTexSizeAndRadius.xy;
    float d0 = gDepthTex.SampleLevel(gLinear, uv, 0);
    if (d0 >= 0.9999)
    {
        gSsaoOut[dtid.xy] = 1.0;
        return;
    }

    float3 P = ReconstructViewPos(uv, d0);
    float2 px = 1.0 / gTexSizeAndRadius.xy;

    // Reconstruct view-space surface normal from depth derivatives
    float3 Px = ReconstructViewPos(uv + float2(px.x, 0.0), gDepthTex.SampleLevel(gLinear, uv + float2(px.x, 0.0), 0));
    float3 Py = ReconstructViewPos(uv + float2(0.0, px.y), gDepthTex.SampleLevel(gLinear, uv + float2(0.0, px.y), 0));
    float3 N  = normalize(cross(Py - P, Px - P));
    if (dot(N, -P) < 0.0) N = -N;

    float worldRad = max(gTexSizeAndRadius.z, 0.25);
    float screenRad = clamp((worldRad / max(P.z, 0.5)) * 0.45, 0.004, 0.045);

    // Per-pixel rotational jitter to eliminate banding
    float jitter = frac(sin(dot(float2(dtid.xy), float2(12.9898, 78.233))) * 43758.5453) * 6.2831853;
    float cs = cos(jitter), sn = sin(jitter);
    float2x2 rot = float2x2(cs, -sn, sn, cs);

    float occ = 0.0;
    [unroll]
    for (int i = 0; i < 8; ++i)
    {
        float2 dir = mul(kDirs[i], rot);
        [unroll]
        for (int s = 1; s <= 2; ++s)
        {
            float fracR = (float)s * 0.5;
            float2 suv = clamp(uv + dir * (screenRad * fracR), px, 1.0 - px);
            float sd = gDepthTex.SampleLevel(gLinear, suv, 0);
            if (sd >= 0.9999) continue;

            float3 Q = ReconstructViewPos(suv, sd);
            float3 diff = Q - P;
            float dist = length(diff);
            float3 v = diff / max(dist, 1e-4);

            float ndotv = max(0.0, dot(N, v) - gBlurDirAndDepth.z);
            float falloff = saturate(1.0 - (dist / (worldRad * 1.45)));
            occ += ndotv * falloff * falloff;
        }
    }

    float ao = saturate(1.0 - (occ / 16.0) * gTexSizeAndRadius.w * 2.2);
    gSsaoOut[dtid.xy] = ao;
}

[numthreads(8, 8, 1)]
void CSBlur(uint3 dtid : SV_DispatchThreadID)
{
    uint2 dim = uint2(gTexSizeAndRadius.xy);
    if (dtid.x >= dim.x || dtid.y >= dim.y) return;

    float2 uv = (float2(dtid.xy) + 0.5) / gTexSizeAndRadius.xy;
    float centerDepth = gDepthTex.SampleLevel(gLinear, uv, 0);
    if (centerDepth >= 0.9999)
    {
        gSsaoOut[dtid.xy] = 1.0;
        return;
    }

    float sum = 0.0;
    float wSum = 0.0;
    static const float weights[5] = { 0.06, 0.24, 0.40, 0.24, 0.06 };
    [unroll]
    for (int i = -2; i <= 2; ++i)
    {
        float2 suv = clamp(uv + gBlurDirAndDepth.xy * (float)i * 1.5, 0.001, 0.999);
        float sd = gDepthTex.SampleLevel(gLinear, suv, 0);
        float depthDiff = abs(centerDepth - sd);
        float edgeW = exp(-depthDiff * 1800.0) * weights[i + 2];
        sum  += gSsaoIn.SampleLevel(gLinear, suv, 0) * edgeW;
        wSum += edgeW;
    }

    gSsaoOut[dtid.xy] = (wSum > 1e-5) ? (sum / wSum) : 1.0;
}
