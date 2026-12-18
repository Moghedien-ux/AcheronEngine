// Acheron Engine 5.0 — Cinematic Post-Processing:
// DXR 1.1 RT Soft Shadows + RTAO/GI Composite, Compute GTAO, Volumetric Sun Shafts,
// Bokeh DoF, Compute Bloom, FXAA, Contrast-Adaptive Sharpening (CAS), ACES/AgX Film Grading.

cbuffer PostProcessCB : register(b0)
{
    float gExposure;
    float gBloomIntensity;
    float gVignetteStrength;
    float gGamma;

    uint  gTonemapMode;        // 0 = ACES Filmic, 1 = AgX, 2 = Reinhard, 3 = Raw Linear
    float gChromaticAberration;
    float gContrast;
    float gSaturation;

    float gInvScreenX;
    float gInvScreenY;
    float gFxaaEnabled;
    float gSsaoStrength;

    float gSunScreenX;
    float gSunScreenY;
    float gGodRayIntensity;    // > 0 when sun is in front of camera
    float gDofStrength;

    float gDofFocusDepth;
    float gColorTemperature;   // -1 (cool) .. +1 (warm)
    uint  gDebugViewMode;      // 7 = GTAO, 8 = DXR RT Shadows, 9 = DXR RT AO, 10 = DXR Sky Bounce
    float gCasSharpening;      // Contrast-Adaptive Sharpening strength (0..1)

    float gRtShadowStrength;   // > 0 when Hardware DXR 1.1 RT Soft Shadows active
    float gRtAoStrength;       // > 0 when Hardware DXR 1.1 RTAO active
    float gRtBounceStrength;   // > 0 for subtle DXR Sky Bounce GI lift
    float gVolFogStrength;     // > 0 when 3D Volumetric Fog & Light Shafts active

    float gRtReflStrength;     // > 0 when Hardware DXR 1.1 Glossy Reflections active
    float gContactShadowStr;   // > 0 for Screen-Space Micro Contact Shadows
    float gWeatherWetness;     // Boosts DXR reflections on wet rain-slick surfaces
    float gTerrorPulse;        // > 0 in Horror Terror Radius (pulsing crimson heartbeat edge vignette!)
    float gSsrStrength;        // > 0 when Screen-Space Reflections active (rough surfaces)

    float gAutoExposureEnable; // > 0.5 multiplies gExposure by GPU Histogram Adapted Exposure (t7)
    float gUnderwaterWeight;   // > 0 when camera is submerged underwater (cyan absorption + caustic ripple!)
    float gElapsedTime;        // Animated underwater caustic ripple time
    float gLensGlareStrength;  // Anamorphic optical HDR lens flare streak intensity
    float gColorLutStrength;   // 3D Color Grading LUT blend intensity (0..1)
    float gColorLutBlend;      // Blend factor between primary LUT (t9) and target LUT (t11)
    float gLensGhostStrength;  // Chromatic aperture ghosts + diffraction starburst strength
    float gFilmGrainStrength;  // Luminance-weighted organic cinema film grain strength
    float gLocalExposureStrength;
    float gPurkinjeStrength;
    float gLensDirtStrength;
    float gSunColorR;
    float gSunColorG;
    float gSunColorB;
    float gSunOpticsWeight;
    float4 gHdr10Params;       // x: hdr10Enable (>0.5), y: peakNits (1000), z: paperWhiteNits (200), w: pad
};

