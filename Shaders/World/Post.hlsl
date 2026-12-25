// Sky background, final composite (exposure + bloom + sharpen + ACES + sRGB encode + editor
// grid + selection outline, upscaled depth for editor lines) and editor line rendering.
#include "WorldShared.hlsli"
#include "../Gfx/PlayerDisplay.hlsli"

struct FSOut
{
    float4 position : SV_Position;
    float2 uv       : TEXCOORD0;
};

FSOut FullscreenVS(uint id : SV_VertexID)
{
    FSOut o;
    o.uv       = float2((id << 1) & 2, id & 2);
    o.position = float4(o.uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 0.0, 1.0);  // z = 0: the far plane (reversed-Z)
    return o;
}

void ViewRayInfo(float2 uv, out float3 origin, out float3 dir)
{
    const float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
    const float4 p = mul(float4(ndc, 1.0, 1.0), g_View.invViewProj);  // point on the near plane
    if ((g_View.meshletFlags & 2u) != 0u)
    {
        origin = p.xyz / p.w;
        dir    = g_View.cameraForward.xyz;
    }
    else
    {
        origin = g_View.cameraPos.xyz;
        dir    = normalize(p.xyz / p.w - origin);
    }
}

float3 ViewRay(float2 uv)
{
    float3 o, d;
    ViewRayInfo(uv, o, d);
    return d;
}

// ---- Sky (drawn where depth is still at the far plane) ---------------------------------
struct SkyOut
{
    float4 color    : SV_Target0;
    uint entity     : SV_Target1;
    float2 velocity : SV_Target2;
#ifdef FORWARD_SSS
    float4 sssDiff   : SV_Target3;  // rgb diffuse irradiance, a = linear view depth
    float4 sssMask   : SV_Target4;
    float4 sssAlbedo : SV_Target5;
#endif
};

SkyOut SkyPS(FSOut i)
{
    const float3 dir = ViewRay(i.uv);
    float3 c = SkyColor(dir);
    const float horizonFog = exp(-max(dir.y, 0.0) * 6.0) * saturate(g_View.groundColor.w * 400.0);
    c = lerp(c, g_View.fogColor.rgb * g_View.skyZenith.w, horizonFog * 0.6);
    // Camera-only reprojection of a point at "infinity" along the view ray.
    const float3 far = g_View.cameraPos.xyz + dir * 10000.0;
    const float4 cur  = mul(float4(far, 1.0), g_View.viewProjNoJitter);
    const float4 prev = mul(float4(far, 1.0), g_View.prevViewProj);
    SkyOut o;
    o.color    = float4(c, 1.0);
    o.entity   = 0;
    o.velocity = (prev.xy / prev.w - cur.xy / cur.w) * float2(0.5, -0.5);
#ifdef FORWARD_SSS
    o.sssDiff   = 0.0;
    o.sssMask   = 0.0;
    o.sssAlbedo = 0.0;
#endif
    return o;
}

// ---- Composite -------------------------------------------------------------------------
// Runs at output resolution. push:
//   [1] color SRV (TAA/DoF/MB output, or scene color)  [2] entity-id SRV (render res)
//   [3] depth SRV (render res)                         [4] flags: bit0 grid, bit1 outline,
//                                                          bit2 auto exposure, bit3 bloom
//   [5] bloom SRV  [6] exposure buffer SRV  [7] bloom intensity  [8] sharpen  [9] render/output scale
//   [10] T14.5 ColorCompositeParams SRV (kInvalidIndex = full default bypass, exact legacy ACES)
//   [11] T14.5 32^3 RGBA16F 3D LUT SRV  [12] T14.5 quarter-res LensFlare SRV
struct ColorCompositeParams
{
    uint  tonemapMode;           // 0 = ACES Fitted (default), 1 = Filmic (inset Naka-Rushton)
    uint  flags;                 // bit0 = LUT active, bit1 = lens flare, bit2 = 8-bit dither, bit3 = physical exposure
    float filmicContrast;
    float filmicShoulder;
    float filmicHighlightDesat;
    float physicalExposure;
    float lensFlareIntensity;
    float chromaticAberration;
    float vignetteIntensity;
    float vignetteSmoothness;
    float filmGrainIntensity;
    uint  grainSeed;
};

