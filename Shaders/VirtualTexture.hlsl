// Acheron Engine 12.0 — Virtual Texture Sampling (ps_6_0)
// Samples a virtual-texture page atlas: the per-instance page table maps a
// virtual tile to a resident atlas page; non-resident tiles return a neutral
// color until the streaming system faults the page in.

cbuffer VtCB : register(b0)
{
    float4 gParams; // atlasTilesX, atlasTilesY, tileSizeTexels, mipLevel
};

StructuredBuffer<uint4> gPageTable : register(t0); // per virtual tile: tileX, tileY, atlasPage, valid
Texture2D<float4>    gAtlas     : register(t1);
SamplerState         gSamp      : register(s0);

struct VSOut
{
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
    nointerpolation uint vtId : VIRTUAL_TILE;
};

float4 PSMain(VSOut i) : SV_Target
{
    const uint4 pg = gPageTable[i.vtId];
    if (pg.w == 0u) return float4(0.0f, 0.0f, 0.0f, 1.0f); // page not resident

    const uint tilesX = (uint)gParams.x;
    const uint atlasX = pg.z % tilesX;
    const uint atlasY = pg.z / tilesX;
    const float2 atlasUV = (float2((float)atlasX, (float)atlasY) + i.uv) / gParams.xy;
    return gAtlas.Sample(gSamp, atlasUV);
}