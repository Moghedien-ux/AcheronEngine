// Acheron Engine 15.0 — Analytical horizon-angle GTAO + Coupled Multi-Bounce SSGI (cs_6_0)
// Computes cosine-weighted horizon AO integrals simultaneously with nearby indirect radiance
// bounce (SSGI) from previous-frame HDR lighting, plus joint 5-tap bilateral depth blur.

cbuffer SsaoCB : register(b0)
{
    row_major float4x4 gInvProj;
    row_major float4x4 gView;
    float4 gTexSizeAndRadius; // xy: width/height, z: worldRadius, w: aoIntensity
    float4 gBlurDirAndDepth;  // xy: blur direction (1/w, 0) or (0, 1/h), z: bias, w: ssgiStrength
    row_major float4x4 gInvViewProj;
    row_major float4x4 gPrevViewProj;
    row_major float4x4 gInvView;
};

Texture2D<float>    gDepthTex        : register(t0);
Texture2D<float4>   gSsaoIn          : register(t1);
Texture2D<float4>   gGBufNormalRough : register(t2);
Texture2D<float4>   gPrevLitHdr      : register(t3);
Texture2D<float4>   gSsgiIn          : register(t4);
RWTexture2D<float4> gSsaoOut         : register(u0);
RWTexture2D<float4> gSsgiOut         : register(u1);
SamplerState        gLinear          : register(s0);

static const float kPi     = 3.14159265359;
static const float kHalfPi = 1.57079632679;

float3 ReconstructViewPos(float2 uv, float depth)
{
    float4 ndc = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0);
    float4 vp  = mul(ndc, gInvProj);
    return vp.xyz / max(vp.w, 1e-5);
}

float3 SampleReprojectedPrevHdr(float2 curUv, float curDepth)
{
    float4 ndc      = float4(curUv.x * 2.0 - 1.0, 1.0 - curUv.y * 2.0, curDepth, 1.0);
    float4 wp4      = mul(ndc, gInvViewProj);
    float3 wp       = wp4.xyz / max(abs(wp4.w), 1e-5) * (wp4.w >= 0.0 ? 1.0 : -1.0);
    float4 prevClip = mul(float4(wp, 1.0), gPrevViewProj);
    if (prevClip.w <= 1e-4) return float3(0.0, 0.0, 0.0);
    float2 prevUv   = float2(prevClip.x / prevClip.w * 0.5 + 0.5, 0.5 - prevClip.y / prevClip.w * 0.5);
    if (prevUv.x < 0.002 || prevUv.x > 0.998 || prevUv.y < 0.002 || prevUv.y > 0.998)
        return float3(0.0, 0.0, 0.0);
    return clamp(gPrevLitHdr.SampleLevel(gLinear, prevUv, 0).rgb, 0.0, 3.2);
}

float InterleavedGradientNoise(float2 px)
{
    return frac(52.9829189 * frac(dot(px, float2(0.06711056, 0.00583715))));
}

float IntegrateHorizonArc(float h1, float h2, float n)
{
    float sinN = sin(n);
    float cosN = cos(n);
    float a1 = 0.25 * (-cos(2.0 * h1 - n) + cosN + 2.0 * h1 * sinN);
    float a2 = 0.25 * (-cos(2.0 * h2 - n) + cosN + 2.0 * h2 * sinN);
    return saturate(a1 + a2);
}

