// Acheron Engine 18.0 — SVGF Temporal Reprojection + Normal/Depth Bilateral 5x5 A-Trous Spatial Denoiser

cbuffer RtGiCB : register(b0)
{
    row_major float4x4 gInvViewProj;
    row_major float4x4 gViewProj;
    float4 gCameraPosAndTime;
    float4 gSunDirAndSoftness;
    float4 gRtParams;
    float4 gTexSizeAndStep; // xy: rtWidth, rtHeight, z: stepSize (1.0 or 2.0), w: rtReflEnable
    float4 gLocalLightPosAndRange;
    row_major float4x4 gPrevViewProj;
    float4 gSvgfParams;     // x: historyValid, y: temporalAlpha, z: normalEdgePower, w: isShadowPass
};

Texture2D<float>    gDepthTex        : register(t0);
Texture2D<float4>   gRtIn            : register(t1);
Texture2D<float4>   gGBufNormalRough : register(t2);
Texture2D<float2>   gVelocityTex     : register(t3);
Texture2D<float4>   gPrevRtHistory   : register(t4);
RWTexture2D<float4> gRtOut           : register(u0);
SamplerState        gLinear          : register(s0);

float3 ReconstructWorldSvgf(float2 uv, float depth)
{
    float4 ndc = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0);
    float4 wp  = mul(ndc, gInvViewProj);
    return wp.xyz / max(abs(wp.w), 1e-5) * (wp.w >= 0.0 ? 1.0 : -1.0);
}

[numthreads(8, 8, 1)]
void CSTemporalAccum(uint3 dtid : SV_DispatchThreadID)
{
    uint2 dim = uint2(gTexSizeAndStep.xy + 0.5);
    if (dtid.x >= dim.x || dtid.y >= dim.y) return;

    float4 centerVal = gRtIn[dtid.xy];
    uint2 fullDim = uint2(1u, 1u);
    gDepthTex.GetDimensions(fullDim.x, fullDim.y);
    uint2  fullPx      = min(dtid.xy * 2u, fullDim - 1u);
    float  centerDepth = gDepthTex.Load(int3(fullPx, 0));

    if (centerDepth >= 0.99985 || centerVal.a < 0.05)
    {
        float4 skyFallback = (gSvgfParams.w > 0.5) ? float4(1.0, 1.0, 1.0, 0.0) : float4(centerVal.rgb, 0.0);
        gRtOut[dtid.xy] = skyFallback;
        return;
    }

    if (gSvgfParams.x < 0.5)
    {
        gRtOut[dtid.xy] = float4(centerVal.rgb, 1.0);
        return;
    }

    float3 rawCenterN = gGBufNormalRough.Load(int3(fullPx, 0)).xyz;
    float3 centerN    = (dot(rawCenterN, rawCenterN) > 1e-4) ? normalize(rawCenterN) : float3(0.0, 1.0, 0.0);

    // 3x3 normal- and depth-guided neighborhood moments for variance clamping
    float3 m1   = float3(0.0, 0.0, 0.0);
    float3 m2   = float3(0.0, 0.0, 0.0);
    float  wCnt = 0.0;
    [unroll]
    for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx)
        {
            int2 sp  = clamp(int2(dtid.xy) + int2(dx, dy), int2(0, 0), int2(dim) - 1);
            int2 sfp = clamp(sp * 2, int2(0, 0), int2(fullDim) - 1);
            float4 sv = gRtIn[sp];
            if (sv.a < 0.05) continue;

            float  sd = gDepthTex.Load(int3(sfp, 0));
            if (abs(centerDepth - sd) > 0.008) continue;

            float3 snRaw = gGBufNormalRough.Load(int3(sfp, 0)).xyz;
            float3 sn    = (dot(snRaw, snRaw) > 1e-4) ? normalize(snRaw) : centerN;
            if (dot(centerN, sn) < 0.65) continue;

            m1   += sv.rgb;
            m2   += sv.rgb * sv.rgb;
            wCnt += 1.0;
        }
    }
    float3 mean  = (wCnt > 0.5) ? (m1 / wCnt) : centerVal.rgb;
    float3 sigma = (wCnt > 0.5) ? sqrt(max(m2 / wCnt - mean * mean, 0.0)) : float3(0.08, 0.08, 0.08);

    float2 uv      = (float2(dtid.xy) + 0.5) / max(gTexSizeAndStep.xy, float2(1.0, 1.0));
    float2 fullUv  = (float2(fullPx) + 0.5) / float2(fullDim);
    float2 objVel  = gVelocityTex.Load(int3(fullPx, 0));
    float3 wp      = ReconstructWorldSvgf(fullUv, centerDepth);
    float4 pClip   = mul(float4(wp, 1.0), gPrevViewProj);
    float2 pNdc    = pClip.xy / max(abs(pClip.w), 1e-5);
    float2 camPrev = float2(pNdc.x * 0.5 + 0.5, 0.5 - pNdc.y * 0.5);
    float2 camVel  = fullUv - camPrev;
    float2 vel     = (dot(objVel, objVel) > 1e-12) ? objVel : camVel;
    float2 prevUv  = uv - vel;

    if (pClip.w > 0.0 && prevUv.x >= 0.002 && prevUv.x <= 0.998 && prevUv.y >= 0.002 && prevUv.y <= 0.998)
    {
        float4 hist = gPrevRtHistory.SampleLevel(gLinear, prevUv, 0);
        if (hist.a > 0.1)
        {
            float3 boxMin      = max(mean - sigma * 1.55, 0.0);
            float3 boxMax      = mean + sigma * 1.55;
            float3 clampedHist = clamp(hist.rgb, boxMin, boxMax);
            float  speedPx     = length(vel * gTexSizeAndStep.xy);
            float  alpha       = clamp(gSvgfParams.y + speedPx * 0.06, 0.08, 0.65);
            gRtOut[dtid.xy] = float4(lerp(clampedHist, centerVal.rgb, alpha), 1.0);
            return;
        }
    }

    gRtOut[dtid.xy] = float4(centerVal.rgb, 1.0);
}

