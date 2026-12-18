// Acheron Engine 22.0 — Weighted Blended Order-Independent Transparency Composite (vs_6_0 / ps_6_0)

Texture2D<float4> gOitAccum    : register(t0);
Texture2D<float>  gOitReveal   : register(t1);
SamplerState      gLinearClamp : register(s0);

struct VSOut
{
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut VSMain(uint vid : SV_VertexID)
{
    VSOut o;
    o.uv  = float2((vid << 1) & 2, vid & 2);
    o.pos = float4(o.uv.x * 2.0 - 1.0, 1.0 - o.uv.y * 2.0, 0.0, 1.0);
    return o;
}

float4 PSMain(VSOut input) : SV_Target
{
    float4 accum  = gOitAccum.SampleLevel(gLinearClamp, input.uv, 0);
    float  reveal = gOitReveal.SampleLevel(gLinearClamp, input.uv, 0);

    if (reveal >= 0.9998 || accum.a < 1e-5) discard;

    float3 avgColor = min(accum.rgb / max(accum.a, 1e-4), float3(16.0, 16.0, 16.0));
    float  coverage = saturate(1.0 - reveal);
    return float4(avgColor, coverage);
}
