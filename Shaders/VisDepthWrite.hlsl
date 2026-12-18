// Acheron Engine 27.0 — Visibility Buffer Hardware Depth Blit (vs_6_0 / ps_6_6)
// Writes exact packed Visibility Buffer float depth into the hardware D32_FLOAT main depth target
// before TerrainCdlod, Skinned, and WorldScatter passes execute hardware depth testing.

cbuffer VisDepthCB : register(b0)
{
    uint4 gVisScreen; // x: screenW, y: screenH, z: unused, w: unused
};

StructuredBuffer<uint64_t> gVisBuffer : register(t0);

struct VSOut
{
    float4 pos : SV_Position;
};

VSOut VSMain(uint vid : SV_VertexID)
{
    VSOut o;
    const float2 uv = float2((vid << 1) & 2, vid & 2);
    o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    return o;
}

float PSMain_VisDepth(VSOut input) : SV_Depth
{
    const uint2 px = uint2(input.pos.xy);
    if (px.x >= gVisScreen.x || px.y >= gVisScreen.y) discard;

    const uint64_t vis = gVisBuffer[px.y * gVisScreen.x + px.x];
    if ((vis & 0xFFFFFFFFull) == 0xFFFFFFFFull) discard;

    return asfloat(uint(vis >> 32));
}
