// Acheron Engine 15.0 — Display-Resolution Temporal Super-Resolution (TSR, cs_6_0)
// Upscales rendered HDR (from 50%..100% RenderScale) to full native display resolution via
// Halton jitter compensation, Blackman-Harris spatial reconstruction, 3x3 closest-depth dilated
// per-object motion vectors, 5-tap Catmull-Rom history resampling & YCoCg variance clipping.

cbuffer TaaCB : register(b0)
{
    row_major float4x4 gInvViewProj;
    row_major float4x4 gPrevViewProj;
    float4 gScreenSizeAndInv;   // xy: display output width/height; zw: 1/outW, 1/outH
    float4 gTaaParams;          // x: blendFactor (0.10), y: resetHistory (0/1), z: motionBlurStr, w: taaEnabled
    float4 gInputSizeAndInv;    // xy: internal render width/height; zw: 1/inW, 1/inH
    float4 gJitterAndTsr;       // xy: Halton jitter (internal px), z: tsrUpscaleEnable, w: tsrSharpness
};

Texture2D<float4>   gCurrentHdr  : register(t0);
Texture2D<float4>   gHistoryHdr  : register(t1);
Texture2D<float>    gDepthTex    : register(t2);
Texture2D<float2>   gVelocityTex : register(t3);
RWTexture2D<float4> gTaaOut      : register(u0);
SamplerState        gLinear      : register(s0);

float3 RgbToYCoCg(float3 c)
{
    return float3(
         0.25 * c.r + 0.50 * c.g + 0.25 * c.b,
         0.50 * c.r              - 0.50 * c.b,
        -0.25 * c.r + 0.50 * c.g - 0.25 * c.b
    );
}

float3 YCoCgToRgb(float3 c)
{
    return float3(
        c.x + c.y - c.z,
        c.x       + c.z,
        c.x - c.y - c.z
    );
}

float3 KarisWeight(float3 c)
{
    float lum = max(0.0, dot(c, float3(0.2126, 0.7152, 0.0722)));
    return c / (1.0 + lum);
}

float3 InvKarisWeight(float3 c)
{
    float lum = max(0.0, dot(c, float3(0.2126, 0.7152, 0.0722)));
    return c / max(1.0 - min(lum, 0.995), 1e-4);
}

float3 ReconstructWorld(float2 uv, float depth)
{
    float4 ndc = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0);
    float4 wp  = mul(ndc, gInvViewProj);
    return wp.xyz / max(abs(wp.w), 1e-5) * (wp.w >= 0.0 ? 1.0 : -1.0);
}

// 5-tap optimized Catmull-Rom bicubic history lookup at full display resolution
float3 SampleHistoryCatmullRom(float2 uv, float2 texSize, float2 invTexSize)
{
    float2 samplePos = uv * texSize;
    float2 tc = floor(samplePos - 0.5) + 0.5;
    float2 f  = samplePos - tc;
    float2 f2 = f * f;
    float2 f3 = f2 * f;

    float2 w0 = f2 - 0.5 * (f3 + f);
    float2 w1 = 1.5 * f3 - 2.5 * f2 + 1.0;
    float2 w3 = 0.5 * (f3 - f2);
    float2 w2 = 1.0 - w0 - w1 - w3;

    float2 w12  = w1 + w2;
    float2 tc0  = (tc - 1.0) * invTexSize;
    float2 tc3  = (tc + 2.0) * invTexSize;
    float2 tc12 = (tc + w2 / max(w12, 1e-5)) * invTexSize;

    float3 s0 = max(gHistoryHdr.SampleLevel(gLinear, clamp(float2(tc12.x, tc0.y),  invTexSize, 1.0 - invTexSize), 0).rgb, 0.0);
    float3 s1 = max(gHistoryHdr.SampleLevel(gLinear, clamp(float2(tc0.x,  tc12.y), invTexSize, 1.0 - invTexSize), 0).rgb, 0.0);
    float3 s2 = max(gHistoryHdr.SampleLevel(gLinear, clamp(float2(tc12.x, tc12.y), invTexSize, 1.0 - invTexSize), 0).rgb, 0.0);
    float3 s3 = max(gHistoryHdr.SampleLevel(gLinear, clamp(float2(tc3.x,  tc12.y), invTexSize, 1.0 - invTexSize), 0).rgb, 0.0);
    float3 s4 = max(gHistoryHdr.SampleLevel(gLinear, clamp(float2(tc12.x, tc3.y),  invTexSize, 1.0 - invTexSize), 0).rgb, 0.0);

    float cw0 = w12.x * w0.y;
    float cw1 = w0.x  * w12.y;
    float cw2 = w12.x * w12.y;
    float cw3 = w3.x  * w12.y;
    float cw4 = w12.x * w3.y;

    float weightSum = max(cw0 + cw1 + cw2 + cw3 + cw4, 1e-5);
    return max((s0 * cw0 + s1 * cw1 + s2 * cw2 + s3 * cw3 + s4 * cw4) / weightSum, 0.0);
}

