// AcheronUI renderer. push: [1] vertex SRV, [2] inverse target width (float), [3] inverse target height (float), [4] PlayerDisplay
// A vertex's texture: kInvalidIndex = none; with bit 31 a glyph atlas (coverage), with bit 30 filtered; else a picture, with bit 30
// one with mip maps, with bit 29 one of square pixels (T25.7), with bit 28 one whose texture gives light instead of display values (T26.9).
#include "../Gfx/GfxBindless.hlsli"
#include "../Gfx/PlayerDisplay.hlsli"

struct UiVertex
{
    float2 pos;
    float2 uv;
    uint color;
    uint texture;
};

struct VSOut
{
    float4 position : SV_Position;
    float2 uv       : TEXCOORD0;
    float4 color    : COLOR0;
    nointerpolation uint texture : TEXINDEX;
};

VSOut UiVS(uint id : SV_VertexID)
{
    StructuredBuffer<UiVertex> verts = ResourceDescriptorHeap[PushU(1)];
    const UiVertex v = verts[id];
    VSOut o;
    o.position = float4(v.pos.x * PushF(2) * 2.0 - 1.0, 1.0 - v.pos.y * PushF(3) * 2.0, 0.0, 1.0);
    o.uv       = v.uv;
    o.color    = UnpackRGBA8(v.color);
    o.texture  = v.texture;
    return o;
}

float4 Picture(VSOut i, float2 dx, float2 dy)
{
    Texture2D<float4> tex = ResourceDescriptorHeap[NonUniformResourceIndex(i.texture & 0x00FFFFFFu)];
    const float finest = (i.texture >> 24) & 15u;  // of a streamed picture: the first mip map that is there
    if (i.texture & 0x20000000u)
    {
        float2 size;
        tex.GetDimensions(size.x, size.y);
        const float2 p = i.uv * size, wide = clamp((abs(dx) + abs(dy)) * size, 1e-4, 1.0), seam = floor(p + 0.5);
        return tex.SampleLevel(g_LinearClamp, (seam + clamp((p - seam) / wide, -0.5, 0.5)) / size, finest);
    }
    if (i.texture & 0x40000000u) return tex.SampleGrad(g_LinearClamp, i.uv, dx, dy, int2(0, 0), finest);
    return tex.SampleLevel(g_LinearClamp, i.uv, finest);
}

float4 Paint(VSOut i)
{
    const float2 dx = ddx(i.uv), dy = ddy(i.uv);
    if (i.texture == kInvalidIndex) return i.color;
    if (i.texture & 0x80000000u)
    {
        Texture2D<float> font = ResourceDescriptorHeap[NonUniformResourceIndex(i.texture & 0x3FFFFFFFu)];
        const float coverage = (i.texture & 0x40000000u) ? font.SampleLevel(g_LinearClamp, i.uv, 0) : font.SampleLevel(g_PointClamp, i.uv, 0);
        return float4(i.color.rgb, i.color.a * coverage);
    }
    float4 c = Picture(i, dx, dy);
    if (i.texture & 0x10000000u) c.rgb = select(c.rgb <= 0.0031308, c.rgb * 12.92, 1.055 * pow(max(c.rgb, 0.0), 1.0 / 2.4) - 0.055);
    return i.color * c;
}

float4 UiPS(VSOut i) : SV_Target0
{
    float4 c = Paint(i);
    if (PushU(4) != 0u) c.rgb = PlayerDisplay(saturate(c.rgb), PushU(4));
    return c;
}
