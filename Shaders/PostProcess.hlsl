// Acheron Engine 4.0 — Cinematic Post-Processing: GTAO, Volumetric Sun Shafts, Bokeh DoF, Bloom, FXAA, ACES/AgX Grading

cbuffer PostProcessCB : register(b0)
{
    float gExposure;
    float gBloomIntensity;
    float gVignetteStrength;
    float gGamma;

    uint  gTonemapMode;       // 0 = ACES Filmic, 1 = AgX, 2 = Reinhard, 3 = Raw Linear
    float gChromaticAberration;
    float gContrast;
    float gSaturation;

    float gInvScreenX;
    float gInvScreenY;
    float gFxaaEnabled;
    float gSsaoStrength;

    float gSunScreenX;
    float gSunScreenY;
    float gGodRayIntensity;   // > 0 when sun is in front of camera
    float gDofStrength;

    float gDofFocusDepth;     // Normalized depth focus (0..1) or linear focus
    float gColorTemperature;  // -1 (cool) .. +1 (warm)
    uint  gDebugViewMode;     // 7 = SSAO visual debug
    float gPad0;
};

Texture2D<float4> gHdrScene : register(t0);
Texture2D<float4> gBloomTex : register(t1);
Texture2D<float>  gSsaoTex  : register(t2);
Texture2D<float>  gDepthTex : register(t3);
SamplerState      gLinear   : register(s0);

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

float3 ACESFilmic(float3 x)
{
    const float a = 2.51, b = 0.03, c = 2.43, d = 0.59, e = 0.14;
    return saturate((x * (a * x + b)) / (x * (c * x + d) + e));
}

float3 AgXTonemap(float3 col)
{
    const float3x3 agxMat = float3x3(
        0.842479062253094,  0.0423282422610123, 0.0423756549057051,
        0.0784335999999992, 0.878468636469772,  0.0784336,
        0.0792237451477643, 0.0791661274605434, 0.879142973793104);
    const float3x3 agxInv = float3x3(
         1.19687900512017,  -0.0528968517574562, -0.0529716355144438,
        -0.0980208811401368, 1.15190312990417,   -0.0980434501171241,
        -0.0990297440797205,-0.0989611768448433,  1.15107367264116);

    float3 v = mul(max(col, 1e-6), agxMat);
    v = clamp(log2(v), -12.47393, 4.026069);
    v = (v - (-12.47393)) / (4.026069 - (-12.47393));

    float3 x2 = v * v;
    float3 x4 = x2 * x2;
    v = + 15.5 * x4 * x2 - 40.14 * x4 * v + 31.96 * x4
        - 6.868 * x2 * v + 0.4298 * x2 + 0.1191 * v - 0.00232;
    return saturate(mul(v, agxInv));
}

float3 SampleSceneHdr(float2 uv)
{
    float3 hdr = gHdrScene.Sample(gLinear, uv).rgb;
    float depth = gDepthTex.Sample(gLinear, uv);

    // Subtle Bokeh Depth-of-Field blur when enabled
    if (gDofStrength > 0.001 && depth < 0.9998)
    {
        float coc = saturate(abs(depth - gDofFocusDepth) * 14.0) * gDofStrength * 3.5;
        if (coc > 0.08)
        {
            float2 px = float2(gInvScreenX, gInvScreenY) * coc;
            float3 blur = hdr
                + gHdrScene.Sample(gLinear, uv + float2( px.x,  px.y)).rgb
                + gHdrScene.Sample(gLinear, uv + float2(-px.x,  px.y)).rgb
                + gHdrScene.Sample(gLinear, uv + float2( px.x, -px.y)).rgb
                + gHdrScene.Sample(gLinear, uv + float2(-px.x, -px.y)).rgb;
            hdr = lerp(hdr, blur * 0.2, saturate(coc * 0.45));
        }
    }

    // Apply Compute GTAO smoothly (preserve sky & intense emissive highlights!)
    if (gSsaoStrength > 0.001 && depth < 0.9998)
    {
        float ao = gSsaoTex.Sample(gLinear, uv);
        float lum = dot(hdr, float3(0.2126, 0.7152, 0.0722));
        float emissiveProtect = saturate((lum - 1.2) * 0.65);
        float aoMul = lerp(lerp(1.0, ao, gSsaoStrength), 1.0, emissiveProtect);
        hdr *= aoMul;
    }

    return hdr;
}

float3 TonemapSample(float2 uv)
{
    float3 hdr   = SampleSceneHdr(uv);
    float3 bloom = (gBloomIntensity > 1e-5) ? gBloomTex.Sample(gLinear, uv).rgb : float3(0, 0, 0);
    float3 c = (hdr + bloom * gBloomIntensity) * gExposure;
    if (gTonemapMode == 0)      return ACESFilmic(c);
    else if (gTonemapMode == 1) return AgXTonemap(c);
    else if (gTonemapMode == 2) return c / (1.0 + c);
    return saturate(c);
}

