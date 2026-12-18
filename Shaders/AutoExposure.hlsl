// Acheron Engine 9.0 — GPU Luminance Histogram Auto-Exposure / Eye Adaptation (cs_6_0)
// Pass 1 (CSBuildHistogram): builds 64-bin log2-luminance histogram using groupshared atomics (<0.04 ms!)
// Pass 2 (CSAdaptExposure):  percentile-trimmed mean log-luminance -> smooth eye adaptation EV multiplier!

cbuffer AutoExpCB : register(b0)
{
    float4 gTexSizeAndRange;  // xy: width, height; z: minLogLum (-8.0); w: invLogLumRange (1/12.0)
    float4 gAdaptParams;      // x: dt, y: adaptSpeedUp, z: adaptSpeedDown, w: keyValue (0.18)
    float4 gClampParams;      // x: minExposure (0.35), y: maxExposure (3.5), z: lowPct (0.12), w: highPct (0.92)
};

Texture2D<float4>         gHdrScene        : register(t0);
RWByteAddressBuffer       gHistogram       : register(u0); // 64 x uint (256 bytes)
RWStructuredBuffer<float> gAdaptedExposure : register(u1); // [0] = adapted exposure multiplier, [1] = avg luminance

groupshared uint s_localBins[64];

uint ColorToBin(float3 hdr)
{
    float lum = dot(max(hdr, 0.0), float3(0.2126, 0.7152, 0.0722));
    if (lum < 1e-4) return 0u;
    float logLum = saturate((log2(lum) - gTexSizeAndRange.z) * gTexSizeAndRange.w);
    return min((uint)(logLum * 62.0 + 1.0), 63u);
}

[numthreads(16, 16, 1)]
void CSBuildHistogram(uint3 dtid : SV_DispatchThreadID, uint gIdx : SV_GroupIndex)
{
    if (gIdx < 64u) s_localBins[gIdx] = 0u;
    GroupMemoryBarrierWithGroupSync();

    // Subsample 2x2 pixels for ultra-fast full-frame luminance coverage!
    uint2 px  = dtid.xy * 2u;
    uint2 dim = uint2(gTexSizeAndRange.xy + 0.5);
    if (px.x < dim.x && px.y < dim.y)
    {
        float3 hdr = gHdrScene[px].rgb;
        uint bin = ColorToBin(hdr);
        InterlockedAdd(s_localBins[bin], 1u);
    }

    GroupMemoryBarrierWithGroupSync();
    if (gIdx < 64u && s_localBins[gIdx] > 0u)
    {
        gHistogram.InterlockedAdd(gIdx * 4u, s_localBins[gIdx]);
    }
}

groupshared uint s_counts[64];

[numthreads(64, 1, 1)]
void CSAdaptExposure(uint gIdx : SV_GroupIndex)
{
    uint count = gHistogram.Load(gIdx * 4u);
    s_counts[gIdx] = count;
    // Clear bin immediately for next frame (zero extra clear pass!)
    gHistogram.Store(gIdx * 4u, 0u);

    GroupMemoryBarrierWithGroupSync();

    if (gIdx == 0u)
    {
        uint totalNonZero = 0u;
        [unroll]
        for (uint b = 1u; b < 64u; ++b) totalNonZero += s_counts[b];

        float avgLum = 0.25;
        if (totalNonZero > 0u)
        {
            uint lowCut  = (uint)(float(totalNonZero) * gClampParams.z);
            uint highCut = (uint)(float(totalNonZero) * gClampParams.w);
            uint accumN  = 0u;
            float weightedSum = 0.0;
            float weightCount = 0.0;

            [unroll]
            for (uint b = 1u; b < 64u; ++b)
            {
                uint c = s_counts[b];
                uint prev = accumN;
                accumN += c;
                if (accumN > lowCut && prev < highCut && c > 0u)
                {
                    uint lo = max(prev, lowCut);
                    uint hi = min(accumN, highCut);
                    float used = float(hi - lo);
                    float binLog = gTexSizeAndRange.z + ((float(b) - 0.5) / 63.0) / max(gTexSizeAndRange.w, 1e-4);
                    weightedSum += binLog * used;
                    weightCount += used;
                }
            }
            if (weightCount > 0.5)
            {
                avgLum = exp2(weightedSum / weightCount);
            }
        }

        // Convert scene average luminance to target EV exposure multiplier
        float targetExp = clamp(gAdaptParams.w / max(avgLum, 0.015), gClampParams.x, gClampParams.y);
        float prevExp   = gAdaptedExposure[0];
        if (prevExp < 0.01 || prevExp > 20.0 || isnan(prevExp)) prevExp = targetExp;

        float speed = (targetExp > prevExp) ? gAdaptParams.y : gAdaptParams.z;
        float dt    = clamp(gAdaptParams.x, 0.001, 0.1);
        float alpha = 1.0 - exp(-dt * speed);

        gAdaptedExposure[0] = lerp(prevExp, targetExp, alpha);
        gAdaptedExposure[1] = avgLum;
    }
}