Texture2D<float4>         gHdrScene         : register(t0);
Texture2D<float4>         gBloomTex         : register(t1);
Texture2D<float4>         gSsaoTex          : register(t2);
Texture2D<float>          gDepthTex         : register(t3);
Texture2D<float4>         gRtGiTex          : register(t4);
Texture2D<float4>         gVolFogTex        : register(t5);
Texture2D<float4>         gRtReflTex        : register(t6);
Texture2D<float4>         gSsrTex           : register(t7);
StructuredBuffer<float>   gAutoExposure     : register(t8);
Texture3D<float4>         gColorLut3D       : register(t9);
Texture2D<float4>         gCloudTex         : register(t10);
Texture3D<float4>         gColorLut3DTarget : register(t11);
SamplerState              gLinear       : register(s0);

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
    // Decode AgX sRGB display curve back to linear before downstream grading & final gGamma output
    float3 lin = pow(saturate(mul(v, agxInv)), 2.2);
    float3 punchy = pow(lin, 1.08);
    float lumaP   = dot(punchy, float3(0.2126, 0.7152, 0.0722));
    return saturate(lerp(float3(lumaP, lumaP, lumaP), punchy, 1.12));
}

float3 EvaluateAnamorphicGlare(float2 uv, float strength, float nightW)
{
    float3 streak = float3(0.0, 0.0, 0.0);
    static const float kOffsets[13] = { -6.0, -5.0, -4.0, -3.0, -2.0, -1.0, 0.0, 1.0, 2.0, 3.0, 4.0, 5.0, 6.0 };
    static const float kWeights[13] = { 0.02, 0.035, 0.055, 0.08, 0.11, 0.14, 0.16, 0.14, 0.11, 0.08, 0.055, 0.035, 0.02 };
    float spacing = lerp(0.0022, 0.0044, nightW);
    float gateLo  = lerp(4.50, 1.30, nightW);
    float gateHi  = lerp(14.0, 4.60, nightW);
    [unroll]
    for (int i = 0; i < 13; ++i)
    {
        float2 suv = clamp(uv + float2(kOffsets[i] * spacing, 0.0), float2(0.001, 0.001), float2(0.999, 0.999));
        float3 b   = max(gBloomTex.SampleLevel(gLinear, suv, 0).rgb, 0.0);
        float  lum = dot(b, float3(0.2126, 0.7152, 0.0722));
        float  gate = smoothstep(gateLo, gateHi, lum);
        float3 opticalTint = lerp(b, b * float3(0.92, 0.97, 1.06), 0.15);
        streak += opticalTint * (gate * kWeights[i]);
    }
    return streak * (strength * lerp(0.14, 0.36, nightW));
}

float3 EvaluateNightEmitterRays(float2 uv, float aspect, float nightW, float strength)
{
    if (nightW <= 0.01)
        return float3(0.0, 0.0, 0.0);

    static const float2 kRayDirs[6] = {
        float2( 1.0,  0.0),
        float2(-1.0,  0.0),
        float2( 0.5,  0.866),
        float2(-0.5, -0.866),
        float2( 0.5, -0.866),
        float2(-0.5,  0.866)
    };
    float3 accum = float3(0.0, 0.0, 0.0);
    [unroll]
    for (int r = 0; r < 6; ++r)
    {
        float2 dir = float2(kRayDirs[r].x / aspect, kRayDirs[r].y);
        float  w   = 1.0;
        [unroll]
        for (int s = 1; s <= 5; ++s)
        {
            float2 suv  = clamp(uv + dir * (float(s) * 0.0085), float2(0.002, 0.002), float2(0.998, 0.998));
            float3 b    = max(gBloomTex.SampleLevel(gLinear, suv, 0).rgb, 0.0);
            float  lum  = dot(b, float3(0.2126, 0.7152, 0.0722));
            float  gate = smoothstep(1.05, 3.80, lum);
            accum += b * (gate * w);
            w *= 0.62;
        }
    }
    return accum * (nightW * strength * 0.105);
}

float PostInterleavedGradientNoise(float2 pixelPos)
{
    return frac(52.9829189 * frac(dot(pixelPos, float2(0.06711056, 0.00583715))));
}