[numthreads(8, 8, 1)]
void CSDenoise(uint3 dtid : SV_DispatchThreadID)
{
    uint2 dim = uint2(gTexSizeAndStep.xy + 0.5);
    if (dtid.x >= dim.x || dtid.y >= dim.y) return;

    float2 invDim = 1.0 / max(gTexSizeAndStep.xy, float2(1.0, 1.0));
    float2 uv = (float2(dtid.xy) + 0.5) * invDim;

    float centerDepth = gDepthTex.SampleLevel(gLinear, uv, 0);
    float4 centerVal  = gRtIn.SampleLevel(gLinear, uv, 0);

    if (centerDepth >= 0.99985)
    {
        gRtOut[dtid.xy] = (gSvgfParams.w > 0.5) ? float4(1.0, 1.0, 1.0, 0.0) : float4(0.0, 0.0, 0.0, 0.0);
        return;
    }
    if (centerVal.a < 0.05)
    {
        gRtOut[dtid.xy] = float4(centerVal.rgb, 0.0);
        return;
    }

    float3 rawCenterN = gGBufNormalRough.SampleLevel(gLinear, uv, 0).xyz;
    float3 centerN    = (dot(rawCenterN, rawCenterN) > 1e-4) ? normalize(rawCenterN) : float3(0.0, 1.0, 0.0);
    float  normPow    = max(gSvgfParams.z, 8.0);

    float stepPx = max(gTexSizeAndStep.z, 1.0);
    float3 accum = 0.0;
    float  wSum  = 0.0;

    // 5x5 A-Trous edge-preserving normal + depth bilateral filter
    static const float kW5[5] = { 0.0625, 0.25, 0.375, 0.25, 0.0625 };

    [unroll]
    for (int dy = -2; dy <= 2; ++dy)
    {
        [unroll]
        for (int dx = -2; dx <= 2; ++dx)
        {
            float2 suv = clamp(uv + float2(dx, dy) * invDim * stepPx, invDim * 0.5, 1.0 - invDim * 0.5);
            float  sd  = gDepthTex.SampleLevel(gLinear, suv, 0);
            float4 sv  = gRtIn.SampleLevel(gLinear, suv, 0);

            if (sv.a < 0.05) continue;

            float3 sNRaw = gGBufNormalRough.SampleLevel(gLinear, suv, 0).xyz;
            float3 sN    = (dot(sNRaw, sNRaw) > 1e-4) ? normalize(sNRaw) : centerN;

            float depthDiff = abs(centerDepth - sd);
            float depthW    = exp(-depthDiff * 2400.0);
            float normalW   = pow(saturate(dot(centerN, sN)), normPow);
            float w         = kW5[dx + 2] * kW5[dy + 2] * depthW * normalW;

            accum += sv.rgb * w;
            wSum  += w;
        }
    }

    float3 result = (wSum > 1e-5) ? (accum / wSum) : centerVal.rgb;
    gRtOut[dtid.xy] = float4(result, 1.0);
}