static const float kLutShaperLogMin   = -10.0;
static const float kLutShaperLogRange = 16.5;
static const float kLutShaperBias     = 0.0009765625;  // exp2(-10.0)
static const float kLutShaperMaxLin   = 90.50869;      // exp2(6.5) - exp2(-10.0)

float3 LinearToLutShaper(float3 c)
{
    return saturate((log2(max(c, 0.0) + kLutShaperBias) - kLutShaperLogMin) / kLutShaperLogRange);
}

// Exact tetrahedral interpolation in a 32^3 Texture3D (zero half-texel bias, smooth hue gradients).
float3 SampleLut3DTetrahedral(Texture3D<float4> lut, float3 u)
{
    const float3 p  = saturate(u) * 31.0;
    const int3   i0 = min(int3(floor(p)), int3(30, 30, 30));
    const float3 f  = p - float3(i0);
    const int3   i1 = i0 + int3(1, 1, 1);

    const float3 c000 = lut.Load(int4(i0.x, i0.y, i0.z, 0)).rgb;
    const float3 c111 = lut.Load(int4(i1.x, i1.y, i1.z, 0)).rgb;
    float3 res;
    if (f.x >= f.y)
    {
        if (f.y >= f.z)
        {
            const float3 c100 = lut.Load(int4(i1.x, i0.y, i0.z, 0)).rgb;
            const float3 c110 = lut.Load(int4(i1.x, i1.y, i0.z, 0)).rgb;
            res = (1.0 - f.x) * c000 + (f.x - f.y) * c100 + (f.y - f.z) * c110 + f.z * c111;
        }
        else if (f.x >= f.z)
        {
            const float3 c100 = lut.Load(int4(i1.x, i0.y, i0.z, 0)).rgb;
            const float3 c101 = lut.Load(int4(i1.x, i0.y, i1.z, 0)).rgb;
            res = (1.0 - f.x) * c000 + (f.x - f.z) * c100 + (f.z - f.y) * c101 + f.y * c111;
        }
        else
        {
            const float3 c001 = lut.Load(int4(i0.x, i0.y, i1.z, 0)).rgb;
            const float3 c101 = lut.Load(int4(i1.x, i0.y, i1.z, 0)).rgb;
            res = (1.0 - f.z) * c000 + (f.z - f.x) * c001 + (f.x - f.y) * c101 + f.y * c111;
        }
    }
    else
    {
        if (f.z >= f.y)
        {
            const float3 c001 = lut.Load(int4(i0.x, i0.y, i1.z, 0)).rgb;
            const float3 c011 = lut.Load(int4(i0.x, i1.y, i1.z, 0)).rgb;
            res = (1.0 - f.z) * c000 + (f.z - f.y) * c001 + (f.y - f.x) * c011 + f.x * c111;
        }
        else if (f.z >= f.x)
        {
            const float3 c010 = lut.Load(int4(i0.x, i1.y, i0.z, 0)).rgb;
            const float3 c011 = lut.Load(int4(i0.x, i1.y, i1.z, 0)).rgb;
            res = (1.0 - f.y) * c000 + (f.y - f.z) * c010 + (f.z - f.x) * c011 + f.x * c111;
        }
        else
        {
            const float3 c010 = lut.Load(int4(i0.x, i1.y, i0.z, 0)).rgb;
            const float3 c110 = lut.Load(int4(i1.x, i1.y, i0.z, 0)).rgb;
            res = (1.0 - f.y) * c000 + (f.y - f.x) * c010 + (f.x - f.z) * c110 + f.z * c111;
        }
    }
    return max(res, 0.0);
}

float3 AcesFitted(float3 x)
{
    return saturate((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14));
}