float EvaluateSunVisibility(float2 sunUv, float aspect)
{
    float edgeFade = smoothstep(-0.22, 0.04, sunUv.x) * smoothstep(1.22, 0.96, sunUv.x)
                   * smoothstep(-0.22, 0.04, sunUv.y) * smoothstep(1.22, 0.96, sunUv.y);
    if (edgeFade <= 1e-4)
        return 0.0;

    float2 centerUv = clamp(sunUv, float2(0.005, 0.005), float2(0.995, 0.995));
    static const float2 kDiskDirs[8] = {
        float2( 1.0,    0.0),
        float2( 0.7071, 0.7071),
        float2( 0.0,    1.0),
        float2(-0.7071, 0.7071),
        float2(-1.0,    0.0),
        float2(-0.7071,-0.7071),
        float2( 0.0,   -1.0),
        float2( 0.7071,-0.7071)
    };
    float2 tapRadius = float2(0.014, 0.014 * aspect);

    float cDepth = gDepthTex.SampleLevel(gLinear, centerUv, 0);
    float cCloud = saturate(gCloudTex.SampleLevel(gLinear, centerUv, 0).a);
    float visSum = step(0.9992, cDepth) * lerp(0.06, 1.0, cCloud * cCloud) * 0.24;

    [unroll]
    for (int i = 0; i < 8; ++i)
    {
        float2 tapUv = clamp(centerUv + kDiskDirs[i] * tapRadius, float2(0.005, 0.005), float2(0.995, 0.995));
        float  tDepth = gDepthTex.SampleLevel(gLinear, tapUv, 0);
        float  tCloud = saturate(gCloudTex.SampleLevel(gLinear, tapUv, 0).a);
        visSum += step(0.9992, tDepth) * lerp(0.06, 1.0, tCloud * tCloud) * 0.095;
    }

    return saturate(visSum) * edgeFade;
}

