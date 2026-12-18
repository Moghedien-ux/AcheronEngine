// Acheron Engine 18.0 — Soft Depth-Faded & World-Lit Ember GPU-Instanced HDR Particles

cbuffer ParticleCB : register(b0)
{
    row_major float4x4 gViewProj;
    float4 gCamRight;              // xyz: camera right, w: invScreenW
    float4 gCamUp;                 // xyz: camera up, w: invScreenH
    float4 gCamForwardAndSoftDist; // xyz: camera forward, w: softFadeDist (0 = off)
    float4 gCamPosAndFogFar;       // xyz: camera pos, w: froxelFarZ
    float4 gSunDirAndInt;          // xyz: sunDir, w: sunIntensity
    float4 gSunColorAndTime;       // rgb: sunColor, w: elapsedTime
    float4 gSkyAmbientAndFogEn;    // rgb: skyAmbient, w: froxelFogEnable
};

struct GpuParticleInstance
{
    float4 posAndSize;     // xyz: world pos, w: billboard radius
    float4 color;          // rgba: HDR linear color + opacity
    float4 rotAndShape;    // x: rotation rad, y: softness (0=spark, 1=soft puff), z: stretch, w: pad
};

StructuredBuffer<GpuParticleInstance> gParticles       : register(t0);
Texture2D<float4>                     gOpaqueSceneCopy : register(t1);
Texture3D<float4>                     gFroxelFog       : register(t2);
SamplerState                          gLinearClamp     : register(s0);

struct PSIn
{
    float4 pos       : SV_Position;
    float2 uv        : TEXCOORD0;
    float4 color     : COLOR0;
    float  shape     : TEXCOORD1;
    float3 worldPos  : TEXCOORD2;
    float  viewDepth : TEXCOORD3;
    float  seed      : TEXCOORD4;
};

static const float2 kQuadCorners[6] =
{
    float2(-1.0, -1.0), float2(-1.0,  1.0), float2( 1.0,  1.0),
    float2(-1.0, -1.0), float2( 1.0,  1.0), float2( 1.0, -1.0)
};