// Clip history toward neighborhood mean along the ray from mean to history
float3 ClipToAABB(float3 boxMin, float3 boxMax, float3 mean, float3 hist)
{
    float3 extents = max(0.5 * (boxMax - boxMin), float3(1e-4, 1e-4, 1e-4));
    float3 disp    = hist - mean;
    float3 unitV   = abs(disp / extents);
    float  maxComp = max(unitV.x, max(unitV.y, unitV.z));
    if (maxComp > 1.0)
        return clamp(mean + disp / maxComp, boxMin, boxMax);
    return clamp(hist, boxMin, boxMax);
}

[numthreads(8, 8, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID)
{
    uint2 outDim = uint2(gScreenSizeAndInv.xy);
    if (dtid.x >= outDim.x || dtid.y >= outDim.y) return;

    float2 invOutDim = gScreenSizeAndInv.zw;
    float2 inDim     = max(gInputSizeAndInv.xy, float2(1.0, 1.0));
    float2 invInDim  = gInputSizeAndInv.zw;
    float2 uv        = (float2(dtid.xy) + 0.5) * invOutDim;

    bool isUpscaling = (gJitterAndTsr.z > 0.5) && (abs(inDim.x - gScreenSizeAndInv.x) > 1.5 || abs(inDim.y - gScreenSizeAndInv.y) > 1.5);
    float2 inUv      = isUpscaling
        ? clamp(uv + gJitterAndTsr.xy * invInDim, invInDim * 0.5, 1.0 - invInDim * 0.5)
        : uv;
    float2 inSamplePos = inUv * inDim;
    int2   inMaxIdx    = int2(inDim) - 1;
    int2   inCenter    = clamp(int2(floor(inSamplePos)), int2(0, 0), inMaxIdx);

    float4 directCur = gCurrentHdr.SampleLevel(gLinear, inUv, 0);
    if (gTaaParams.w < 0.5 && gTaaParams.z < 0.001)
    {
        gTaaOut[dtid.xy] = directCur;
        return;
    }

    // 3x3 input-pixel neighborhood: closest-depth velocity dilation, YCoCg variance moments,
    // and sub-pixel Blackman-Harris reconstruction for crisp upscaled edges.
    float  minDepth  = 1.0;
    int2   bestPx    = inCenter;
    float3 m1        = float3(0.0, 0.0, 0.0);
    float3 m2        = float3(0.0, 0.0, 0.0);
    float3 crossAvg  = float3(0.0, 0.0, 0.0);
    float3 bhSum     = float3(0.0, 0.0, 0.0);
    float  bhW       = 0.0;

    [unroll]
    for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx)
        {
            int2 p = clamp(inCenter + int2(dx, dy), int2(0, 0), inMaxIdx);
            float d = gDepthTex[p];
            if (d < minDepth) { minDepth = d; bestPx = p; }

            float3 rawC = max(gCurrentHdr[p].rgb, 0.0);
            float3 c    = KarisWeight(rawC);
            float3 ycc  = RgbToYCoCg(c);
            m1 += ycc;
            m2 += ycc * ycc;
            if ((abs(dx) + abs(dy)) == 1) crossAvg += rawC;

            float2 tapDist = (float2(p) + 0.5) - inSamplePos;
            float  kw      = exp(-2.29 * dot(tapDist, tapDist));
            bhSum += c * kw;
            bhW   += kw;
        }
    }

    float3 curLinear = isUpscaling
        ? max(InvKarisWeight(bhSum / max(bhW, 1e-5)), 0.0)
        : max(gCurrentHdr[inCenter].rgb, 0.0);

    // Reproject using Per-Object Motion Vectors on foreground geometry, camera matrix fallback on sky
    float2 objVel    = gVelocityTex[bestPx];
    float2 bestUv    = (float2(bestPx) + 0.5) * invInDim;
    float3 worldP    = ReconstructWorld(bestUv, minDepth);
    float4 prevClip  = mul(float4(worldP, 1.0), gPrevViewProj);
    float2 prevNdc   = prevClip.xy / max(abs(prevClip.w), 1e-5);
    float2 camPrevUv = float2(prevNdc.x * 0.5 + 0.5, 0.5 - prevNdc.y * 0.5);
    float2 camVel    = bestUv - camPrevUv;
    float2 velocity  = (minDepth < 0.9997) ? ((dot(objVel, objVel) > 1e-12) ? objVel : camVel) : camVel;
    float2 prevUv    = uv - velocity;

    float3 result = curLinear;

    if (gTaaParams.w >= 0.5 && gTaaParams.y < 0.5 && prevClip.w > 0.0 &&
        prevUv.x >= 0.0 && prevUv.x <= 1.0 && prevUv.y >= 0.0 && prevUv.y <= 1.0)
    {
        float speedPixels = length(velocity * gScreenSizeAndInv.xy);
        float motionT     = saturate(speedPixels * 0.24);

        float3 mean   = m1 * (1.0 / 9.0);
        float3 sigma  = sqrt(max(m2 * (1.0 / 9.0) - mean * mean, 0.0));
        float  gamma  = lerp(isUpscaling ? 1.24 : 1.18, 0.85, motionT);
        float3 boxMin = mean - sigma * gamma;
        float3 boxMax = mean + sigma * gamma;

        float3 histRaw     = SampleHistoryCatmullRom(prevUv, gScreenSizeAndInv.xy, invOutDim);
        float3 histYcc     = ClipToAABB(boxMin, boxMax, mean, RgbToYCoCg(KarisWeight(histRaw)));
        float3 histClamped = YCoCgToRgb(histYcc);
        float3 curWeighted = KarisWeight(curLinear);

        float scaleRatio = saturate(inDim.x / max(gScreenSizeAndInv.x, 1.0));
        float baseAlpha  = isUpscaling ? (gTaaParams.x * scaleRatio) : gTaaParams.x;
        float alpha      = clamp(baseAlpha + speedPixels * 0.014, 0.055, 0.38);
        float3 blended   = lerp(histClamped, curWeighted, alpha);
        result = max(InvKarisWeight(blended), 0.0);

        // Stationary micro-detail unsharp mask scaled by TSR sharpness setting
        float sharpBase = isUpscaling ? max(gJitterAndTsr.w, 0.08) : 0.065;
        float sharpW    = sharpBase * (1.0 - motionT);
        if (sharpW > 0.002)
        {
            float3 localBlur = crossAvg * 0.25;
            result = max(result + (curLinear - localBlur) * sharpW, 0.0);
        }
    }

    // Subtle Velocity-Based Camera & Per-Object Motion Blur
    if (gTaaParams.z > 0.001 && minDepth < 0.9997)
    {
        float velLen = length(velocity);
        if (velLen > 0.0015)
        {
            float2 clampedVel = velocity * min(1.0, 0.028 / velLen) * gTaaParams.z;
            float3 mbSum = result;
            [unroll]
            for (int k = 1; k <= 4; ++k)
            {
                float t = (float(k) / 4.0 - 0.5) * 1.4;
                float2 suv = clamp(inUv + clampedVel * t, invInDim, 1.0 - invInDim);
                mbSum += max(gCurrentHdr.SampleLevel(gLinear, suv, 0).rgb, 0.0);
            }
            result = lerp(result, mbSum * 0.2, saturate(velLen * 28.0 * gTaaParams.z));
        }
    }

    gTaaOut[dtid.xy] = float4(result, directCur.a);
}
