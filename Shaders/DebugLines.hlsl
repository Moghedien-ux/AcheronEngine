#include "Common.hlsli"

struct VSInput
{
    float3 position : POSITION;
    float4 color    : COLOR0;
};

struct PSInput
{
    float4 pos   : SV_Position;
    float4 color : COLOR0;
};

PSInput VSMain(VSInput input)
{
    PSInput o;
    o.pos   = mul(float4(input.position, 1.0), gViewProj);
    o.color = input.color;
    return o;
}

float4 PSMain(PSInput input) : SV_Target
{
    return input.color;
}