float PtHash21(float2 p)
{
    p = frac(p * float2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return frac(p.x * p.y);
}

float PtValueNoise2D(float2 p)
{
    float2 i = floor(p);
    float2 f = frac(p);
    float2 u = f * f * (3.0 - 2.0 * f);
    return lerp(
        lerp(PtHash21(i), PtHash21(i + float2(1.0, 0.0)), u.x),
        lerp(PtHash21(i + float2(0.0, 1.0)), PtHash21(i + float2(1.0, 1.0)), u.x),
        u.y);
}

PSIn VSMain(uint vid : SV_VertexID, uint iid : SV_InstanceID)
{
    GpuParticleInstance p = gParticles[iid];
    float2 corner = kQuadCorners[vid % 6];

    float c = cos(p.rotAndShape.x);
    float s = sin(p.rotAndShape.x);
    float2 rotCorner = float2(corner.x * c - corner.y * s, corner.x * s + corner.y * c);
    rotCorner.y *= max(p.rotAndShape.z, 1.0);

    float3 worldPos = p.posAndSize.xyz
                    + gCamRight.xyz * (rotCorner.x * p.posAndSize.w)
                    + gCamUp.xyz    * (rotCorner.y * p.posAndSize.w);

    PSIn o;
    o.pos       = mul(float4(worldPos, 1.0), gViewProj);
    o.uv        = corner; // -1..+1
    o.color     = p.color;
    o.shape     = p.rotAndShape.y;
    o.worldPos  = worldPos;
    o.viewDepth = max(dot(worldPos - gCamPosAndFogFar.xyz, gCamForwardAndSoftDist.xyz), 0.05);
    o.seed      = p.rotAndShape.x;
    return o;
}

struct OitOut
{
    float4 accum  : SV_Target0;
    float  reveal : SV_Target1;
};

float4 EvaluateParticleColor(PSIn input, out bool outDiscard)
{
    outDiscard = false;
    float r2 = dot(input.uv, input.uv);
    if (r2 >= 1.0)
    {
        outDiscard = true;
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    float r = sqrt(r2);
    float coreFalloff = pow(saturate(1.0 - r), lerp(2.4, 1.5, input.shape));
    float hotCore     = exp(-r2 * lerp(7.5, 2.2, input.shape));

    // Subtle organic curl modulation for soft smoke/mist puffs
    float puffW = smoothstep(0.35, 0.85, input.shape);
    if (input.shape > 0.2)
    {
        float2 nUv = input.uv * 2.4 + float2(input.seed * 1.7, gSunColorAndTime.w * 0.28);
        float  n   = PtValueNoise2D(nUv) * 0.65 + PtValueNoise2D(nUv * 2.1 - float2(0.0, gSunColorAndTime.w * 0.45)) * 0.35;
        coreFalloff *= lerp(1.0, 0.72 + 0.56 * n, smoothstep(0.2, 0.8, input.shape));
    }

    float alpha = saturate(coreFalloff * input.color.a);

    // Soft depth intersection fade against opaque scene depth
    float2 screenUv = input.pos.xy * float2(gCamRight.w, gCamUp.w);
    if (gCamForwardAndSoftDist.w > 0.005)
    {
        float sceneLinearZ = gOpaqueSceneCopy.SampleLevel(gLinearClamp, saturate(screenUv), 0).a;
        if (sceneLinearZ > 0.05)
        {
            alpha *= saturate((sceneLinearZ - input.viewDepth) / gCamForwardAndSoftDist.w);
        }
    }
    if (alpha < 0.002)
    {
        outDiscard = true;
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    float3 emissiveRgb = input.color.rgb * (0.65 + hotCore * lerp(1.8, 0.35, input.shape));

    // Directional sun + sky wrap lighting for soft smoke/mist/dust while embers keep HDR glow
    float3 N = normalize(gCamRight.xyz * input.uv.x + gCamUp.xyz * input.uv.y - gCamForwardAndSoftDist.xyz * sqrt(saturate(1.0 - r2)));
    float3 sunDir = normalize(gSunDirAndInt.xyz);
    float3 viewDir = normalize(input.worldPos - gCamPosAndFogFar.xyz);
    float  wrapDiff = saturate((dot(N, sunDir) + 0.55) / 1.55);
    float  cosV = dot(viewDir, sunDir);
    float  hg   = 0.25 * (1.0 - 0.55 * 0.55) / pow(max(1.0 + 0.55 * 0.55 - 2.0 * 0.55 * cosV, 0.15), 1.5);
    float3 litTerm = gSunColorAndTime.rgb * (gSunDirAndInt.w * (wrapDiff * 0.32 + hg * 0.18)) + gSkyAmbientAndFogEn.rgb * 0.55;
    float3 rgb = lerp(emissiveRgb, input.color.rgb * max(litTerm, float3(0.18, 0.18, 0.18)), puffW * 0.65);

    // Apply Froxel Volumetric Fog extinction
    if (gSkyAmbientAndFogEn.w > 0.5)
    {
        float slice = log2(max(input.viewDepth, 0.1) / 0.1) / log2(max(gCamPosAndFogFar.w, 10.0) / 0.1);
        float4 fvol = gFroxelFog.SampleLevel(gLinearClamp, float3(saturate(screenUv), saturate(slice)), 0);
        rgb = rgb * lerp(1.0, saturate(fvol.a), 0.75) + fvol.rgb * (puffW * 0.28);
    }

    return float4(rgb, alpha);
}

float4 PSMain(PSIn input) : SV_Target
{
    bool disc = false;
    float4 c = EvaluateParticleColor(input, disc);
    if (disc) discard;
    return c;
}

OitOut PSMain_Oit(PSIn input)
{
    bool disc = false;
    float4 c = EvaluateParticleColor(input, disc);
    if (disc) discard;

    float zNorm = saturate(input.pos.z);
    float w     = clamp(c.a * max(1e-2, 3e3 * pow(1.0 - zNorm, 3.0)), 1e-2, 3e3);

    OitOut o;
    o.accum  = float4(c.rgb * c.a * w, c.a * w);
    o.reveal = c.a;
    return o;
}