// T14.5: From-scratch hue-preserving chromaticity-inset filmic tone curve (inspired by
// Sobotka's AgX inset/outset concept, Stachowiak's stimulus-preserving highlight rolloff,
// and the Naka-Rushton photoreceptor sigmoid; row-sum-1 inset + exact analytical inverse).
float3 FilmicToneMap(float3 x, float contrast, float shoulder, float highlightDesat)
{
    x = max(x, 0.0);
    // Row-sum-1 chromaticity inset pulls saturated Rec.709 primaries slightly inward before
    // per-channel compression so bright lights desaturate smoothly toward white with no hue twist.
    static const float3x3 kInsetMat = float3x3(
        0.84, 0.10, 0.06,
        0.07, 0.86, 0.07,
        0.04, 0.11, 0.85
    );
    static const float3x3 kOutsetMat = float3x3(
         1.2048976, -0.1306014, -0.0742962,
        -0.0944528,  1.1854073, -0.0909545,
        -0.0444778, -0.1472597,  1.1917375
    );

    const float3 inset = max(mul(kInsetMat, x), 0.0);

    // Anchored Naka-Rushton sigmoid: maps 18% middle gray -> 0.18 when shoulder == 1.0.
    const float  p  = clamp(contrast, 0.7, 2.2);
    const float  mp = pow(0.18, p) * (4.5555556 * clamp(shoulder, 0.5, 2.0));
    const float3 xp = pow(inset, p);
    float3 y = xp / (xp + mp);

    // Luminance-weighted partial outset: preserves vivid midtone/shadow chroma while letting
    // highlights converge smoothly to clean white in the inset space.
    const float yLum = dot(y, float3(0.2126, 0.7152, 0.0722));
    const float outsetWeight = (1.0 - smoothstep(0.32, 0.94, yLum) * saturate(highlightDesat)) * 0.85;
    y = lerp(y, mul(kOutsetMat, y), outsetWeight);
    return saturate(y);
}

float InterleavedGradientNoise(float2 px)
{
    return frac(52.9829189 * frac(dot(px, float2(0.06711056, 0.00583715))));
}