float Luma(float3 rgb)
{
    return dot(rgb, float3(0.299, 0.587, 0.114));
}

float3 ApplyFxaa(float2 uv, float3 rgbM)
{
    float2 px = float2(gInvScreenX, gInvScreenY);
    float3 rgbNW = TonemapSample(uv + float2(-px.x, -px.y));
    float3 rgbNE = TonemapSample(uv + float2( px.x, -px.y));
    float3 rgbSW = TonemapSample(uv + float2(-px.x,  px.y));
    float3 rgbSE = TonemapSample(uv + float2( px.x,  px.y));

    float lumaM  = Luma(rgbM);
    float lumaNW = Luma(rgbNW);
    float lumaNE = Luma(rgbNE);
    float lumaSW = Luma(rgbSW);
    float lumaSE = Luma(rgbSE);

    float lumaMin = min(lumaM, min(min(lumaNW, lumaNE), min(lumaSW, lumaSE)));
    float lumaMax = max(lumaM, max(max(lumaNW, lumaNE), max(lumaSW, lumaSE)));
    if ((lumaMax - lumaMin) < max(0.0312, lumaMax * 0.125)) return rgbM;

    float2 dir;
    dir.x = -((lumaNW + lumaNE) - (lumaSW + lumaSE));
    dir.y =  ((lumaNW + lumaSW) - (lumaNE + lumaSE));

    float dirReduce = max((lumaNW + lumaNE + lumaSW + lumaSE) * 0.03125, 1.0 / 128.0);
    float rcpDirMin = 1.0 / (min(abs(dir.x), abs(dir.y)) + dirReduce);
    dir = clamp(dir * rcpDirMin, float2(-8.0, -8.0), float2(8.0, 8.0)) * px;

    float3 rgbA = 0.5 * (
        TonemapSample(uv + dir * (1.0 / 3.0 - 0.5)) +
        TonemapSample(uv + dir * (2.0 / 3.0 - 0.5)));
    float3 rgbB = rgbA * 0.5 + 0.25 * (
        TonemapSample(uv + dir * -0.5) +
        TonemapSample(uv + dir *  0.5));

    float lumaB = Luma(rgbB);
    return (lumaB < lumaMin || lumaB > lumaMax) ? rgbA : rgbB;
}

float4 PSMain(VSOut input) : SV_Target
{
    float2 uv = input.uv;
    float2 centered = uv - 0.5;

    if (gDebugViewMode == 7)
    {
        float ao = gSsaoTex.Sample(gLinear, uv);
        return float4(ao, ao, ao, 1.0);
    }

    float3 color = TonemapSample(uv);
    if (gFxaaEnabled > 0.5)
    {
        color = ApplyFxaa(uv, color);
    }

    // Screen-Space Volumetric Sun Shafts (Crepuscular God-Rays)
    if (gGodRayIntensity > 0.001)
    {
        float2 sunUv = float2(gSunScreenX, gSunScreenY);
        float2 delta = (sunUv - uv) * (1.0 / 16.0) * 0.85;
        float2 curUv = uv;
        float illumDecay = 1.0;
        float shaft = 0.0;
        [unroll]
        for (int i = 0; i < 16; ++i)
        {
            curUv += delta;
            if (curUv.x >= 0.0 && curUv.x <= 1.0 && curUv.y >= 0.0 && curUv.y <= 1.0)
            {
                float d = gDepthTex.Sample(gLinear, curUv);
                float skyMask = step(0.9992, d);
                shaft += skyMask * illumDecay;
            }
            illumDecay *= 0.91;
        }
        float sunDistFade = saturate(1.0 - length(uv - sunUv) * 0.85);
        color += float3(1.00, 0.90, 0.72) * (shaft / 16.0) * gGodRayIntensity * sunDistFade * 0.52;
    }

    if (gChromaticAberration > 1e-5)
    {
        float2 off = centered * gChromaticAberration * dot(centered, centered);
        color.r = TonemapSample(uv + off).r;
        color.b = TonemapSample(uv - off).b;
    }

    // Color Temperature Shift (Cool Cinematic Blue <-> Warm Golden Hour)
    if (abs(gColorTemperature) > 0.001)
    {
        color.r *= (1.0 + gColorTemperature * 0.14);
        color.b *= (1.0 - gColorTemperature * 0.14);
    }

    float luma = dot(color, float3(0.2126, 0.7152, 0.0722));
    color = lerp(float3(luma, luma, luma), color, gSaturation);
    color = saturate((color - 0.5) * gContrast + 0.5);

    if (gVignetteStrength > 1e-4)
    {
        float dist2 = dot(centered, centered);
        float vig = saturate(1.0 - dist2 * gVignetteStrength * 2.2);
        color *= lerp(1.0, vig * vig, 0.85);
    }

    return float4(pow(max(color, 0.0), 1.0 / max(gGamma, 0.1)), 1.0);
}
