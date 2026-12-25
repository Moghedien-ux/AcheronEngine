#include "Common.hlsli"

struct VSOut
{
    float4 pos : SV_Position;
    float2 ndc : TEXCOORD0;
};

VSOut VSMain(uint vid : SV_VertexID)
{
    VSOut o;
    float2 uv = float2((vid << 1) & 2, vid & 2);
    o.ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    o.pos = float4(o.ndc, 1.0, 1.0);
    return o;
}

float4 PSMain(VSOut input) : SV_Target
{
    float4 worldNear = mul(float4(input.ndc, 0.0, 1.0), gInvViewProj);
    float4 worldFar  = mul(float4(input.ndc, 1.0, 1.0), gInvViewProj);
    float3 rayDir = normalize(worldFar.xyz / worldFar.w - worldNear.xyz / worldNear.w);

    float3 sunDir = normalize(gSunDirAndIntensity.xyz);
    float3 col = EvaluateProceduralSky(
        rayDir, sunDir,
        gSkyZenithAndAmbient.rgb,
        gSkyHorizonAndFogStart.rgb,
        gGroundColorAndFogDens.rgb,
        gSunColorAndShadowBias.rgb,
        true,
        gCameraPosAndTime.w * gCloudAndWindParams.y,
        gCloudAndWindParams.x,
        true);

    return float4(col, 1.0);
}