[numthreads(8, 8, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID)
{
    uint2 dim = uint2(gTexSizeAndRadius.xy);
    if (dtid.x >= dim.x || dtid.y >= dim.y) return;

    uint2 fullDim = uint2(1u, 1u);
    gDepthTex.GetDimensions(fullDim.x, fullDim.y);
    uint2  fullPx = min(dtid.xy * 2u, fullDim - 1u);
    float2 uv     = (float2(fullPx) + 0.5) / float2(fullDim);
    float  d0     = gDepthTex.Load(int3(fullPx, 0));
    if (d0 >= 0.9999)
    {
        gSsaoOut[dtid.xy] = float4(0.0, 1.0, 0.0, 1.0);
        gSsgiOut[dtid.xy] = float4(0.0, 0.0, 0.0, 1.0);
        return;
    }

    float3 P   = ReconstructViewPos(uv, d0);
    float3 V   = normalize(-P);
    float2 px  = 1.0 / gTexSizeAndRadius.xy;

    float3 worldN = gGBufNormalRough.Load(int3(fullPx, 0)).xyz;
    float3 N;
    if (dot(worldN, worldN) > 1e-3)
    {
        N = normalize(mul(float4(normalize(worldN), 0.0), gView).xyz);
    }
    else
    {
        float3 Px = ReconstructViewPos(uv + float2(px.x, 0.0), gDepthTex.SampleLevel(gLinear, uv + float2(px.x, 0.0), 0));
        float3 Py = ReconstructViewPos(uv + float2(0.0, px.y), gDepthTex.SampleLevel(gLinear, uv + float2(0.0, px.y), 0));
        N = normalize(cross(Py - P, Px - P));
    }
    if (dot(N, V) < 0.0) N = normalize(N - V * (dot(N, V) - 0.02));

    float worldRad      = max(gTexSizeAndRadius.z, 0.35);
    float screenRad     = clamp((worldRad / max(P.z, 0.45)) * 0.48, 4.0 * max(px.x, px.y), 0.085);
    float ignAngle      = InterleavedGradientNoise(float2(dtid.xy)) * kPi;
    float ignStep       = InterleavedGradientNoise(float2(dtid.xy) + float2(17.0, 31.0));
    float falloffEnd    = worldRad * 1.65;
    float falloffStart  = falloffEnd * 0.42;
    float thicknessBias = saturate(gBlurDirAndDepth.z * 2.5);
    bool  evalSsgi      = (gBlurDirAndDepth.w > 0.001);

    const int kNumSlices = 4;
    const int kNumSteps  = 4;
    float  visibilitySum = 0.0;
    float3 bentNormalVS  = float3(0.0, 0.0, 0.0);
    float3 ssgiAccum     = float3(0.0, 0.0, 0.0);
    float  ssgiWeightSum = 0.0;

    [unroll]
    for (int slice = 0; slice < kNumSlices; ++slice)
    {
        float phi = ignAngle + float(slice) * (kPi / float(kNumSlices));
        float2 omega = float2(cos(phi), sin(phi));

        float3 sliceDirVS = float3(omega.x, -omega.y, 0.0);
        float3 orthoDir   = sliceDirVS - dot(sliceDirVS, V) * V;
        float3 sliceTan   = (dot(orthoDir, orthoDir) > 1e-6) ? normalize(orthoDir) : sliceDirVS;
        float3 axisVec    = cross(sliceDirVS, V);
        float3 projN      = N - axisVec * dot(N, axisVec);
        float  projNLen   = max(length(projN), 1e-4);
        float  cosNorm    = clamp(dot(projN, V) / projNLen, -1.0, 1.0);
        float  signN      = sign(dot(projN, sliceTan));
        float  nAngle     = signN * acos(cosNorm);

        float cosH1 = -1.0;
        float cosH2 = -1.0;

        [unroll]
        for (int step = 0; step < kNumSteps; ++step)
        {
            float sFrac = (float(step) + 0.35 + ignStep * 0.55) / float(kNumSteps);
            float2 stepOff = omega * (screenRad * sFrac * sFrac);

            // Positive side
            float2 uv1 = clamp(uv + stepOff, px, 1.0 - px);
            float  d1  = gDepthTex.SampleLevel(gLinear, uv1, 0);
            if (d1 < 0.9999)
            {
                float3 D1    = ReconstructViewPos(uv1, d1) - P;
                float  dist1 = length(D1);
                if (dist1 > 1e-3 && dist1 < falloffEnd)
                {
                    float3 dir1 = D1 / dist1;
                    float w1    = saturate((falloffEnd - dist1) / max(falloffEnd - falloffStart, 1e-3));
                    float c1    = dot(dir1, V) - thicknessBias * 0.08;
                    cosH1 = max(cosH1, lerp(-1.0, c1, w1));
                    if (evalSsgi)
                    {
                        float nDot1 = saturate(dot(dir1, N) - 0.04);
                        if (nDot1 > 0.0)
                        {
                            float3 rad1 = SampleReprojectedPrevHdr(uv1, d1);
                            float  bw1  = nDot1 * w1;
                            ssgiAccum     += rad1 * bw1;
                            ssgiWeightSum += bw1;
                        }
                    }
                }
            }

            // Negative side
            float2 uv2 = clamp(uv - stepOff, px, 1.0 - px);
            float  d2  = gDepthTex.SampleLevel(gLinear, uv2, 0);
            if (d2 < 0.9999)
            {
                float3 D2    = ReconstructViewPos(uv2, d2) - P;
                float  dist2 = length(D2);
                if (dist2 > 1e-3 && dist2 < falloffEnd)
                {
                    float3 dir2 = D2 / dist2;
                    float w2    = saturate((falloffEnd - dist2) / max(falloffEnd - falloffStart, 1e-3));
                    float c2    = dot(dir2, V) - thicknessBias * 0.08;
                    cosH2 = max(cosH2, lerp(-1.0, c2, w2));
                    if (evalSsgi)
                    {
                        float nDot2 = saturate(dot(dir2, N) - 0.04);
                        if (nDot2 > 0.0)
                        {
                            float3 rad2 = SampleReprojectedPrevHdr(uv2, d2);
                            float  bw2  = nDot2 * w2;
                            ssgiAccum     += rad2 * bw2;
                            ssgiWeightSum += bw2;
                        }
                    }
                }
            }
        }

        float h1 = nAngle + min(acos(clamp(cosH1, -1.0, 1.0)) - nAngle, kHalfPi);
        float h2 = nAngle - min(acos(clamp(cosH2, -1.0, 1.0)) + nAngle, kHalfPi);
        h1 = clamp(h1, nAngle - kHalfPi, nAngle + kHalfPi);
        h2 = clamp(h2, nAngle - kHalfPi, nAngle + kHalfPi);

        float sliceVis = projNLen * IntegrateHorizonArc(h1, h2, nAngle);
        visibilitySum += sliceVis;

        float  bentAngle   = 0.5 * (h1 + h2);
        float3 sliceBentVS = normalize(sliceTan * sin(bentAngle) + V * cos(bentAngle));
        bentNormalVS += sliceBentVS * max(sliceVis, 0.05);
    }

    float visibility = saturate(visibilitySum / float(kNumSlices));
    float aoOut      = pow(visibility, max(gTexSizeAndRadius.w, 0.25));
    float3 bentVS    = (dot(bentNormalVS, bentNormalVS) > 1e-5) ? normalize(bentNormalVS) : N;
    bentVS           = normalize(lerp(bentVS, N, saturate(visibility * 0.35)));
    float3 bentWorld = normalize(mul(float4(bentVS, 0.0), gInvView).xyz);

    float3 ssgiColor = (evalSsgi && ssgiWeightSum > 1e-4)
        ? (ssgiAccum / max(ssgiWeightSum + 2.0, 2.0)) * (1.0 - visibility * 0.35 + 0.35)
        : float3(0.0, 0.0, 0.0);

    gSsaoOut[dtid.xy] = float4(bentWorld, aoOut);
    gSsgiOut[dtid.xy] = float4(ssgiColor, 1.0);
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
        gSsaoOut[dtid.xy] = float4(0.0, 1.0, 0.0, 1.0);
        gSsgiOut[dtid.xy] = float4(0.0, 0.0, 0.0, 1.0);
        return;
    }

    float4 aoBentSum = float4(0.0, 0.0, 0.0, 0.0);
    float3 giSum     = float3(0.0, 0.0, 0.0);
    float  wSum      = 0.0;
    bool   blurGi    = (gBlurDirAndDepth.w > 0.001);
    static const float weights[5] = { 0.06, 0.24, 0.40, 0.24, 0.06 };
    [unroll]
    for (int i = -2; i <= 2; ++i)
    {
        float2 suv = clamp(uv + gBlurDirAndDepth.xy * (float)i * 1.4, 0.001, 0.999);
        float sd = gDepthTex.SampleLevel(gLinear, suv, 0);
        float depthDiff = abs(centerDepth - sd);
        float edgeW = exp(-depthDiff * 2400.0) * weights[i + 2];
        aoBentSum += gSsaoIn.SampleLevel(gLinear, suv, 0) * edgeW;
        if (blurGi)
            giSum += gSsgiIn.SampleLevel(gLinear, suv, 0).rgb * edgeW;
        wSum += edgeW;
    }

    if (wSum > 1e-5)
    {
        float3 normBent = (dot(aoBentSum.rgb, aoBentSum.rgb) > 1e-6) ? normalize(aoBentSum.rgb) : float3(0.0, 1.0, 0.0);
        gSsaoOut[dtid.xy] = float4(normBent, saturate(aoBentSum.a / wSum));
        gSsgiOut[dtid.xy] = blurGi ? float4(giSum / wSum, 1.0) : float4(0.0, 0.0, 0.0, 1.0);
    }
    else
    {
        gSsaoOut[dtid.xy] = float4(0.0, 1.0, 0.0, 1.0);
        gSsgiOut[dtid.xy] = float4(0.0, 0.0, 0.0, 1.0);
    }
}
