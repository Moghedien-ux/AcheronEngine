// Acheron Engine 8.0 — True Deferred PBR 3D Box Decal Shader (vs_6_0 / ps_6_0)
// Modifies G-Buffer Albedo (SV_Target0) & Emissive/AO (SV_Target1) BEFORE Deferred Lighting,
// so runes, frost, scorch, moss, ochre, horror blood/scratches & bullet craters receive FULL sun/flashlight/DXR lighting!

#define ACHERON_CUSTOM_B0
#include "Common.hlsli"

cbuffer DecalCB : register(b0)
{
    row_major float4x4 gViewProj;
    row_major float4x4 gInvViewProj;
    row_major float4x4 gDecalWorld;
    row_major float4x4 gDecalInvWorld;
    float4 gColorAndOpacity;      // rgb: linear tint, a: opacity
    float4 gEmissiveAndKind;      // rgb: emissive color, w: kind (0=Runes,1=Frost,2=Scorch,3=Moss,4=Cracks,5=Ochre,6=BloodScratch,7=BulletCrater)
    float4 gScreenSizeAndTime;    // xy: width, height, z: elapsedTime, w: pad
};

Texture2D<float> gDepthTex : register(t0);
SamplerState     gLinear   : register(s0);

struct VSOut
{
    float4 svPos : SV_Position;
};

struct DecalGBufOut
{
    float4 albedoMetal : SV_Target0;
    float4 normalRough : SV_Target1;
    float4 emissiveAo  : SV_Target2;
};

static const float3 kCubeVerts[8] = {
    float3(-0.5, -0.5, -0.5), float3( 0.5, -0.5, -0.5),
    float3( 0.5,  0.5, -0.5), float3(-0.5,  0.5, -0.5),
    float3(-0.5, -0.5,  0.5), float3( 0.5, -0.5,  0.5),
    float3( 0.5,  0.5,  0.5), float3(-0.5,  0.5,  0.5)
};

static const uint kCubeIndices[36] = {
    0,1,2, 0,2,3,  4,6,5, 4,7,6,
    0,3,7, 0,7,4,  1,5,6, 1,6,2,
    3,2,6, 3,6,7,  0,4,5, 0,5,1
};

VSOut VSMain(uint vid : SV_VertexID)
{
    VSOut o;
    float3 localP = kCubeVerts[kCubeIndices[vid]];
    float4 wp = mul(float4(localP, 1.0), gDecalWorld);
    o.svPos = mul(wp, gViewProj);
    return o;
}

