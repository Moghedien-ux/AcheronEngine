// =====================================================================================
// Physically based bloom (dual filter, as in Call of Duty: AW):
//   DownCS : 13-tap downsample; the first level uses a Karis average (no fireflies)
//   UpCS   : 3x3 tent upsample of the coarser level added to the current level
// The result is lerped into the scene in the composite pass (energy conserving).
// =====================================================================================
#include "WorldShared.hlsli"

float KarisWeight(float3 c) { return 1.0 / (1.0 + dot(c, float3(0.2126, 0.7152, 0.0722))); }

// push: [1] source SRV  [2] destination UAV  [3] dst width  [4] dst height  [5] flags (bit0 first level)
[numthreads(8, 8, 1)]
void DownCS(uint3 id : SV_DispatchThreadID)
{
    const float2 dstSize = float2(PushF(3), PushF(4));
    if (any(float2(id.xy) >= dstSize)) return;
    Texture2D<float4> src = ResourceDescriptorHeap[PushU(1)];
    RWTexture2D<float4> dst = ResourceDescriptorHeap[PushU(2)];

    const float2 uv = (float2(id.xy) + 0.5) / dstSize;
    const float2 t = 0.5 / dstSize;  // one source texel
    float3 a = src.SampleLevel(g_LinearClamp, uv + t * float2(-2, -2), 0).rgb;
    float3 b = src.SampleLevel(g_LinearClamp, uv + t * float2( 0, -2), 0).rgb;
    float3 c = src.SampleLevel(g_LinearClamp, uv + t * float2( 2, -2), 0).rgb;
    float3 d = src.SampleLevel(g_LinearClamp, uv + t * float2(-2,  0), 0).rgb;
    float3 e = src.SampleLevel(g_LinearClamp, uv, 0).rgb;
    float3 f = src.SampleLevel(g_LinearClamp, uv + t * float2( 2,  0), 0).rgb;
    float3 g = src.SampleLevel(g_LinearClamp, uv + t * float2(-2,  2), 0).rgb;
    float3 h = src.SampleLevel(g_LinearClamp, uv + t * float2( 0,  2), 0).rgb;
    float3 i = src.SampleLevel(g_LinearClamp, uv + t * float2( 2,  2), 0).rgb;
    float3 j = src.SampleLevel(g_LinearClamp, uv + t * float2(-1, -1), 0).rgb;
    float3 k = src.SampleLevel(g_LinearClamp, uv + t * float2( 1, -1), 0).rgb;
    float3 l = src.SampleLevel(g_LinearClamp, uv + t * float2(-1,  1), 0).rgb;
    float3 m = src.SampleLevel(g_LinearClamp, uv + t * float2( 1,  1), 0).rgb;

    float3 result;
    if ((PushU(5) & 1) != 0)
    {
        // Karis average per 2x2 box group
        const float3 g0 = (j + k + l + m) * 0.25, g1 = (a + b + d + e) * 0.25, g2 = (b + c + e + f) * 0.25;
        const float3 g3 = (d + e + g + h) * 0.25, g4 = (e + f + h + i) * 0.25;
        const float w0 = KarisWeight(g0) * 0.5, w1 = KarisWeight(g1) * 0.125, w2 = KarisWeight(g2) * 0.125;
        const float w3 = KarisWeight(g3) * 0.125, w4 = KarisWeight(g4) * 0.125;
        result = (g0 * w0 + g1 * w1 + g2 * w2 + g3 * w3 + g4 * w4) / max(w0 + w1 + w2 + w3 + w4, 1e-5);
    }
    else
    {
        result = e * 0.125 + (a + c + g + i) * 0.03125 + (b + d + f + h) * 0.0625 + (j + k + l + m) * 0.125;
    }
    dst[id.xy] = float4(max(result, 0.0), 1.0);
}

// push: [1] coarser (upsampled chain) SRV  [2] current level (down chain) SRV  [3] dst UAV
//       [4] dst width  [5] dst height  [6] filter radius (in dst texels)
[numthreads(8, 8, 1)]
void UpCS(uint3 id : SV_DispatchThreadID)
{
    const float2 dstSize = float2(PushF(4), PushF(5));
    if (any(float2(id.xy) >= dstSize)) return;
    Texture2D<float4> low  = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float4> high = ResourceDescriptorHeap[PushU(2)];
    RWTexture2D<float4> dst = ResourceDescriptorHeap[PushU(3)];

    const float2 uv = (float2(id.xy) + 0.5) / dstSize;
    const float2 r = PushF(6) / dstSize;
    float3 s = low.SampleLevel(g_LinearClamp, uv, 0).rgb * 4.0;
    s += (low.SampleLevel(g_LinearClamp, uv + float2(-r.x, 0), 0).rgb + low.SampleLevel(g_LinearClamp, uv + float2(r.x, 0), 0).rgb +
          low.SampleLevel(g_LinearClamp, uv + float2(0, -r.y), 0).rgb + low.SampleLevel(g_LinearClamp, uv + float2(0, r.y), 0).rgb) * 2.0;
    s += low.SampleLevel(g_LinearClamp, uv + float2(-r.x, -r.y), 0).rgb + low.SampleLevel(g_LinearClamp, uv + float2(r.x, -r.y), 0).rgb +
         low.SampleLevel(g_LinearClamp, uv + float2(-r.x, r.y), 0).rgb + low.SampleLevel(g_LinearClamp, uv + float2(r.x, r.y), 0).rgb;
    const float3 coarse = s / 16.0;
    const float3 current = high.Load(int3(id.xy, 0)).rgb;
    // Average the levels so the final chain stays normalised (energy conserving).
    dst[id.xy] = float4(lerp(current, coarse, 0.5), 1.0);
}