float3 EvaluateSolarCinemaOptics(float2 uv, float2 sunUv, float aspect, float3 sunTint, float sunVis, float glareStr, float ghostStr, float nightW)
{
    if (sunVis <= 1e-4)
        return float3(0.0, 0.0, 0.0);

    float2 dSun    = uv - sunUv;
    float2 dAspect = float2(dSun.x * aspect, dSun.y);
    float  r       = length(dAspect);

    // Layer A: Cinema Horizontal Anamorphic Streak (golden-peach by day, restrained silver-blue lunar glint by night)
    float coreStreak = exp(-abs(dSun.y) * 92.0) * exp(-abs(dSun.x) * 2.1) * 0.62;
    float wideStreak = exp(-abs(dSun.y) * 21.0) * exp(-abs(dSun.x) * 1.15) * 0.22;
    float3 anamTint  = lerp(float3(1.14, 0.86, 0.66), float3(0.76, 0.88, 1.14), nightW);
    float3 layerA    = sunTint * anamTint * ((coreStreak + wideStreak) * glareStr * lerp(1.0, 0.22, nightW));

    // Layer B: Warm Solar Veiling Corona / Ethereal Silver Lunar Halo
    float3 coreGlow  = sunTint * exp(-r * lerp(13.5, 11.0, nightW)) * lerp(0.58, 0.34, nightW);
    float3 haloTint  = lerp(float3(1.16, 0.82, 0.54), float3(0.68, 0.82, 1.12), nightW);
    float3 veilHalo  = sunTint * haloTint * exp(-r * lerp(3.1, 3.8, nightW)) * lerp(0.30, 0.16, nightW);
    float3 vertSpill = sunTint * float3(1.16, 0.78, 0.44) * exp(-abs(dAspect.x) * 13.0) * exp(-abs(dSun.y) * 2.1) * (0.11 * (1.0 - nightW));
    float3 layerB    = (coreGlow + veilHalo + vertSpill) * saturate(glareStr * 1.4 + 0.35);

    // Layer C: Multi-Ray Aperture Diffraction Starburst
    float  ang       = atan2(dAspect.y, dAspect.x);
    float  rays6     = pow(abs(cos(ang * 3.0 + 0.22)), 26.0) * exp(-r * 4.6);
    float  rays12    = pow(abs(cos(ang * 6.0 - 0.14)), 42.0) * exp(-r * 7.2) * 0.45;
    float3 burstTint = lerp(sunTint, sunTint * float3(1.08, 0.96, 0.84), saturate(r * 2.2));
    float3 layerC    = burstTint * ((rays6 + rays12) * max(glareStr, ghostStr) * lerp(0.55, 0.20, nightW));

    // Layer D: Celestial-Axis Chromatic Circular Aperture Bokeh Ghosts + Subtle Rainbow Ring
    float3 layerD = float3(0.0, 0.0, 0.0);
    if (ghostStr > 0.003)
    {
        float2 axis = float2(0.5, 0.5) - sunUv;
        float  axisMask = smoothstep(0.95, 0.15, length(axis));

        static const float  kT[6]   = { 0.45, 0.92, 1.32, 1.68, 1.96, -0.35 };
        static const float  kRad[6] = { 0.042, 0.068, 0.032, 0.092, 0.056, 0.038 };
        static const float3 kCol[6] = {
            float3(1.05, 0.82, 0.48),
            float3(0.45, 0.88, 0.98),
            float3(0.95, 0.72, 0.42),
            float3(0.56, 0.34, 0.96),
            float3(0.86, 0.34, 0.82),
            float3(1.02, 0.74, 0.46)
        };
        static const float  kWt[6]  = { 0.10, 0.08, 0.11, 0.075, 0.085, 0.07 };

        [unroll]
        for (int gi = 0; gi < 6; ++gi)
        {
            float2 gc  = sunUv + axis * kT[gi];
            float  rad = kRad[gi];
            float  d   = length(float2((uv.x - gc.x) * aspect, uv.y - gc.y));
            float  disc = smoothstep(rad, rad * 0.74, d) * (0.42 + 0.58 * smoothstep(rad * 0.25, rad * 0.90, d));
            layerD += kCol[gi] * (disc * kWt[gi]);
        }

        // Delicate chromatic rainbow halo ring along celestial optical axis
        float2 ringCenter = sunUv + axis * 1.42;
        float  ringDist   = length(float2((uv.x - ringCenter.x) * aspect, uv.y - ringCenter.y));
        float  ringR      = exp(-pow((ringDist - 0.132) / 0.0085, 2.0));
        float  ringG      = exp(-pow((ringDist - 0.135) / 0.0085, 2.0));
        float  ringB      = exp(-pow((ringDist - 0.138) / 0.0085, 2.0));
        layerD += float3(ringR * 0.95, ringG * 0.85, ringB * 1.05) * 0.065;

        layerD *= (ghostStr * axisMask * lerp(1.0, 0.18, nightW));
    }

    return (layerA + layerB + layerC + layerD) * sunVis;
}

