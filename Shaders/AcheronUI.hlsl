// Acheron Engine 6.0 — Native DirectX 12 Hardware-Accelerated SDF UI Shader (AcheronUI)
// Renders resolution-independent SDF rounded rectangles, 2-color linear gradients, crisp borders,
// soft Gaussian drop shadows, anti-aliased font glyphs, bindless GPU images, HSV color pickers,
// and crisp vector icons/curves in ultra-fast batched GPU draws.

cbuffer UiFrameCB : register(b0)
{
    float2 gInvScreenSize;
    float  gTime;
    float  gDpiScale;
};

Texture2D<float4> gFontAtlas     : register(t0, space0);
Texture2D<float4> gTextures[256] : register(t0, space1);
SamplerState      gLinearClamp   : register(s0);

// Primitive Modes (stored in flags & 0xFF):
// 0 = SDF Rounded Rect (gradient + border + soft shadow)
// 1 = Font Glyph (samples gFontAtlas alpha)
// 2 = Bindless GPU Image (rounded clip, samples gTextures[texIdx])
// 3 = HSV Saturation-Value Square (param0 = hue 0..1)
// 4 = HSV Hue Rainbow Bar
// 5 = Solid Anti-Aliased Triangle / Line Segment (vertex-color + smooth edge alpha in uv.x)
// 6 = SDF Circle / Ring / Glowing Dot

struct VSInput
{
    float2 pos       : POSITION;     // Screen pixel position
    float2 uv        : TEXCOORD0;    // Local normalized [0..1] OR font/image UV
    float4 color     : COLOR0;       // Primary fill / top gradient / text color (sRGB-ready RGBA)
    float4 color2    : COLOR1;       // Bottom gradient color (or border color if flags bit8)
    float4 rect      : TEXCOORD1;    // xy = center px, zw = halfSize px
    float4 params    : TEXCOORD2;    // x = cornerRadius, y = borderThickness, z = shadowBlur/softness, w = extraParam (hue/lineEdge)
    float4 borderCol : COLOR2;       // Border RGBA
    uint   flags     : TEXCOORD3;    // bits 0..7 = mode, bits 8..15 = texIdx (0..255)
};

struct PSInput
{
    float4 svPos     : SV_Position;
    float2 screenPos : TEXCOORD0;
    float2 uv        : TEXCOORD1;
    float4 color     : COLOR0;
    float4 color2    : COLOR1;
    float4 rect      : TEXCOORD2;
    float4 params    : TEXCOORD3;
    float4 borderCol : COLOR2;
    nointerpolation uint flags : TEXCOORD4;
};

PSInput VSMain(VSInput input)
{
    PSInput o;
    float2 ndc = float2(
        input.pos.x * gInvScreenSize.x * 2.0 - 1.0,
        1.0 - input.pos.y * gInvScreenSize.y * 2.0
    );
    o.svPos     = float4(ndc, 0.0, 1.0);
    o.screenPos = input.pos;
    o.uv        = input.uv;
    o.color     = input.color;
    o.color2    = input.color2;
    o.rect      = input.rect;
    o.params    = input.params;
    o.borderCol = input.borderCol;
    o.flags     = input.flags;
    return o;
}

float SdRoundedBox(float2 p, float2 b, float r)
{
    float rad = min(r, min(b.x, b.y));
    float2 q = abs(p) - (b - float2(rad, rad));
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - rad;
}

float3 HsvToRgb(float3 hsv)
{
    float4 K = float4(1.0, 2.0 / 3.0, 1.0 / 3.0, 3.0);
    float3 p = abs(frac(hsv.xxx + K.xyz) * 6.0 - K.www);
    return hsv.z * lerp(K.xxx, saturate(p - K.xxx), hsv.y);
}

