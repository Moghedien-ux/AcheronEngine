// Acheron Engine 9.0 — Physically-Based Circular Bokeh Depth of Field (cs_6_0)
// 16-tap golden-angle Vogel disk gather with physical thin-lens Circle-of-Confusion (CoC),
// foreground silhouette protection, and bright specular bokeh highlight weighting!

cbuffer BokehDofCB : register(b0)
{
    float4 gTexSizeAndFocus;  // xy: width, height; z: focusDistanceMeters; w: apertureScale (blur strength)
    float4 gProjAndLimits;    // x: proj[2][2], y: proj[3][2], z: maxBlurPx (14.0), w: focusRangeMeters (3.5)
    float4 gOpticsParams;     // x: anamorphicAspect (>=1.0), y: catsEyeStrength, zw: unused
};

Texture2D<float4>   gInputHdr  : register(t0);
Texture2D<float>    gDepthTex  : register(t1);
RWTexture2D<float4> gOutputHdr : register(u0);
SamplerState        gLinear    : register(s0);

static const float kGoldenAngle = 2.39996323;

float LinearDepthMeters(float d)
{
    if (d >= 0.9998) return 400.0;
    // DirectX LH projection: d = m[2][2] + m[3][2] / z, where m[3][2] < 0 and (d - m[2][2]) < 0
    return gProjAndLimits.y / min(d - gProjAndLimits.x, -1e-6);
}

float ComputeCoC(float zMeters)
{
    float focusD = max(gTexSizeAndFocus.z, 0.5);
    float rangeD = max(gProjAndLimits.w, 0.5);
    float diff   = abs(zMeters - focusD) - rangeD * 0.28;
    if (diff <= 0.0) return 0.0;
    // Thin-lens falloff: razor-sharp hero plane, creamy optical bokeh on distant & near planes
    float coc = saturate((diff / (zMeters + focusD * 0.35)) * gTexSizeAndFocus.w * 2.2);
    return coc * gProjAndLimits.z;
}

[numthreads(8, 8, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID)
{
    uint2 dim = uint2(gTexSizeAndFocus.xy + 0.5);
    if (dtid.x >= dim.x || dtid.y >= dim.y) return;

    float4 center = gInputHdr[dtid.xy];
    if (gTexSizeAndFocus.w < 0.01)
    {
        gOutputHdr[dtid.xy] = center;
        return;
    }

    float centerDepth = gDepthTex[dtid.xy];
    float centerZ     = LinearDepthMeters(centerDepth);
    float centerCoC   = ComputeCoC(centerZ);

    // Fast early-out for razor-sharp in-focus pixels!
    if (centerCoC < 0.35)
    {
        gOutputHdr[dtid.xy] = center;
        return;
    }

    float2 invDim = 1.0 / max(gTexSizeAndFocus.xy, float2(1.0, 1.0));
    float2 uv     = (float2(dtid.xy) + 0.5) * invDim;

    // Deterministic per-pixel rotation removes banding across the 16-tap Vogel disk
    float angleOff = frac(sin(dot(float2(dtid.xy), float2(12.9898, 78.233))) * 43758.5453) * 6.2831853;

    float2 anamScale = float2(1.0 / max(gOpticsParams.x, 1.0), max(gOpticsParams.x, 1.0));
    float2 centeredUv = uv - 0.5;
    float  edgeDist = length(centeredUv);
    float2 radialDir = (edgeDist > 1e-4) ? (centeredUv / edgeDist) : float2(0.0, 0.0);

    float3 accum = center.rgb;
    float  wSum  = 1.0;

    [unroll]
    for (int i = 0; i < 16; ++i)
    {
        float r   = sqrt((float(i) + 0.5) / 16.0) * centerCoC;
        float ang = float(i) * kGoldenAngle + angleOff;
        float2 tapDir   = float2(cos(ang), sin(ang)) * anamScale;
        float2 offsetUv = tapDir * (r * invDim);
        float2 suv = clamp(uv + offsetUv, invDim * 0.5, 1.0 - invDim * 0.5);

        float3 sCol = gInputHdr.SampleLevel(gLinear, suv, 0).rgb;
        float  sZ   = LinearDepthMeters(gDepthTex.SampleLevel(gLinear, suv, 0));
        float  sCoC = ComputeCoC(sZ);

        // Protect sharp foreground silhouettes from bleeding onto blurry backgrounds
        float depthWeight = (sZ < centerZ - 0.6) ? saturate(sCoC / max(centerCoC, 0.01)) : 1.0;

        // Subtle cat's-eye optical aperture vignetting near screen edges
        float catsEyeW = 1.0 - saturate((dot(float2(cos(ang), sin(ang)), radialDir) * 0.5 + 0.5) * edgeDist * gOpticsParams.y * 1.45);

        // Physically motivated bright bokeh highlight weighting (cat's-eye / circular specular discs!)
        float luma = dot(sCol, float3(0.2126, 0.7152, 0.0722));
        float bokehBoost = 1.0 + clamp(luma * luma * 0.35, 0.0, 2.5);
        float w = depthWeight * bokehBoost * max(catsEyeW, 0.08);

        accum += sCol * w;
        wSum  += w;
    }

    float3 outRgb = accum / max(wSum, 1e-4);
    float  blend  = smoothstep(0.35, 2.2, centerCoC);
    gOutputHdr[dtid.xy] = float4(lerp(center.rgb, outRgb, blend), center.a);
}