float3 SampleSceneHdr(float2 uv)
{
    if (gUnderwaterWeight > 0.01)
    {
        float2 ripple = float2(
            sin(uv.y * 28.0 + gElapsedTime * 3.4),
            cos(uv.x * 24.0 + gElapsedTime * 2.9)) * (0.0028 * gUnderwaterWeight);
        uv = clamp(uv + ripple, float2(0.001, 0.001), float2(0.999, 0.999));
    }

    float3 hdr = gHdrScene.Sample(gLinear, uv).rgb;

    // Linear HDR Screen-Space Reflections (complements DXR glossy reflections on rougher surfaces)
    if (gSsrStrength > 0.001)
    {
        float4 ssr = gSsrTex.SampleLevel(gLinear, uv, 0);
        hdr += max(ssr.rgb, 0.0) * saturate(ssr.a) * (gSsrStrength * 0.45);
    }

    // Depth-integrated fly-through Volumetric Clouds over distant foreground geometry
    float sceneDepth = gDepthTex.Sample(gLinear, uv);
    if (sceneDepth < 0.9998)
    {
        float4 cloud = gCloudTex.SampleLevel(gLinear, uv, 0);
        if (cloud.a < 0.998)
        {
            hdr = hdr * saturate(cloud.a) + cloud.rgb;
        }
    }

    // 3D Volumetric Fog & Local Torch/Flashlight/Sun Light Shaft Composite (applies to geometry & sky!)
    if (gVolFogStrength > 0.001)
    {
        float4 vol = gVolFogTex.Sample(gLinear, uv);
        float tr = lerp(1.0, saturate(vol.a), gVolFogStrength);
        hdr = hdr * tr + vol.rgb * gVolFogStrength;
    }

    // Underwater Optical Volume: Beer-Lambert absorption, volumetric caustic shafts & Snell's window cone
    if (gUnderwaterWeight > 0.01)
    {
        float waterFog = saturate(sceneDepth * sceneDepth * 0.65) * gUnderwaterWeight;
        float ray1 = sin(uv.x * 16.0 - uv.y * 6.5 + gElapsedTime * 1.45);
        float ray2 = cos(uv.x * 29.0 + uv.y * 4.0 - gElapsedTime * 1.15);
        float causticRays = pow(saturate(0.5 + 0.5 * ray1 * ray2), 3.0) * saturate(1.15 - uv.y * 1.15);
        float snellCone   = smoothstep(0.45, 0.05, uv.y) * smoothstep(0.55, 0.12, abs(uv.x - 0.5));
        hdr *= lerp(float3(1.0, 1.0, 1.0), float3(0.52, 0.88, 0.96), gUnderwaterWeight * 0.72);
        hdr += float3(0.14, 0.48, 0.56) * (causticRays * 0.42 + snellCone * 0.35) * gUnderwaterWeight;
        hdr  = lerp(hdr, float3(0.025, 0.14, 0.22), waterFog * 0.80);
    }

    return hdr;
}

float EvaluateProceduralLensDirt(float2 uv)
{
    float dirt = 0.0;
    [unroll]
    for (int i = 0; i < 3; ++i)
    {
        float scale = (i == 0) ? 7.5 : ((i == 1) ? 15.0 : 28.0);
        float2 p    = uv * float2(scale * 1.7778, scale) + float2(float(i) * 19.3, float(i) * 7.1);
        float2 cell = floor(p);
        float2 f    = frac(p) - 0.5;
        float  h1   = frac(sin(dot(cell, float2(127.1, 311.7))) * 43758.5453);
        float  h2   = frac(sin(dot(cell + 17.3, float2(269.5, 183.3))) * 43758.5453);
        float2 off  = float2(h1 - 0.5, h2 - 0.5) * 0.42;
        float  rad  = lerp(0.10, 0.34, h1);
        float  bokeh = smoothstep(rad, rad * 0.25, length(f - off));
        float  gate  = smoothstep(0.62, 0.92, h2);
        dirt += bokeh * gate * ((i == 0) ? 0.52 : ((i == 1) ? 0.34 : 0.22));
    }
    float edgeWeight = 0.35 + 0.65 * saturate(length(uv - 0.5) * 1.4);
    return saturate(dirt * edgeWeight);
}