DecalGBufOut PSMain(VSOut input)
{
    float2 uv = input.svPos.xy / max(gScreenSizeAndTime.xy, float2(1.0, 1.0));
    float depth = gDepthTex.SampleLevel(gLinear, uv, 0);
    if (depth >= 0.9998) discard;

    float4 ndc = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0);
    float4 wp  = mul(ndc, gInvViewProj);
    float3 worldP = wp.xyz / max(abs(wp.w), 1e-5) * (wp.w >= 0.0 ? 1.0 : -1.0);

    float3 localP = mul(float4(worldP, 1.0), gDecalInvWorld).xyz;
    if (abs(localP.x) > 0.5 || abs(localP.y) > 0.5 || abs(localP.z) > 0.5) discard;

    float3 decalUp    = normalize(mul(float4(0.0, 1.0, 0.0, 0.0), gDecalWorld).xyz);
    float3 decalRight = normalize(mul(float4(1.0, 0.0, 0.0, 0.0), gDecalWorld).xyz);
    float3 decalFwd   = normalize(mul(float4(0.0, 0.0, 1.0, 0.0), gDecalWorld).xyz);

    float3 rawSurfN = cross(ddy(worldP), ddx(worldP));
    float  slopeFade = 1.0;
    if (dot(rawSurfN, rawSurfN) > 1e-10)
    {
        float3 surfN = normalize(rawSurfN);
        slopeFade = smoothstep(0.28, 0.58, abs(dot(surfN, decalUp)));
    }

    float2 duv = localP.xz + 0.5;
    float2 centered = duv - 0.5;
    float r = length(centered) * 2.0;
    float ang = atan2(centered.y, centered.x);
    float edgeFade = saturate(1.0 - abs(localP.y) * 2.2) * saturate((1.0 - r) * 3.0) * slopeFade;

    uint kind = (uint)(gEmissiveAndKind.w + 0.5);
    float mask = 0.0;
    float3 col = gColorAndOpacity.rgb;
    float3 em  = float3(0.0, 0.0, 0.0);
    float2 bump = float2(0.0, 0.0);
    float  normalBlendStrength = 0.55;
    float t = gScreenSizeAndTime.z;

    if (kind == 0) // Ancient Runes
    {
        float ring1 = smoothstep(0.06, 0.015, abs(r - 0.78));
        float ring2 = smoothstep(0.05, 0.012, abs(r - 0.46));
        float spokes = smoothstep(0.18, 0.04, abs(sin(ang * 4.0))) * step(0.46, r) * step(r, 0.78);
        float glyphs = step(0.58, ValueNoise2D(float2(ang * 5.0, r * 12.0))) * step(0.50, r) * step(r, 0.74);
        float core   = smoothstep(0.24, 0.14, r) * (0.5 + 0.5 * sin(ang * 3.0 + t * 1.4));
        mask = saturate(ring1 + ring2 + spokes * 0.75 + glyphs * 0.85 + core * 0.6);
        float pulse = 0.80 + 0.25 * sin(t * 2.4 + r * 6.0);
        em = gEmissiveAndKind.rgb * pulse * 2.4;
        bump = float2(ddx(mask), ddy(mask)) * 8.0;
        normalBlendStrength = 0.60;
    }
    else if (kind == 1) // Frost Patch
    {
        float n = Fbm2D(duv * 5.5);
        mask = smoothstep(0.32, 0.72, n * (1.15 - r * 0.75));
        col *= float3(0.84, 0.93, 1.0);
        float nx = Fbm2D((duv + float2(0.015, 0.0)) * 5.5) - n;
        float nz = Fbm2D((duv + float2(0.0, 0.015)) * 5.5) - n;
        bump = float2(-nx, -nz) * 4.5;
        normalBlendStrength = 0.55;
    }
    else if (kind == 2) // Scorch Mark
    {
        float n = Fbm2D(duv * 4.0);
        mask = smoothstep(0.20, 0.78, (1.0 - r * 0.85) * (0.65 + 0.55 * n));
        col *= float3(0.07, 0.05, 0.04);
        bump = float2(-centered.x, -centered.y) * (0.35 * mask);
        normalBlendStrength = 0.50;
    }
    else if (kind == 3) // Moss Overgrowth
    {
        float n = Fbm2D(duv * 6.5);
        mask = smoothstep(0.36, 0.70, n * (1.1 - r * 0.65));
        col *= float3(0.14, 0.29, 0.10);
        float nx = Fbm2D((duv + float2(0.015, 0.0)) * 6.5) - n;
        float nz = Fbm2D((duv + float2(0.0, 0.015)) * 6.5) - n;
        bump = float2(-nx, -nz) * 6.0;
        normalBlendStrength = 0.65;
    }
    else if (kind == 4) // Cracked Stone
    {
        float v = abs(Fbm2D(duv * 8.0) - 0.5);
        mask = smoothstep(0.065, 0.012, v) * saturate(1.1 - r);
        col *= float3(0.08, 0.07, 0.06);
        float vx = abs(Fbm2D((duv + float2(0.01, 0.0)) * 8.0) - 0.5) - v;
        float vz = abs(Fbm2D((duv + float2(0.0, 0.01)) * 8.0) - 0.5) - v;
        bump = float2(-vx, -vz) * 14.0;
        normalBlendStrength = 0.85;
    }
    else if (kind == 5) // Ochre Expedition Glyph
    {
        float bar1 = smoothstep(0.07, 0.02, abs(centered.x)) * step(abs(centered.y), 0.34);
        float chev = smoothstep(0.07, 0.02, abs(abs(centered.x) - (0.28 - centered.y))) * step(0.0, centered.y) * step(centered.y, 0.32);
        mask = saturate((bar1 + chev) * (0.7 + 0.4 * ValueNoise2D(duv * 14.0)));
        col *= float3(0.88, 0.58, 0.16);
        em = gEmissiveAndKind.rgb * 0.35;
        normalBlendStrength = 0.55;
    }
    else if (kind == 6) // Horror Scratch Marks / Ritual Blood Trail
    {
        float s1 = smoothstep(0.055, 0.012, abs(centered.x - 0.14 + sin(centered.y * 8.0) * 0.04));
        float s2 = smoothstep(0.055, 0.012, abs(centered.x + sin(centered.y * 7.5 + 1.0) * 0.04));
        float s3 = smoothstep(0.055, 0.012, abs(centered.x + 0.14 + sin(centered.y * 8.5 + 2.0) * 0.04));
        mask = saturate((s1 + s2 + s3) * step(abs(centered.y), 0.40) * (0.75 + 0.35 * Fbm2D(duv * 12.0)));
        col = float3(0.55, 0.03, 0.02);
        em  = float3(0.95, 0.12, 0.04) * (0.65 + 0.35 * sin(t * 3.2));
        normalBlendStrength = 0.70;
    }
    else // 7: Bullet / Impact Crater
    {
        float pit = smoothstep(0.45, 0.15, r);
        float rim = smoothstep(0.85, 0.42, r) * (0.55 + 0.45 * ValueNoise2D(duv * 10.0));
        mask = saturate(pit + rim * 0.55);
        col = lerp(float3(0.18, 0.16, 0.15), float3(0.03, 0.03, 0.03), pit);
        bump = float2(centered.x, centered.y) * (pit * 2.2 - rim * 0.8);
        normalBlendStrength = 0.85;
    }

    float alpha = saturate(mask * edgeFade * gColorAndOpacity.a);
    if (alpha < 0.02) discard;

    DecalGBufOut o;
    o.albedoMetal = float4(col, alpha);

    // Perturbed world-space decal normal preserving G-Buffer roughness (alpha write disabled on PSO)
    float3 bumpedN = normalize(decalUp + decalRight * bump.x + decalFwd * bump.y);
    o.normalRough = float4(bumpedN, alpha * normalBlendStrength);

    o.emissiveAo  = float4(em, alpha);
    return o;
}
