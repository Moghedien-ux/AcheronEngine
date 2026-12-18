// Acheron Engine 8.0 — 3D Animated Plasma Storm Barrier Cylinder Shader (vs_6_0 / ps_6_0)
// Renders a towering crackling storm safe-zone wall with hexagonal energy grid & lightning arcs!

#define ACHERON_CUSTOM_B0
#include "Common.hlsli"

cbuffer StormWallCB : register(b0)
{
    row_major float4x4 gViewProj;
    float4 gCenterAndRadius;    // xyz: center, w: current radius
    float4 gColorAndTime;       // rgb: storm plasma color, w: elapsed time
    float4 gHeightAndIntensity; // x: baseY, y: wallHeight, z: opacity, w: pulse
};

struct VSOut
{
    float4 svPos    : SV_Position;
    float3 worldPos : TEXCOORD0;
    float2 uv       : TEXCOORD1;
};

VSOut VSMain(uint vid : SV_VertexID)
{
    // Procedurally generate 96-segment open cylinder (96 * 6 = 576 vertices) — zero vertex buffer needed!
    const uint kSegs = 96u;
    uint seg = vid / 6u;
    uint corner = vid % 6u;

    static const uint2 kQuad[6] = {
        uint2(0, 0), uint2(1, 0), uint2(1, 1),
        uint2(0, 0), uint2(1, 1), uint2(0, 1)
    };
    uint2 q = kQuad[corner];
    float u = float(seg + q.x) / float(kSegs);
    float v = float(q.y);

    float ang = u * TWO_PI;
    float r = max(gCenterAndRadius.w, 1.0);
    float3 wp;
    wp.x = gCenterAndRadius.x + cos(ang) * r;
    wp.z = gCenterAndRadius.z + sin(ang) * r;
    wp.y = gHeightAndIntensity.x + v * gHeightAndIntensity.y;

    VSOut o;
    o.svPos    = mul(float4(wp, 1.0), gViewProj);
    o.worldPos = wp;
    o.uv       = float2(u * r * 0.25, v);
    return o;
}

float4 PSMain(VSOut input) : SV_Target
{
    float t = gColorAndTime.w;
    float v = input.uv.y;

    // Animated hexagonal / diagonal energy lattice + swirling storm clouds
    float2 p = float2(input.uv.x * 2.2, v * 12.0 - t * 0.85);
    float swirl = Fbm2D(p * 0.65 + float2(t * 0.35, -t * 0.55));
    float rainStreak = Fbm2D(float2(input.uv.x * 14.0, v * 4.5 + t * 2.8));

    // Electric plasma lightning veins
    float boltWave = abs(sin(input.uv.x * 3.8 + swirl * 7.5 + t * 2.2));
    float bolt = pow(saturate(1.0 - boltWave * 4.5), 5.0) * (0.4 + 0.6 * sin(t * 9.0 + input.uv.x * 5.0));

    // Glowing ground contact rim & vertical fade
    float groundBand = exp(-v * 14.0) * 1.45;
    float topFade    = saturate((1.0 - v) * 3.5);
    float energy     = (0.28 + 0.45 * swirl + 0.25 * rainStreak + groundBand) * topFade;

    float3 baseCol = gColorAndTime.rgb;
    float3 boltCol = float3(0.88, 0.72, 1.0) * 3.6;
    float3 finalCol = baseCol * (1.25 + energy * 1.6) + boltCol * bolt;
    float alpha = saturate((energy * 0.58 + bolt * 0.75) * gHeightAndIntensity.z);

    return float4(finalCol, alpha);
}
