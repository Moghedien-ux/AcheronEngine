// =====================================================================================
// Histogram auto-exposure.
//   HistogramCS : 256-bin log2-luminance histogram (groupshared atomics, then global)
//   ExposureCS  : weighted mean of the histogram with the darkest/brightest tails trimmed,
//                 temporally adapted (separate speeds for brightening / darkening).
// Exposure state (ByteAddressBuffer, 16 bytes): [0] adapted luminance, [1] exposure.
// Range: log2 luminance in [kMinLog, kMinLog + kLogRange].
// =====================================================================================
#include "WorldShared.hlsli"

static const float kMinLog = -10.0;
static const float kLogRange = 22.0;
static const uint kBins = 256;

groupshared uint gs_Bins[kBins];

// push: [2] histogram UAV
[numthreads(256, 1, 1)]
void ClearHistogramCS(uint gi : SV_GroupIndex)
{
    RWByteAddressBuffer histogram = ResourceDescriptorHeap[PushU(2)];
    histogram.Store(gi * 4, 0);
}

// push: [1] HDR SRV  [2] histogram UAV  [3] width  [4] height. One pixel of 2x2 (T20.2): shares are what counts.
[numthreads(16, 16, 1)]
void HistogramCS(uint3 id : SV_DispatchThreadID, uint gi : SV_GroupIndex)
{
    gs_Bins[gi] = 0;
    GroupMemoryBarrierWithGroupSync();

    const uint2 size = uint2(PushU(3), PushU(4));
    const uint2 px = id.xy * 2u;
    if (all(px < size))
    {
        Texture2D<float4> hdr = ResourceDescriptorHeap[PushU(1)];
        const float3 c = hdr.Load(int3(px, 0)).rgb;
        const float lum = dot(c, float3(0.2126, 0.7152, 0.0722));
        uint bin = 0;
        if (lum > 1e-5) bin = uint(saturate((log2(lum) - kMinLog) / kLogRange) * 254.0 + 1.0);
        InterlockedAdd(gs_Bins[bin], 1);
    }
    GroupMemoryBarrierWithGroupSync();

    RWByteAddressBuffer histogram = ResourceDescriptorHeap[PushU(2)];
    if (gs_Bins[gi] != 0) histogram.InterlockedAdd(gi * 4, gs_Bins[gi]);
}

// push: [1] histogram UAV  [2] exposure state UAV  [3] pixel count  [4] dt  [5] flags (bit0 reset)
//       [6] exposure compensation multiplier  [7] min luminance  [8] max luminance
//       [9] stops below the minimum that the eye can still open at most, 0 = none (T20.2)
groupshared float gs_Counts[kBins];

[numthreads(256, 1, 1)]
void ExposureCS(uint gi : SV_GroupIndex)
{
    RWByteAddressBuffer histogram = ResourceDescriptorHeap[PushU(1)];
    RWByteAddressBuffer state     = ResourceDescriptorHeap[PushU(2)];
    gs_Counts[gi] = float(histogram.Load(gi * 4));
    GroupMemoryBarrierWithGroupSync();

    if (gi != 0) return;

    // Ignore black pixels (bin 0) and trim the darkest 40% / brightest 5%.
    float total = 0.0;
    for (uint b = 1; b < kBins; ++b) total += gs_Counts[b];
    const float lowCut = total * 0.40, highCut = total * 0.95;
    float acc = 0.0, wsum = 0.0, lsum = 0.0;
    for (uint k = 1; k < kBins; ++k)
    {
        const float n = gs_Counts[k];
        const float lo = max(acc, lowCut), hi = min(acc + n, highCut);
        const float inside = max(hi - lo, 0.0);
        acc += n;
        const float logLum = (float(k) - 1.0) / 254.0 * kLogRange + kMinLog;
        lsum += inside * logLum;
        wsum += inside;
    }
    const float lum = wsum > 0.0 ? exp2(lsum / wsum) : (PushF(9) > 0.0 ? 0.0 : 0.18);
    float target = clamp(lum, PushF(7), PushF(8));
    // Below the minimum the eye keeps up at first (twilight), then less and less: the night looks like night and can still be seen.
    if (lum < PushF(7)) target = PushF(7) * exp2(-PushF(9) * (1.0 - exp2(log2(max(lum / PushF(7), 1.0 / 4096.0)) / 3.4)));

    const bool reset = (PushU(5) & 1) != 0;
    float adapted = asfloat(state.Load(0));
    if (reset || !(adapted > 0.0) || isinf(adapted))
    {
        adapted = target;
    }
    else
    {
        const float speed = target > adapted ? 3.0 : 1.2;  // brighten faster than darken
        adapted += (target - adapted) * (1.0 - exp(-PushF(4) * speed));
    }
    const float exposure = 0.18 / max(adapted, 1e-5) * PushF(6);
    state.Store2(0, uint2(asuint(adapted), asuint(exposure)));
}
