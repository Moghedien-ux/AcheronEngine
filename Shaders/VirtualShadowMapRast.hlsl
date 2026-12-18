// Acheron Engine 12.0 — Virtual Shadow Map Rasterization (vs/ps_6_0)
// Rasterizes a caster into its requested shadow page(s) in the atlas. The page
// rect (gPageRect) maps the clip-space result into the atlas UV region.

cbuffer VsmRastCB : register(b0)
{
    float4x4 gViewProj;
    float4   gPageRect; // atlas offset.xy, atlas scale.xy
};

struct VSIn
{
    float3 pos : POSITION;
};

struct VSOut
{
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut VSMain(VSIn i)
{
    VSOut o;
    o.pos = mul(float4(i.pos, 1.0f), gViewProj);
    o.uv = o.pos.xy * float2(0.5f, -0.5f) + 0.5f;
    return o;
}

float4 PSMain(VSOut i) : SV_Target
{
    return float4(i.uv, 0.0f, 1.0f);
}