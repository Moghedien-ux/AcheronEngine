// =====================================================================================
// Local exposure (T20.2): dark and bright regions of the picture are brought a little nearer to the middle, as eyes do when they
// look around. The regions come from a guided filter (He, Sun, Tang: Guided Image Filtering, ECCV 2010) over log2 luminance at an
// eighth of the resolution: inside a region it gives the mean, so texture keeps its contrast; across a strong edge it follows the
// edge, so there is no halo. The composite asks for base = a * own log luminance + b and changes the exposure by it.
//   DownCS : mean of log2 luminance and of its square over 8x8 pixels
//   BlurCS : 25 taps in one direction; when told so it makes a and b out of the two means at the end
// =====================================================================================
#include "WorldShared.hlsli"

// push: [1] HDR SRV  [2] destination UAV  [3] width  [4] height
[numthreads(8, 8, 1)]
void DownCS(uint3 id : SV_DispatchThreadID)
{
    const uint2 size = uint2(PushU(3), PushU(4));
    if (any(id.xy >= size)) return;
    Texture2D<float4> hdr = ResourceDescriptorHeap[PushU(1)];
    RWTexture2D<float2> dst = ResourceDescriptorHeap[PushU(2)];
    float2 sum = 0.0;
    for (uint y = 0; y < 4; ++y)
        for (uint x = 0; x < 4; ++x)
        {
            const float3 c = hdr.SampleLevel(g_LinearClamp, (float2(id.xy) + (float2(x, y) + 0.5) * 0.25) / float2(size), 0).rgb;
            const float l = clamp(log2(max(dot(c, float3(0.2126, 0.7152, 0.0722)), 1e-6)), -14.0, 12.0);
            sum += float2(l, l * l);
        }
    dst[id.xy] = sum / 16.0;
}

// push: [1] source SRV  [2] destination UAV  [3] width  [4] height  [5] direction x  [6] direction y  [7] 1 = make a and b
[numthreads(8, 8, 1)]
void BlurCS(uint3 id : SV_DispatchThreadID)
{
    const int2 size = int2(PushU(3), PushU(4)), step = int2(PushU(5), PushU(6));
    if (any(int2(id.xy) >= size)) return;
    Texture2D<float2> src = ResourceDescriptorHeap[PushU(1)];
    RWTexture2D<float2> dst = ResourceDescriptorHeap[PushU(2)];
    float2 sum = 0.0;
    float weight = 0.0;
    for (int i = -12; i <= 12; ++i)
    {
        const int2 p = int2(id.xy) + step * i;
        if (any(p < 0) || any(p >= size)) continue;
        const float w = exp2(-float(i * i) / 40.0);
        sum += src.Load(int3(p, 0)) * w;
        weight += w;
    }
    float2 m = sum / weight;
    if (PushU(7) != 0u)
    {
        const float variance = max(m.y - m.x * m.x, 0.0);
        const float a = variance / (variance + 0.8);  // differences of less than about one stop count as texture
        m = float2(a, m.x * (1.0 - a));
    }
    dst[id.xy] = m;
}
