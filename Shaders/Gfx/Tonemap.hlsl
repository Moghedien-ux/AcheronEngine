// =====================================================================================
// Fullscreen tonemap / output transform.
// push: [1] HDR scene SRV, [2] output mode (0 = SDR sRGB, 1 = HDR10 PQ, 2 = scRGB),
//       [3] exposure (float bits), [4] paper white nits (float), [5] display peak nits (float)
// =====================================================================================
#include "GfxBindless.hlsli"

struct FSOut
{
    float4 position : SV_Position;
    float2 uv       : TEXCOORD0;
};

// Single oversized triangle covering the viewport — no vertex buffer.
FSOut FullscreenVS(uint id : SV_VertexID)
{
    FSOut o;
    o.uv       = float2((id << 1) & 2, id & 2);
    o.position = float4(o.uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);
    return o;
}

float3 AcesFitted(float3 x)
{
    // Krzysztof Narkowicz's ACES filmic curve fit.
    return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14));
}

float3 Rec709ToRec2020(float3 c)
{
    return float3(dot(float3(0.6274, 0.3293, 0.0433), c),
                  dot(float3(0.0691, 0.9195, 0.0114), c),
                  dot(float3(0.0164, 0.0880, 0.8956), c));
}

float3 LinearToPQ(float3 nits)
{
    const float m1 = 0.1593017578125, m2 = 78.84375;
    const float c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;
    const float3 y  = pow(saturate(nits / 10000.0), m1);
    return pow((c1 + c2 * y) / (1.0 + c3 * y), m2);
}

float4 TonemapPS(FSOut i) : SV_Target0
{
    Texture2D<float4> scene = ResourceDescriptorHeap[PushU(1)];
    const uint mode       = PushU(2);
    const float exposure  = PushF(3);
    const float paper     = PushF(4);
    const float peak      = PushF(5);

    float3 c = scene.SampleLevel(g_PointClamp, i.uv, 0).rgb * exposure;

    // Subtle vignette
    const float2 d = i.uv - 0.5;
    c *= 1.0 - 0.35 * dot(d, d);

    if (mode == 0)
    {
        return float4(AcesFitted(c), 1.0);  // the _SRGB render target view applies the OETF
    }

    // HDR: keep mid-tones at paper white, roll highlights off towards the display peak.
    const float3 nits = c * paper;
    const float3 mapped = nits / (1.0 + nits / peak);
    if (mode == 1)
    {
        return float4(LinearToPQ(Rec709ToRec2020(mapped)), 1.0);
    }
    return float4(mapped / 80.0, 1.0);  // scRGB: 1.0 == 80 nits, Rec.709 primaries
}