float3 TonemapSample(float2 uv)
{
    float3 hdr   = SampleSceneHdr(uv);
    float3 bloom = (gBloomIntensity > 1e-5) ? gBloomTex.Sample(gLinear, uv).rgb : float3(0, 0, 0);
    if (gLensDirtStrength > 0.005 && gBloomIntensity > 1e-5)
    {
        bloom += max(bloom - 0.12, 0.0) * (EvaluateProceduralLensDirt(uv) * gLensDirtStrength * 0.85);
    }
    float nightW   = saturate(gHdr10Params.w);
    float maxAdapt = lerp(1.65, 1.05, nightW);
    float adapted  = (gAutoExposureEnable > 0.5) ? clamp(gAutoExposure[0], 0.45, maxAdapt) : 1.0;
    float finalExp = ((gAutoExposureEnable > 0.5) ? (adapted * (gExposure / 1.12)) : gExposure) * lerp(1.0, 0.66, nightW);
    float3 c = (hdr + bloom * gBloomIntensity) * finalExp;

    if (gLocalExposureStrength > 0.005 && gDebugViewMode == 0)
    {
        float pixLum = max(dot(c, float3(0.2126, 0.7152, 0.0722)), 1e-4);
        float refLum = max(dot((gBloomTex.SampleLevel(gLinear, uv, 0).rgb + hdr * 0.5) * finalExp,
                               float3(0.2126, 0.7152, 0.0722)), 0.04);
        float contrastScale = saturate(refLum / max(pixLum + refLum, 0.05));
        float shadowLift    = smoothstep(0.18, 0.015, pixLum) * 0.42 * (0.65 + 0.35 * contrastScale) * lerp(1.0, 0.35, nightW);
        float hiCompress    = smoothstep(1.6, 5.5, pixLum) * 0.28;
        float localShift    = shadowLift - hiCompress;
        c *= exp2(clamp(localShift, -0.45, 0.55) * gLocalExposureStrength);
    }

    if (gPurkinjeStrength > 0.005 && gDebugViewMode == 0)
    {
        float linLuma = dot(c, float3(0.2126, 0.7152, 0.0722));
        float scW     = smoothstep(0.055, 0.004, linLuma) * saturate(gPurkinjeStrength);
        float rodLum  = dot(c, float3(0.08, 0.58, 0.34));
        c = lerp(c, float3(rodLum * 0.74, rodLum * 0.92, rodLum * 1.28), scW * 0.55);
    }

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

// Contrast-Adaptive Sharpening (CAS) — crisp stone/foliage/armor detail with zero edge haloing
float3 ApplyCasSharpening(float2 uv, float3 centerCol, float strength)
{
    float2 px = float2(gInvScreenX, gInvScreenY);
    float3 n = TonemapSample(uv + float2( 0.0, -px.y));
    float3 s = TonemapSample(uv + float2( 0.0,  px.y));
    float3 e = TonemapSample(uv + float2( px.x,  0.0));
    float3 w = TonemapSample(uv + float2(-px.x,  0.0));

    float minG = min(centerCol.g, min(min(n.g, s.g), min(e.g, w.g)));
    float maxG = max(centerCol.g, max(max(n.g, s.g), max(e.g, w.g)));
    float amp  = sqrt(saturate(min(minG, 2.0 - maxG) / max(maxG, 1e-4)));
    float weight = -amp * lerp(0.08, 0.185, saturate(strength));

    float3 sharpened = (centerCol + (n + s + e + w) * weight) / max(1.0 + 4.0 * weight, 0.25);
    return saturate(sharpened);
}

float4 PSMain(VSOut input) : SV_Target
{
    float2 uv = input.uv;
    float2 centered = uv - 0.5;

    if (gDebugViewMode == 7)
    {
        float ao = gSsaoTex.Sample(gLinear, uv).a;
        return float4(ao, ao, ao, 1.0);
    }
    if (gDebugViewMode == 8)
    {
        float sh = gRtGiTex.Sample(gLinear, uv).r;
        return float4(sh, sh, sh, 1.0);
    }
    if (gDebugViewMode == 9)
    {
        float rtao = gRtGiTex.Sample(gLinear, uv).g;
        return float4(rtao, rtao, rtao, 1.0);
    }
    if (gDebugViewMode == 10)
    {
        float bounce = gRtGiTex.Sample(gLinear, uv).b;
        return float4(bounce * 0.72, bounce * 0.88, bounce, 1.0);
    }
    if (gDebugViewMode == 11)
    {
        float4 vol = gVolFogTex.Sample(gLinear, uv);
        return float4(ACESFilmic(vol.rgb * 2.4), 1.0);
    }
    if (gDebugViewMode == 12)
    {
        float4 rf = gRtReflTex.Sample(gLinear, uv);
        return float4(ACESFilmic(rf.rgb), 1.0);
    }

    float3 color = TonemapSample(uv);

    if (gFxaaEnabled > 0.5)
    {
        color = ApplyFxaa(uv, color);
    }
    if (gCasSharpening > 0.001)
    {
        color = ApplyCasSharpening(uv, color, gCasSharpening);
    }

    float nightW = saturate(gHdr10Params.w);
    float aspect = max(gInvScreenY / max(gInvScreenX, 1e-6), 0.5);

    if (gLensGlareStrength > 0.005)
    {
        color = saturate(color + ACESFilmic(EvaluateAnamorphicGlare(uv, gLensGlareStrength, nightW)));
    }

    // Restrained Night-Time Shining Emitter God-Rays & Diffraction Flares
    if (nightW > 0.01 && gGodRayIntensity > 0.001)
    {
        color = saturate(color + ACESFilmic(EvaluateNightEmitterRays(uv, aspect, nightW, gGodRayIntensity)));
    }

    // Sun / Moon Volumetric Crepuscular God-Rays & Cinema Optics
    if (gSunOpticsWeight > 0.001 || gGodRayIntensity > 0.001)
    {
        float2 sunUv  = float2(gSunScreenX, gSunScreenY);
        float3 rawSun = max(float3(gSunColorR, gSunColorG, gSunColorB), float3(0.01, 0.01, 0.01));
        float3 sunTint = rawSun / max(max(rawSun.r, max(rawSun.g, rawSun.b)), 0.01);
        float  sunVis = EvaluateSunVisibility(sunUv, aspect);

        // 32-Step Jittered Crepuscular Shafts (sky + cloud + silhouette occluded)
        if (gGodRayIntensity > 0.001)
        {
            float  jitter = PostInterleavedGradientNoise(input.pos.xy);
            float2 delta  = (sunUv - uv) * (0.90 / 32.0);
            float2 curUv  = uv + delta * jitter;
            float  illumDecay = 1.0;
            float  shaft = 0.0;
            [unroll]
            for (int i = 0; i < 32; ++i)
            {
                if (curUv.x >= 0.0 && curUv.x <= 1.0 && curUv.y >= 0.0 && curUv.y <= 1.0)
                {
                    float d = gDepthTex.SampleLevel(gLinear, curUv, 0);
                    float skyMask = step(0.9992, d);
                    float cloudTrans = saturate(gCloudTex.SampleLevel(gLinear, curUv, 0).a);
                    shaft += skyMask * lerp(0.10, 1.0, cloudTrans) * illumDecay;
                }
                curUv += delta;
                illumDecay *= 0.945;
            }
            float sunDist    = length(float2((uv.x - sunUv.x) * aspect, uv.y - sunUv.y));
            float radialCone = exp(-sunDist * 1.45) * smoothstep(1.65, 0.05, sunDist);
            float3 rayWarmth = lerp(float3(1.06, 0.94, 0.78), float3(0.76, 0.88, 1.12), nightW);
            float3 shaftCol  = sunTint * rayWarmth * ((shaft / 32.0) * gGodRayIntensity * radialCone * 1.15);
            color = saturate(color + ACESFilmic(shaftCol));
        }

        // Solar / Lunar Anamorphic Streak, Veiling Corona, Aperture Starburst & Axis-Only Bokeh Ghosts
        if (gSunOpticsWeight > 0.001 && sunVis > 1e-4)
        {
            float3 solarOptics = EvaluateSolarCinemaOptics(
                uv, sunUv, aspect, sunTint, sunVis, gLensGlareStrength, gLensGhostStrength, nightW) * gSunOpticsWeight;
            color = saturate(color + ACESFilmic(solarOptics));
        }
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

    // 3D Color Grading LUT lookup w/ smooth biome/time-of-day dual-LUT blending
    if (gColorLutStrength > 0.001)
    {
        float3 lutCoord = saturate(color) * (31.0 / 32.0) + (0.5 / 32.0);
        float3 gradedA  = gColorLut3D.SampleLevel(gLinear, lutCoord, 0).rgb;
        float3 graded   = gradedA;
        if (gColorLutBlend > 0.001)
        {
            float3 gradedB = gColorLut3DTarget.SampleLevel(gLinear, lutCoord, 0).rgb;
            graded = lerp(gradedA, gradedB, saturate(gColorLutBlend));
        }
        color = lerp(color, graded, saturate(gColorLutStrength));
    }

    if (gVignetteStrength > 1e-4)
    {
        float dist2 = dot(centered, centered);
        float vig = saturate(1.0 - dist2 * gVignetteStrength * 2.2);
        color *= lerp(1.0, vig * vig, 0.85);
    }

    // Terror Radius / Storm Damage Pulsing Crimson Heartbeat Edge Vignette
    if (gTerrorPulse > 0.005)
    {
        float edge = saturate(dot(centered, centered) * 3.1 - 0.18);
        color = lerp(color, float3(0.58, 0.03, 0.05), saturate(edge * gTerrorPulse * 0.78));
    }

    // Luminance-Weighted Organic Film Grain
    if (gFilmGrainStrength > 1e-4 && gDebugViewMode == 0)
    {
        float2 gPx   = uv / max(float2(gInvScreenX, gInvScreenY), float2(1e-5, 1e-5));
        float  tSeed = frac(gElapsedTime * 24.0) * 137.0;
        float  n1    = frac(52.9829189 * frac(dot(gPx + tSeed, float2(0.06711056, 0.00583715))));
        float  n2    = frac(52.9829189 * frac(dot(gPx - tSeed * 0.73, float2(0.04193, 0.07821))));
        float  grain = (n1 + n2 - 1.0);
        float  lumG  = dot(color, float3(0.2126, 0.7152, 0.0722));
        float  resp  = (1.0 - saturate(lumG)) * (1.0 - saturate(lumG));
        color = saturate(color + grain * gFilmGrainStrength * (0.25 + 0.75 * resp));
    }

    if (gHdr10Params.x > 0.5)
    {
        float paperWhite = clamp(gHdr10Params.z, 80.0, 400.0);
        float peakNits   = clamp(gHdr10Params.y, 400.0, 4000.0);

        // Invert filmic curve shoulder softly into linear scene light above paperWhite while staying <= peakNits
        float3 lin = pow(max(color, 0.0), 1.15);
        float  lumaLin = max(dot(lin, float3(0.2126, 0.7152, 0.0722)), 1e-5);
        float  boost   = 1.0 + smoothstep(0.65, 1.0, lumaLin) * ((peakNits / max(paperWhite, 80.0)) - 1.0);
        float3 nits709 = min(lin * (paperWhite * boost), float3(peakNits, peakNits, peakNits));

        // Exact ITU-R BT.709 to BT.2020 gamut conversion
        static const float3x3 k709To2020 = float3x3(
            0.6274040, 0.3292820, 0.0433136,
            0.0690970, 0.9195400, 0.0113612,
            0.0163916, 0.0880132, 0.8955950);
        float3 nits2020 = max(mul(k709To2020, nits709), 0.0);

        // SMPTE ST.2084 PQ EOTF encoding (normalized to 10,000 nits)
        float3 Y = clamp(nits2020 / 10000.0, 0.0, 1.0);
        const float m1 = 2610.0 / 16384.0;
        const float m2 = (2523.0 / 4096.0) * 128.0;
        const float c1 = 3424.0 / 4096.0;
        const float c2 = (2413.0 / 4096.0) * 32.0;
        const float c3 = (2392.0 / 4096.0) * 32.0;
        float3 Ym1 = pow(Y, m1);
        float3 pq  = pow(max((c1 + c2 * Ym1) / (1.0 + c3 * Ym1), 0.0), m2);
        return float4(saturate(pq), 1.0);
    }

    return float4(pow(max(color, 0.0), 1.0 / max(gGamma, 0.1)), 1.0);
}