// Hash in [0, 1) for deterministic-safe film grain (post-TAA).
float HashGrain(uint2 px, uint seed)
{
    uint h = px.x * 374761393u + px.y * 668265263u + seed * 1442695041u;
    h = (h ^ (h >> 13u)) * 1274126177u;
    h ^= (h >> 16u);
    return float(h & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

float3 LinearToSrgb(float3 c)
{
    c = saturate(c);
    return select(c <= 0.0031308, c * 12.92, 1.055 * pow(c, 1.0 / 2.4) - 0.055);
}

float GridLine(float2 coord, float scale)
{
    const float2 g = coord / scale;
    const float2 w = fwidth(g);
    const float2 a = abs(frac(g - 0.5) - 0.5) / max(w, 1e-5);
    return 1.0 - min(min(a.x, a.y), 1.0);
}

struct CompositeOut
{
    float4 color : SV_Target0;
    float depth  : SV_Depth;   // scene depth resampled to output resolution (editor lines test against it)
};

CompositeOut CompositePS(FSOut i)
{
    Texture2D<float4> hdr   = ResourceDescriptorHeap[PushU(1)];
    Texture2D<uint>   ids   = ResourceDescriptorHeap[PushU(2)];
    Texture2D<float>  depth = ResourceDescriptorHeap[PushU(3)];
    const uint flags = PushU(4);
    const float scale = PushF(9);
    const int2 px  = int2(i.position.xy);
    const int2 rpx = int2(i.position.xy * scale);

    const uint colorParamsSrv = PushU(10);
    const bool hasColorPipe   = (colorParamsSrv != kInvalidIndex) && (g_View.debugMode == 0);
    ColorCompositeParams cp;
    cp.tonemapMode          = 0u;
    cp.flags                = 0u;
    cp.filmicContrast       = 1.28;
    cp.filmicShoulder       = 1.0;
    cp.filmicHighlightDesat = 0.65;
    cp.physicalExposure     = 1.0;
    cp.lensFlareIntensity   = 0.0;
    cp.chromaticAberration  = 0.0;
    cp.vignetteIntensity    = 0.0;
    cp.vignetteSmoothness   = 0.45;
    cp.filmGrainIntensity   = 0.0;
    cp.grainSeed            = 0u;
    if (hasColorPipe)
    {
        StructuredBuffer<ColorCompositeParams> cpBuf = ResourceDescriptorHeap[colorParamsSrv];
        cp = cpBuf[0];
    }

    float3 c = hdr.Load(int3(px, 0)).rgb;

    // T14.5: Radial lateral chromatic aberration (off by default: zero extra taps when 0).
    if (hasColorPipe && cp.chromaticAberration > 1e-4)
    {
        const float2 fromCenter = i.uv - 0.5;
        const float  r2         = dot(fromCenter, fromCenter);
        const float2 caOff      = fromCenter * (r2 * 0.022 * cp.chromaticAberration);
        const float  rCh = hdr.SampleLevel(g_LinearClamp, saturate(i.uv - caOff), 0).r;
        const float  bCh = hdr.SampleLevel(g_LinearClamp, saturate(i.uv + caOff), 0).b;
        c = float3(rCh, c.g, bCh);
    }

    // Contrast-adaptive sharpening (restores detail softened by TAA / upscaling).
    const float sharpen = PushF(8);
    if (sharpen > 0.0 && g_View.debugMode == 0)
    {
        const float3 n0 = hdr.Load(int3(px + int2(0, -1), 0)).rgb, n1 = hdr.Load(int3(px + int2(-1, 0), 0)).rgb;
        const float3 n2 = hdr.Load(int3(px + int2(1, 0), 0)).rgb,  n3 = hdr.Load(int3(px + int2(0, 1), 0)).rgb;
        const float3 mn = min(c, min(min(n0, n1), min(n2, n3)));
        const float3 mx = max(c, max(max(n0, n1), max(n2, n3)));
        const float3 amp = sqrt(saturate(min(mn, 2.0 - mx) / max(mx, 1e-4)));
        const float3 w = -amp * lerp(0.125, 0.2, saturate(sharpen));
        c = max((c + (n0 + n1 + n2 + n3) * w) / (1.0 + 4.0 * w), 0.0);
    }

    if ((flags & 8) != 0 && g_View.debugMode == 0)
    {
        Texture2D<float4> bloom = ResourceDescriptorHeap[PushU(5)];
        c = lerp(c, bloom.SampleLevel(g_LinearClamp, i.uv, 0).rgb, PushF(7));
    }

    // T14.5: Screen-space lens flare (ghosts + halo from the bloom chain; off by default).
    if (hasColorPipe && (cp.flags & 2u) != 0u && PushU(12) != kInvalidIndex)
    {
        Texture2D<float4> flare = ResourceDescriptorHeap[PushU(12)];
        c += flare.SampleLevel(g_LinearClamp, i.uv, 0).rgb * cp.lensFlareIntensity;
    }

    // Exposure: physical camera EV100 (when enabled), else histogram auto exposure, else manual EV.
    float exposure = g_View.skyHorizon.w;
    if (hasColorPipe && (cp.flags & 8u) != 0u)
    {
        exposure = cp.physicalExposure;
    }
    else if ((flags & 4) != 0)
    {
        ByteAddressBuffer exposureState = ResourceDescriptorHeap[PushU(6)];
        exposure = asfloat(exposureState.Load(4));
        // T20.2: in the dark the eye sees with its rods: little colour, red goes first, blue looks brighter (Purkinje). Only when it is used
        // to the dark, and only what is dark itself, so lamps and fire keep their colours.
        if (g_View.nightSky.w > 0.0 && g_View.debugMode == 0)
        {
            const float used = saturate(log2(g_View.nightSky.w / max(asfloat(exposureState.Load(0)), 1e-6)) * 0.7 - 1.0);  // dusk is not night yet
            const float own = dot(c, float3(0.2126, 0.7152, 0.0722));
            const float rods = 0.6 * used * saturate(1.0 - log2(max(own, 1e-6) / (0.25 * g_View.nightSky.w)) * 0.25);
            c = lerp(c, dot(c, float3(0.05, 0.6, 0.35)) * float3(0.78, 0.98, 1.3), rods);
        }
    }
    if (g_View.debugMode == 0 && PushU(13) != kInvalidIndex)  // T20.2: local exposure, LocalExposure.hlsl
    {
        Texture2D<float2> regions = ResourceDescriptorHeap[PushU(13)];
        const float2 ab = regions.SampleLevel(g_LinearClamp, i.uv, 0);
        const float own = clamp(log2(max(dot(c, float3(0.2126, 0.7152, 0.0722)), 1e-6)), -14.0, 12.0);
        const float off = log2(0.18 / max(exposure, 1e-6)) - (ab.x * own + ab.y);  // stops from the region to the middle
        exposure *= exp2(off > 0.0 ? min(off * float(PushU(14) & 0xffffu) / 65535.0, 2.5) : max(off * float(PushU(14) >> 16) / 65535.0, -2.5));
    }

    if (g_View.debugMode == 0)
    {
        // Order: exposure -> grading in scene-linear/log (32^3 LUT) -> tone curve -> output transform.
        c = max(c * exposure, 0.0);

        if (hasColorPipe && (cp.flags & 1u) != 0u && PushU(11) != kInvalidIndex)
        {
            Texture3D<float4> lut3d = ResourceDescriptorHeap[PushU(11)];
            const float peak  = max(c.r, max(c.g, c.b));
            const float scaleH = (peak > kLutShaperMaxLin) ? (peak / kLutShaperMaxLin) : 1.0;
            const float3 uLut  = LinearToLutShaper(c / scaleH);
            c = SampleLut3DTetrahedral(lut3d, uLut) * scaleH;
        }

        c = (hasColorPipe && cp.tonemapMode == 1u)
            ? FilmicToneMap(c, cp.filmicContrast, cp.filmicShoulder, cp.filmicHighlightDesat)
            : AcesFitted(c);

        // T14.5: Optical vignette in display-linear space (off by default).
        if (hasColorPipe && cp.vignetteIntensity > 1e-4)
        {
            const float2 d = (i.uv - 0.5) * 2.0;
            const float  r = length(d);
            const float  smooth = max(cp.vignetteSmoothness, 0.1);
            const float  edge   = smoothstep(1.35 - smooth * 0.9, 1.45, r);
            c *= saturate(1.0 - edge * cp.vignetteIntensity);
        }
    }
    else
    {
        c = saturate(c);
    }

    float3 outColor = LinearToSrgb(c);

    // T14.5: Post-TAA film grain (zero-mean midtone-weighted; stable when --deterministic sets grainSeed=0).
    if (hasColorPipe && cp.filmGrainIntensity > 1e-4)
    {
        const float g0 = HashGrain(uint2(px), cp.grainSeed);
        const float g1 = HashGrain(uint2(px) + uint2(17u, 31u), cp.grainSeed ^ 0x5A5Au);
        const float tri = (g0 + g1) - 1.0;  // triangular [-1, +1], zero mean
        const float lum = dot(outColor, float3(0.2126, 0.7152, 0.0722));
        const float midWeight = 0.35 + 0.65 * (1.0 - abs(2.0 * lum - 1.0));
        outColor = saturate(outColor + tri * (cp.filmGrainIntensity * 0.065 * midWeight));
    }

    if (PushU(15) != 0u && g_View.debugMode == 0) outColor = PlayerDisplay(outColor, PushU(15));  // T25.10

    // T14.5: 8-bit output triangular IGN dither (ONLY when grading or filmic tone curve is active).
    if (hasColorPipe && (cp.flags & 4u) != 0u)
    {
        const float n0 = InterleavedGradientNoise(i.position.xy);
        const float n1 = InterleavedGradientNoise(i.position.xy + float2(7.0, 13.0));
        outColor = saturate(outColor + ((n0 + n1) - 1.0) * (0.5 / 255.0));
    }

    const float sceneDepth = depth.Load(int3(rpx, 0));

    // Infinite editor grid on the y = 0 plane, depth-tested against the scene.
    if ((flags & 1) != 0)
    {
        float3 cam, dir;
        ViewRayInfo(i.uv, cam, dir);
        if (abs(dir.y) > 1e-5)
        {
            const float t = -cam.y / dir.y;
            if (t > 0.0)
            {
                const float3 hit = cam + dir * t;
                const float4 clip = mul(float4(hit, 1.0), g_View.viewProjNoJitter);
                const float gridDepth = clip.z / clip.w;
                if (gridDepth >= sceneDepth)
                {
                    const float fade = saturate(1.0 - t / 400.0) * saturate(abs(dir.y) * 8.0);
                    // T10.1: hit is relative to the render origin: grid lines from origin mod 10 m, axes from the origin
                    const float2 gridXZ = hit.xz + g_View.originXZ.xy;
                    const float minor = GridLine(gridXZ, 1.0) * 0.25;
                    const float major = GridLine(gridXZ, 10.0) * 0.5;
                    float3 gridColor = float3(0.55, 0.55, 0.58);
                    const float2 axisW = fwidth(hit.xz) * 1.5;
                    const float2 axisXZ = hit.xz + g_View.originXZ.zw;
                    if (abs(axisXZ.y) < axisW.y) gridColor = float3(0.85, 0.25, 0.25);  // X axis
                    if (abs(axisXZ.x) < axisW.x) gridColor = float3(0.25, 0.45, 0.95);  // Z axis
                    const float alpha = saturate(max(minor, major)) * fade;
                    outColor = lerp(outColor, gridColor, alpha);
                }
            }
        }
    }

    // Selection outline from the entity-id buffer.
    if ((flags & 2) != 0 && g_View.selectedEntity != 0)
    {
        const uint center = ids.Load(int3(rpx, 0));
        uint hits = 0;
        [unroll]
        for (int y = -2; y <= 2; ++y)
        {
            [unroll]
            for (int x = -2; x <= 2; ++x)
            {
                hits += (ids.Load(int3(int2((i.position.xy + float2(x, y)) * scale), 0)) == g_View.selectedEntity) ? 1u : 0u;
            }
        }
        if (center != g_View.selectedEntity && hits > 0) outColor = lerp(outColor, float3(1.0, 0.55, 0.1), saturate(hits / 6.0) * 0.95);
        else if (center == g_View.selectedEntity) outColor = lerp(outColor, float3(1.0, 0.6, 0.2), 0.08);
    }
    CompositeOut o;
    o.color = float4(outColor, (flags & 16) != 0 && sceneDepth <= 0.0 ? 0.0 : 1.0);  // T26.9: on a menu's stage only the thing itself
    o.depth = sceneDepth;
    return o;
}

// ---- Editor lines ------------------------------------------------------------------------
// push: [1] line vertex SRV (float3 position + uint RGBA8 colour)
struct LineVertex
{
    float3 position;
    uint color;
};

struct LineOut
{
    float4 position : SV_Position;
    float4 color    : COLOR0;
};

LineOut LineVS(uint id : SV_VertexID)
{
    StructuredBuffer<LineVertex> verts = ResourceDescriptorHeap[PushU(1)];
    const LineVertex v = verts[id];
    LineOut o;
    o.position = mul(float4(v.position, 1.0), g_View.viewProjNoJitter);
    o.color    = UnpackRGBA8(v.color);
    return o;
}

float4 LinePS(LineOut i) : SV_Target0
{
    return i.color;
}