float4 PSMain(PSInput input) : SV_Target
{
    uint mode   = input.flags & 0xFFu;
    uint texIdx = (input.flags >> 8u) & 0xFFu;

    // Mode 1: Crisp Anti-Aliased Font Atlas Glyph
    if (mode == 1u)
    {
        float cov = gFontAtlas.SampleLevel(gLinearClamp, input.uv, 0).a;
        if (cov <= 0.004) discard;
        return float4(input.color.rgb, input.color.a * cov);
    }

    // Mode 5: Anti-Aliased Vector Geometry / Bezier Ribbons / Triangles
    if (mode == 5u)
    {
        float edgeAlpha = saturate(input.params.w);
        float a = input.color.a * edgeAlpha;
        if (a <= 0.002) discard;
        return float4(input.color.rgb, a);
    }

    float2 rel = input.screenPos - input.rect.xy;
    float2 halfSz = max(input.rect.zw, float2(0.5, 0.5));
    float  radius = input.params.x;
    float  borderW = input.params.y;
    float  shadowBlur = input.params.z;

    // Mode 6: SDF Circle / Ring / Glowing Node Pin
    if (mode == 6u)
    {
        float r = min(halfSz.x, halfSz.y);
        float dist = length(rel) - r;
        float fillA = 1.0 - smoothstep(-0.65, 0.65, dist);
        float4 col = input.color;
        if (borderW > 0.01)
        {
            float inner = 1.0 - smoothstep(-0.65, 0.65, dist + borderW);
            float ringA = saturate(fillA - inner);
            col = lerp(float4(input.color.rgb, input.color.a * inner),
                       float4(input.borderCol.rgb, input.borderCol.a),
                       ringA * input.borderCol.a);
            col.a = max(input.color.a * inner, input.borderCol.a * ringA);
        }
        else
        {
            col.a *= fillA;
        }
        if (shadowBlur > 0.5 && dist > 0.0)
        {
            float glow = exp(-dist * dist / (shadowBlur * shadowBlur * 0.45)) * 0.48 * input.color.a;
            col = float4(input.color.rgb, max(col.a, glow));
        }
        if (col.a <= 0.002) discard;
        return col;
    }

    // Mode 2: Bindless Live GPU Texture Image with SDF Rounded Corners & Border
    if (mode == 2u)
    {
        float dist = SdRoundedBox(rel, halfSz, radius);
        float mask = 1.0 - smoothstep(-0.65, 0.65, dist);
        if (mask <= 0.002) discard;

        float4 texCol = gTextures[NonUniformResourceIndex(texIdx)].SampleLevel(gLinearClamp, input.uv, 0);
        float3 rgb = texCol.rgb * input.color.rgb;
        float  a   = texCol.a * input.color.a * mask;

        if (borderW > 0.01 && input.borderCol.a > 0.002)
        {
            float innerMask = 1.0 - smoothstep(-0.65, 0.65, dist + borderW);
            float bFactor = saturate(mask - innerMask) * input.borderCol.a;
            rgb = lerp(rgb, input.borderCol.rgb, bFactor);
            a   = max(a, bFactor);
        }
        return float4(rgb, a);
    }

    // Mode 3: Interactive HSV Saturation-Value Square
    if (mode == 3u)
    {
        float dist = SdRoundedBox(rel, halfSz, radius);
        float mask = 1.0 - smoothstep(-0.65, 0.65, dist);
        if (mask <= 0.002) discard;

        float sat = saturate((rel.x + halfSz.x) / (halfSz.x * 2.0));
        float val = saturate(1.0 - (rel.y + halfSz.y) / (halfSz.y * 2.0));
        float3 rgb = HsvToRgb(float3(input.params.w, sat, val));
        return float4(rgb, mask);
    }

    // Mode 4: Interactive HSV Hue Rainbow Bar
    if (mode == 4u)
    {
        float dist = SdRoundedBox(rel, halfSz, radius);
        float mask = 1.0 - smoothstep(-0.65, 0.65, dist);
        if (mask <= 0.002) discard;

        float hue = saturate((rel.x + halfSz.x) / (halfSz.x * 2.0));
        float3 rgb = HsvToRgb(float3(hue, 1.0, 1.0));
        return float4(rgb, mask);
    }

    // Mode 0 (Default): SDF Rounded Rectangle with 2-Color Linear Gradient, Crisp Border & Soft Shadow
    float dist = SdRoundedBox(rel, halfSz, radius);

    // Optional soft drop shadow outside the rounded rect
    float4 outCol = float4(0.0, 0.0, 0.0, 0.0);
    if (shadowBlur > 0.5)
    {
        float shadowDist = SdRoundedBox(rel - float2(0.0, shadowBlur * 0.22), halfSz, radius);
        float shadowAlpha = (1.0 - smoothstep(-shadowBlur * 0.25, shadowBlur, shadowDist)) * 0.42;
        outCol = float4(0.01, 0.015, 0.025, shadowAlpha);
    }

    float bodyMask = 1.0 - smoothstep(-0.60, 0.60, dist);
    if (bodyMask > 0.001)
    {
        float gradT = saturate((rel.y + halfSz.y) / (halfSz.y * 2.0));
        float4 fill = lerp(input.color, input.color2, gradT);

        // Crisp inner hairline border
        if (borderW > 0.01 && input.borderCol.a > 0.001)
        {
            float innerMask = 1.0 - smoothstep(-0.60, 0.60, dist + borderW);
            float borderBand = saturate(bodyMask - innerMask) * input.borderCol.a;
            fill.rgb = lerp(fill.rgb, input.borderCol.rgb, borderBand);
            fill.a   = max(fill.a * bodyMask, borderBand);
        }
        else
        {
            fill.a *= bodyMask;
        }

        // Alpha-over blend body over drop shadow
        float invA = 1.0 - fill.a;
        outCol.rgb = fill.rgb * fill.a + outCol.rgb * outCol.a * invA;
        outCol.a   = fill.a + outCol.a * invA;
        if (outCol.a > 1e-4) outCol.rgb /= outCol.a;
    }

    if (outCol.a <= 0.002) discard;
    return outCol;
}
