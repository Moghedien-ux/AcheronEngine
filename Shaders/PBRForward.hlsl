// Acheron Engine 5.0 — Forward PBR Shader with Pre-Integrated Multi-Scattering IBL,
// 4-Cascade PCF Shadows, Courtyard Cobblestone + Triplanar Terrain, Beer-Lambert Caustics Water & Foliage Wind.

#include "Common.hlsli"

StructuredBuffer<GpuLight>           gLights        : register(t0, space0);
Texture2D<float>                     gShadowMap     : register(t1, space0);
StructuredBuffer<GpuBoneMatrix>      gBoneMatrices  : register(t2, space0);
Texture2D<float2>                    gBrdfLut       : register(t3, space0);
Texture2D<float4>                    gEnvMap        : register(t4, space0);
Texture2D<float>                     gSnowTrailMap  : register(t5, space0);
Texture2D                            gTextures[256] : register(t0, space1);

SamplerState           gAnisoWrap   : register(s0);
SamplerState           gLinearClamp : register(s1);
SamplerComparisonState gShadowCmp   : register(s2);

struct VSInput
{
    float3 position    : POSITION;
    float3 normal      : NORMAL;
    float4 tangent     : TANGENT;
    float2 texCoord    : TEXCOORD0;
    float4 color       : COLOR0;
    uint4  boneIndices : BLENDINDICES0;
    float4 boneWeights : BLENDWEIGHT0;
};

struct PSInput
{
    float4 svPos     : SV_Position;
    float3 worldPos  : TEXCOORD0;
    float3 normal    : TEXCOORD1;
    float3 tangent   : TEXCOORD2;
    float3 bitangent : TEXCOORD3;
    float2 uv        : TEXCOORD4;
    float  viewDepth : TEXCOORD5;
    float4 color     : COLOR0;
};

static const float2 kPoissonDisk[16] =
{
    float2(-0.94201624, -0.39906216), float2( 0.94558609, -0.76890725),
    float2(-0.09418410, -0.92938870), float2( 0.34495938,  0.29387760),
    float2(-0.91588581,  0.45771432), float2(-0.81544232, -0.87912464),
    float2(-0.38277543,  0.27676845), float2( 0.97484398,  0.75648379),
    float2( 0.44323325, -0.97511554), float2( 0.53742981, -0.47373420),
    float2(-0.26496911, -0.41893023), float2( 0.79197514,  0.19090188),
    float2(-0.24188840,  0.99706507), float2(-0.81409955,  0.91437590),
    float2( 0.19984126,  0.78641367), float2( 0.14383161, -0.14100790)
};

static const float2 kCascadeAtlasOffsets[4] =
{
    float2(0.0, 0.0),
    float2(0.5, 0.0),
    float2(0.0, 0.5),
    float2(0.5, 0.5)
};

// Roughness-aware equirectangular HDR environment filter (L1-cached 5-tap + hemisphere irradiance blend)
float3 SamplePrefilteredEnv(float3 R, float roughness, float3 irradiance)
{
    float2 uv = DirToEquirectUV(R);
    float spread = roughness * roughness * 0.075;
    float3 env = gEnvMap.SampleLevel(gLinearClamp, uv, 0).rgb;
    if (roughness > 0.12)
    {
        float3 s1 = gEnvMap.SampleLevel(gLinearClamp, float2(frac(uv.x + spread), clamp(uv.y + spread * 0.6, 0.01, 0.99)), 0).rgb;
        float3 s2 = gEnvMap.SampleLevel(gLinearClamp, float2(frac(uv.x - spread), clamp(uv.y + spread * 0.6, 0.01, 0.99)), 0).rgb;
        float3 s3 = gEnvMap.SampleLevel(gLinearClamp, float2(frac(uv.x + spread), clamp(uv.y - spread * 0.6, 0.01, 0.99)), 0).rgb;
        float3 s4 = gEnvMap.SampleLevel(gLinearClamp, float2(frac(uv.x - spread), clamp(uv.y - spread * 0.6, 0.01, 0.99)), 0).rgb;
        float3 blurred = (env * 2.0 + s1 + s2 + s3 + s4) / 6.0;
        env = lerp(env, blurred, saturate((roughness - 0.12) * 2.2));
    }
    return lerp(env, irradiance, pow(roughness, 1.85) * 0.82);
}

// Procedural Courtyard Flagstone / Cobblestone Ashlar Block Pattern (for Terrain Splat G)
void EvaluateCobblestone(float2 xz, out float3 col, out float rough, out float2 grad)
{
    float2 p = xz * 0.62;
    float row = floor(p.y);
    float2 st = float2(p.x + frac(row * 0.5) * 1.0, p.y);
    float2 cell = floor(st);
    float2 f = frac(st);

    // Subtle per-stone warp so joints look hand-carved
    float warp = (ValueNoise2D(xz * 1.45) - 0.5) * 0.085;
    float2 fc = saturate(f + warp);

    float edgeX = min(fc.x, 1.0 - fc.x);
    float edgeY = min(fc.y, 1.0 - fc.y);
    float joint = min(edgeX, edgeY);

    float stoneMask = smoothstep(0.045, 0.115, joint);
    float bevel     = smoothstep(0.045, 0.175, joint);
    float stoneRand = Hash21(cell + float2(13.7, 29.1));
    float micro     = Fbm2D(xz * 2.4);

    float3 stoneBase = lerp(float3(0.36, 0.34, 0.31), float3(0.55, 0.51, 0.44), stoneRand);
    stoneBase *= (0.84 + micro * 0.32) * (0.86 + bevel * 0.14);

    // Moss & dark earth mortar between flagstones
    float mossPatch = smoothstep(0.42, 0.72, Fbm2D(xz * 0.45));
    float3 mortarCol = lerp(float3(0.16, 0.14, 0.11), float3(0.14, 0.25, 0.10), mossPatch);

    col   = lerp(mortarCol, stoneBase, stoneMask);
    rough = lerp(0.94, 0.54 + micro * 0.22, stoneMask);

    // Analytical bevel gradient for crisp carved stone relief normals
    float gx = (fc.x < 0.16) ? (1.0 - fc.x / 0.16) : ((fc.x > 0.84) ? -(fc.x - 0.84) / 0.16 : 0.0);
    float gy = (fc.y < 0.16) ? (1.0 - fc.y / 0.16) : ((fc.y > 0.84) ? -(fc.y - 0.84) / 0.16 : 0.0);
    grad = float2(gx, gy) * (0.45 + 0.35 * stoneMask);
}

float SampleCascadeShadow(uint cascadeIdx, float3 worldPos, float3 N, float3 L)
{
    float NdotL = saturate(dot(N, L));
    float cascadeScale = (cascadeIdx == 0) ? 0.85 : ((cascadeIdx == 1) ? 1.5 : ((cascadeIdx == 2) ? 2.6 : 4.2));
    float normalOffset = gShadowParams.w * cascadeScale * (1.0 - NdotL * 0.65);

    float4 shadowClip = mul(float4(worldPos + N * normalOffset, 1.0), gCascadeViewProj[cascadeIdx]);
    float3 ndc = shadowClip.xyz / max(shadowClip.w, 1e-5);

    float2 localUv = float2(ndc.x * 0.5 + 0.5, -ndc.y * 0.5 + 0.5);
    if (localUv.x <= 0.004 || localUv.x >= 0.996 || localUv.y <= 0.004 || localUv.y >= 0.996 || ndc.z <= 0.0 || ndc.z >= 1.0)
        return 1.0;

    float bias = gSunColorAndShadowBias.w * cascadeScale * max(0.30, 1.0 - NdotL);
    float refDepth = ndc.z - bias;

    float angle = frac(sin(dot(worldPos.xz, float2(12.9898, 78.233))) * 43758.5453) * TWO_PI;
    float s = sin(angle);
    float c = cos(angle);
    float2x2 rot = float2x2(c, -s, s, c);

    float2 atlasOffset = kCascadeAtlasOffsets[cascadeIdx];
    float radius = gShadowParams.x * 1.95;
    float lit = 0.0;
    [unroll]
    for (int i = 0; i < 16; ++i)
    {
        float2 off = mul(kPoissonDisk[i], rot) * radius;
        float2 clampedLocal = clamp(localUv + off * 2.0, 0.002, 0.998);
        float2 atlasUv = atlasOffset + clampedLocal * 0.5;
        lit += gShadowMap.SampleCmpLevelZero(gShadowCmp, atlasUv, refDepth);
    }
    lit /= 16.0;

    float edgeFade = saturate((0.5 - max(abs(localUv.x - 0.5), abs(localUv.y - 0.5))) * 14.0);
    return lerp(1.0, lerp(1.0 - gShadowParams.y, 1.0, lit), edgeFade);
}

float ComputeCascadedShadow(float3 worldPos, float3 N, float3 L, float viewDepth, out uint outCascadeIdx)
{
    outCascadeIdx = 3;
    if (viewDepth < gCascadeSplits.x)      outCascadeIdx = 0;
    else if (viewDepth < gCascadeSplits.y) outCascadeIdx = 1;
    else if (viewDepth < gCascadeSplits.z) outCascadeIdx = 2;

    if (gShadowParams.z < 0.5) return 1.0;
    return SampleCascadeShadow(outCascadeIdx, worldPos, N, L);
}

PSInput VSMain(VSInput input)
{
    PSInput output;

    float4 localPos = float4(input.position, 1.0);
    float3 localN   = input.normal;
    float3 localT   = input.tangent.xyz;

    if ((gTextureIndices.w & MAT_FLAG_SKINNED) != 0)
    {
        float4x4 skin =
            gBoneMatrices[min(input.boneIndices.x, 255u)].m * input.boneWeights.x +
            gBoneMatrices[min(input.boneIndices.y, 255u)].m * input.boneWeights.y +
            gBoneMatrices[min(input.boneIndices.z, 255u)].m * input.boneWeights.z +
            gBoneMatrices[min(input.boneIndices.w, 255u)].m * input.boneWeights.w;

        localPos = mul(localPos, skin);
        localN   = mul(float4(localN, 0.0), skin).xyz;
        localT   = mul(float4(localT, 0.0), skin).xyz;
    }

    float4 worldPos = mul(localPos, gWorld);
    float3 rawN = mul(float4(localN, 0.0), gNormalMatrix).xyz;
    float3 N = (dot(rawN, rawN) > 1e-8) ? normalize(rawN) : float3(0.0, 1.0, 0.0);

    // Foliage organic GPU wind sway (weighted by vertex color alpha)
    if ((gTextureIndices.w & MAT_FLAG_FOLIAGE_WIND) != 0)
    {
        float t = gCameraPosAndTime.w;
        float w = input.color.a * gSpecialParams.y * gCloudAndWindParams.z;
        float gust = 0.7 + 0.3 * sin(t * 0.65 + worldPos.x * 0.08);
        float swayX = sin(t * 2.1 + worldPos.x * 0.45 + worldPos.z * 0.35) * gust;
        float swayZ = cos(t * 1.7 + worldPos.z * 0.50 + worldPos.y * 0.30) * gust;
        worldPos.x += swayX * w * 0.28;
        worldPos.z += swayZ * w * 0.20;
        worldPos.y -= abs(swayX) * w * 0.04;
    }

    // Real-time Deformable Snow Trail vertex depression on snow-covered terrain!
    if ((gTextureIndices.w & MAT_FLAG_TERRAIN_SPLAT) != 0 && gWeatherParams.w > 0.01)
    {
        float2 trUv = (worldPos.xz - gSnowTrailBounds.xy) / max(gSnowTrailBounds.z * 2.0, 1.0) + 0.5;
        if (trUv.x > 0.01 && trUv.x < 0.99 && trUv.y > 0.01 && trUv.y < 0.99)
        {
            float trailD = gSnowTrailMap.SampleLevel(gLinearClamp, trUv, 0);
            float snowPresent = saturate(input.color.a + gWeatherParams.x);
            worldPos.y -= trailD * 0.24 * snowPresent * gWeatherParams.w;
        }
    }

    // Animated Gerstner wave vertex displacement for Water surfaces
    if ((gTextureIndices.w & MAT_FLAG_WATER) != 0)
    {
        float t = gCameraPosAndTime.w;
        float amp = max(gSpecialParams.z, 0.12);
        float w1 = sin(worldPos.x * 0.42 + worldPos.z * 0.28 + t * 1.75) * amp * 0.55;
        float w2 = sin(worldPos.x * -0.26 + worldPos.z * 0.58 + t * 2.15) * amp * 0.38;
        float w3 = cos(worldPos.x * 0.85 - worldPos.z * 0.62 + t * 2.85) * amp * 0.20;
        worldPos.y += (w1 + w2 + w3);

        float dX = cos(worldPos.x * 0.42 + worldPos.z * 0.28 + t * 1.75) * amp * 0.23
                 - cos(worldPos.x * -0.26 + worldPos.z * 0.58 + t * 2.15) * amp * 0.10;
        float dZ = cos(worldPos.x * 0.42 + worldPos.z * 0.28 + t * 1.75) * amp * 0.15
                 + cos(worldPos.x * -0.26 + worldPos.z * 0.58 + t * 2.15) * amp * 0.22;
        N = normalize(float3(-dX, 1.0, -dZ));
    }

    float4 viewPos  = mul(worldPos, gView);
    output.svPos    = mul(worldPos, gViewProj);
    output.worldPos = worldPos.xyz;
    output.viewDepth = max(viewPos.z, 0.0);

    float3 rawT = mul(float4(localT, 0.0), gWorld).xyz;
    float3 T = rawT - dot(rawT, N) * N;
    if (dot(T, T) > 1e-8)
    {
        T = normalize(T);
    }
    else
    {
        float3 fallbackUp = abs(N.y) < 0.99 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
        T = normalize(cross(fallbackUp, N));
    }
    float3 B = cross(N, T) * (input.tangent.w < 0.0 ? -1.0 : 1.0);

    output.normal    = N;
    output.tangent   = T;
    output.bitangent = B;
    output.uv        = input.texCoord * gUvAndSelection.xy + gClearcoatAndUvOffset.zw;
    output.color     = input.color;
    return output;
}

float4 PSMain(PSInput input, bool isFrontFace : SV_IsFrontFace) : SV_Target
{
    if (gUvAndSelection.w > 0.5)
    {
        float3 wireCol = gUvAndSelection.z > 0.5 ? float3(1.0, 0.65, 0.12) : float3(0.28, 0.86, 0.96);
        return float4(wireCol, 1.0);
    }

    uint albedoIdx = min(gTextureIndices.x, 255u);
    uint normalIdx = min(gTextureIndices.y, 255u);
    uint mrIdx     = min(gTextureIndices.z, 255u);

    float3 N = normalize(input.normal);
    if (!isFrontFace) N = -N;
    float3 V = normalize(gCameraPosAndTime.xyz - input.worldPos);

    float3 albedo;
    float metallic   = saturate(gPbrParams.x);
    float roughness  = clamp(gPbrParams.y, 0.04, 1.0);
    float ao         = saturate(gPbrParams.z);
    float clearcoat  = saturate(gClearcoatAndUvOffset.x);
    float ccRough    = clamp(gClearcoatAndUvOffset.y, 0.04, 1.0);
    float subsurface = saturate(gSpecialParams.x);
    float opacity    = gBaseColor.a;

    // -------------------------------------------------------------------------
    // Special Surface A: 4-Layer Triplanar Landscape + Carved Courtyard Cobblestones
    // -------------------------------------------------------------------------
    if ((gTextureIndices.w & MAT_FLAG_TERRAIN_SPLAT) != 0)
    {
        float3 wp = input.worldPos;
        float slope = 1.0 - saturate(N.y);

        // Painted RGBA splat weights (R=Meadow Grass, G=Carved Cobblestone Courtyard, B=Stratified Cliff Granite, A=Alpine Snow)
        float4 splat = max(input.color, 0.0001);
        splat.b += smoothstep(0.20, 0.46, slope) * 2.5;
        splat.a += smoothstep(9.2, 14.2, wp.y) * saturate(1.0 - slope * 1.45) * 1.65;
        splat.a += gWeatherParams.x * saturate(1.0 - slope * 1.35) * 2.4;
        splat /= max(splat.r + splat.g + splat.b + splat.a, 1e-4);

        // Multi-scale organic + triplanar detail
        float nMicro  = Fbm2D(wp.xz * 0.52);
        float nBlade  = ValueNoise2D(wp.xz * 3.8);
        float nMacro  = Fbm2D(wp.xz * 0.062);

        // Stratified triplanar granite cliffs
        float strata  = 0.5 + 0.5 * sin(wp.y * 2.4 + Fbm2D(wp.xz * 0.25) * 4.5);
        float triX    = Fbm2D(float2(wp.z * 0.34, wp.y * 0.52));
        float triZ    = Fbm2D(float2(wp.x * 0.34, wp.y * 0.52));
        float3 triW   = abs(N);
        triW = triW / max(triW.x + triW.y + triW.z, 1e-4);
        float rockPattern = (triX * triW.x + nMicro * triW.y + triZ * triW.z) * 0.72 + strata * 0.28;

        // Lush alpine meadow grass with subtle sunlit clover/moss variation
        float3 grassDeep = float3(0.11, 0.26, 0.08);
        float3 grassLush = float3(0.26, 0.44, 0.14);
        float3 grassWarm = float3(0.32, 0.40, 0.14);
        float3 grassCol  = lerp(grassDeep, grassLush, saturate(nMacro * 0.65 + nMicro * 0.45));
        grassCol = lerp(grassCol, grassWarm, smoothstep(0.62, 0.88, nMacro) * 0.45) * (0.85 + nBlade * 0.26);

        // Carved Courtyard Cobblestone Flagstones
        float3 cobbleCol;
        float  cobbleRough;
        float2 cobbleGrad;
        EvaluateCobblestone(wp.xz, cobbleCol, cobbleRough, cobbleGrad);

        // Stratified Cliff Granite & Crystalline Alpine Snow
        float3 cliffCol = lerp(float3(0.21, 0.22, 0.25), float3(0.50, 0.47, 0.43), rockPattern);
        float  sparkle  = pow(ValueNoise2D(wp.xz * 22.0 + V.xz * 2.8), 14.0) * 0.78;
        float3 snowCol  = lerp(float3(0.78, 0.87, 0.96), float3(0.99, 0.99, 1.00), nMicro) + sparkle;

        // Real-time Deformable Snow Trail Trench Shading & Slope Normals!
        float2 trailGrad = float2(0.0, 0.0);
        if (gWeatherParams.w > 0.01 && splat.a > 0.08)
        {
            float2 trUv = (wp.xz - gSnowTrailBounds.xy) / max(gSnowTrailBounds.z * 2.0, 1.0) + 0.5;
            if (trUv.x > 0.01 && trUv.x < 0.99 && trUv.y > 0.01 && trUv.y < 0.99)
            {
                float dC = gSnowTrailMap.SampleLevel(gLinearClamp, trUv, 0);
                if (dC > 0.005)
                {
                    float e = 1.0 / 512.0;
                    float dR = gSnowTrailMap.SampleLevel(gLinearClamp, trUv + float2(e, 0.0), 0);
                    float dU = gSnowTrailMap.SampleLevel(gLinearClamp, trUv + float2(0.0, e), 0);
                    trailGrad = float2(dR - dC, dU - dC) * 18.0 * splat.a * gWeatherParams.w;
                    // Compressed icy-blue subsurface shadowing inside carved footprints
                    snowCol = lerp(snowCol, float3(0.46, 0.62, 0.82), saturate(dC * 0.72));
                    ao *= lerp(1.0, 0.68, saturate(dC));
                }
            }
        }

        // Wet shoreline gravel & darkening near alpine water level
        float shoreWet = 1.0 - smoothstep(gCloudAndWindParams.w - 0.35, gCloudAndWindParams.w + 1.45, wp.y);

        albedo = grassCol * splat.r + cobbleCol * splat.g + cliffCol * splat.b + snowCol * splat.a;
        albedo = lerp(albedo, float3(0.38, 0.35, 0.28), shoreWet * 0.72);
        roughness = lerp(0.86 * splat.r + cobbleRough * splat.g + 0.90 * splat.b + 0.34 * splat.a, 0.22, shoreWet);
        metallic = 0.0;

        // Perturb terrain normal with high-res micro-detail + cobblestone mortar relief + snow trench normal
        float3 mapN = gTextures[NonUniformResourceIndex(normalIdx)].Sample(gAnisoWrap, wp.xz * 0.26).xyz * 2.0 - 1.0;
        mapN.xy = mapN.xy * (0.68 + splat.b * 0.82) + cobbleGrad * splat.g * 0.75 + trailGrad;
        float3x3 TBN = float3x3(normalize(input.tangent), normalize(input.bitangent), N);
        N = normalize(mul(mapN, TBN));
    }
    // -------------------------------------------------------------------------
    // Special Surface B: Beer-Lambert Alpine Water with Caustics & Foam
    // -------------------------------------------------------------------------
    else if ((gTextureIndices.w & MAT_FLAG_WATER) != 0)
    {
        float t = gCameraPosAndTime.w;
        float2 uv1 = input.worldPos.xz * 0.11 + float2(t * 0.045, t * 0.025);
        float2 uv2 = input.worldPos.xz * 0.19 - float2(t * 0.032, -t * 0.048);
        float3 n1 = gTextures[NonUniformResourceIndex(normalIdx)].Sample(gAnisoWrap, uv1).xyz * 2.0 - 1.0;
        float3 n2 = gTextures[NonUniformResourceIndex(normalIdx)].Sample(gAnisoWrap, uv2).xyz * 2.0 - 1.0;
        float3 rippleN = normalize(float3((n1.xy + n2.xy) * 0.42, 1.0));
        float3x3 TBN = float3x3(normalize(input.tangent), normalize(input.bitangent), N);
        N = normalize(mul(rippleN, TBN));

        // Animated dual-layer underwater caustics + Beer-Lambert deep turquoise absorption
        float c1 = ValueNoise2D(input.worldPos.xz * 0.95 + float2(t * 0.35, -t * 0.22));
        float c2 = ValueNoise2D(input.worldPos.xz * 1.45 - float2(t * 0.28, t * 0.38));
        float caustic = pow(saturate(1.0 - abs(c1 - c2) * 3.8), 3.0) * 0.38;

        float distToCenter = length(input.worldPos.xz);
        float depthProxy = saturate(distToCenter * 0.045);
        float3 shallowCol = float3(0.08, 0.46, 0.50);
        float3 deepCol    = float3(0.02, 0.14, 0.24);
        float3 waterBody  = lerp(shallowCol, deepCol, depthProxy) + float3(0.18, 0.55, 0.62) * caustic;

        float foamNoise = Fbm2D(input.worldPos.xz * 0.36 + float2(t * 0.16, -t * 0.11));
        float crestFoam = smoothstep(0.64, 0.86, foamNoise) * 0.28;
        albedo    = lerp(waterBody, float3(0.90, 0.96, 0.99), crestFoam);
        metallic  = 0.02;
        roughness = lerp(0.045, 0.34, crestFoam);
        clearcoat = 0.96;
        ccRough   = 0.04;
        opacity   = saturate(0.74 + crestFoam * 0.24);
    }
    // -------------------------------------------------------------------------
    // Standard PBR Surface (Bindless 512x512 Albedo + Normal + MR + Clearcoat)
    // -------------------------------------------------------------------------
    else
    {
        float2 uv = input.uv;
        float3x3 TBN = float3x3(normalize(input.tangent), normalize(input.bitangent), N);

        // Steep Parallax Occlusion Mapping (POM) for true 3D masonry/cobble/stone depth
        if (gWeatherParams.z > 0.01 && gPbrParams.w > 0.25 && input.viewDepth < 26.0 && (gTextureIndices.w & MAT_FLAG_SKINNED) == 0)
        {
            float3 viewTS = normalize(float3(dot(V, TBN[0]), dot(V, TBN[1]), max(dot(V, N), 0.22)));
            float pomFade = saturate(1.0 - input.viewDepth / 26.0) * gWeatherParams.z * 0.028;
            float2 deltaUv = (viewTS.xy / max(viewTS.z, 0.28)) * pomFade;
            const int kPomSteps = 6;
            float layerDepth = 1.0 / float(kPomSteps);
            float curLayer = 0.0;
            float2 curUv = uv;
            float h = dot(gTextures[NonUniformResourceIndex(albedoIdx)].SampleLevel(gAnisoWrap, curUv, 0).rgb, float3(0.33, 0.5, 0.17));
            [unroll]
            for (int ps = 0; ps < kPomSteps; ++ps)
            {
                if (curLayer >= (1.0 - h)) break;
                curUv -= deltaUv * layerDepth;
                curLayer += layerDepth;
                h = dot(gTextures[NonUniformResourceIndex(albedoIdx)].SampleLevel(gAnisoWrap, curUv, 0).rgb, float3(0.33, 0.5, 0.17));
            }
            uv = curUv;
        }

        float4 texAlbedo = gTextures[NonUniformResourceIndex(albedoIdx)].Sample(gAnisoWrap, uv);
        albedo = texAlbedo.rgb * gBaseColor.rgb * input.color.rgb;

        float4 texMR = gTextures[NonUniformResourceIndex(mrIdx)].Sample(gAnisoWrap, uv);
        metallic  = saturate(gPbrParams.x * texMR.b);
        roughness = clamp(gPbrParams.y * texMR.g, 0.04, 1.0);
        ao        = saturate(gPbrParams.z * texMR.r);

        if (gPbrParams.w > 0.001)
        {
            float3 mapN = gTextures[NonUniformResourceIndex(normalIdx)].Sample(gAnisoWrap, uv).xyz * 2.0 - 1.0;
            mapN.xy *= gPbrParams.w;
            N = normalize(mul(mapN, TBN));
        }

        // Dynamic Global Snow Accumulation on upward-facing ruins, rocks & foliage!
        if (gWeatherParams.x > 0.01 && (gTextureIndices.w & MAT_FLAG_SKINNED) == 0)
        {
            float upMask = smoothstep(0.42, 0.78, N.y) * gWeatherParams.x;
            float snNoise = Fbm2D(input.worldPos.xz * 0.85);
            float snowMask = saturate(upMask * (0.65 + 0.55 * snNoise));
            float spark = pow(ValueNoise2D(input.worldPos.xz * 22.0 + V.xz * 2.5), 14.0) * 0.65;
            float3 snCol = float3(0.86, 0.92, 0.99) + spark;
            albedo = lerp(albedo, snCol, snowMask);
            roughness = lerp(roughness, 0.34, snowMask);
            metallic *= (1.0 - snowMask);
        }
    }

    // Dynamic Rain / Glacial Wetness on all non-water surfaces (darkening, glossy sheen, rain ripples!)
    if (gWeatherParams.y > 0.01 && (gTextureIndices.w & MAT_FLAG_WATER) == 0)
    {
        float wet = gWeatherParams.y * saturate(0.45 + 0.55 * saturate(N.y));
        albedo *= lerp(1.0, 0.58, wet * (1.0 - metallic));
        roughness = clamp(lerp(roughness, 0.12, wet * 0.82), 0.04, 1.0);
        clearcoat = max(clearcoat, wet * 0.78);
        ccRough   = min(ccRough, 0.08);
        if (N.y > 0.72)
        {
            float t = gCameraPosAndTime.w;
            float2 rpCell = floor(input.worldPos.xz * 2.4);
            float2 rpFrac = frac(input.worldPos.xz * 2.4) - 0.5;
            float rpPhase = frac(t * 1.4 + Hash21(rpCell));
            float ring = sin((length(rpFrac) - rpPhase * 0.48) * 34.0) * (1.0 - rpPhase) * smoothstep(0.48, 0.02, length(rpFrac));
            N = normalize(N + float3(rpFrac.x, 0.0, rpFrac.y) * ring * wet * 0.45);
        }
    }

    float3 F0 = lerp(float3(0.04, 0.04, 0.04), albedo, metallic);

    float3 sunDir = normalize(gSunDirAndIntensity.xyz);
    uint cascadeIdx = 0;
    float shadowFactor = ComputeCascadedShadow(input.worldPos, N, sunDir, input.viewDepth, cascadeIdx);

    uint debugMode = gLightMeta.y;
    if (debugMode == 1) return float4(albedo, 1.0);
    if (debugMode == 2) return float4(N * 0.5 + 0.5, 1.0);
    if (debugMode == 3) return float4(roughness, roughness, roughness, 1.0);
    if (debugMode == 4) return float4(metallic, metallic, metallic, 1.0);
    if (debugMode == 5) return float4(shadowFactor, shadowFactor, shadowFactor, 1.0);
    if (debugMode == 6)
    {
        static const float3 kCsmTint[4] = {
            float3(0.20, 0.95, 0.35), float3(0.20, 0.82, 0.98),
            float3(1.00, 0.85, 0.18), float3(0.98, 0.25, 0.25)
        };
        return float4(lerp(albedo * 0.4, kCsmTint[cascadeIdx], 0.65) * shadowFactor, 1.0);
    }

    // 1. Primary Sun Directional Light
    float3 directLo = 0.0;
    if (gSunDirAndIntensity.w > 0.001)
    {
        float3 sunRad = gSunColorAndShadowBias.rgb * gSunDirAndIntensity.w;
        directLo += EvaluatePbrDirect(N, V, sunDir, sunRad, albedo, metallic, roughness, F0, clearcoat, ccRough, subsurface) * shadowFactor;
    }

    // 2. Dynamic Scene Lights (Point / Spot / Extra Directional)
    uint lightCount = min(gLightMeta.x, 64u);
    for (uint i = 0; i < lightCount; ++i)
    {
        GpuLight lgt = gLights[i];
        uint lType = (uint)(lgt.positionAndType.w + 0.5);
        float3 lightCol = lgt.colorAndIntensity.rgb * lgt.colorAndIntensity.w;

        if (lType == LIGHT_DIRECTIONAL)
        {
            float3 L = normalize(-lgt.directionAndRange.xyz);
            directLo += EvaluatePbrDirect(N, V, L, lightCol, albedo, metallic, roughness, F0, clearcoat, ccRough, subsurface);
        }
        else
        {
            float3 toLight = lgt.positionAndType.xyz - input.worldPos;
            float dist = length(toLight);
            float range = max(lgt.directionAndRange.w, 0.01);
            if (dist < range)
            {
                float3 L = toLight / max(dist, 1e-4);
                float ratio = dist / range;
                float ratio2 = ratio * ratio;
                float smoothWin = saturate(1.0 - ratio2 * ratio2);
                float atten = (smoothWin * smoothWin) / (dist * dist + 0.25);

                if (lType == LIGHT_SPOT)
                {
                    float cosTheta = dot(-L, normalize(lgt.directionAndRange.xyz));
                    float spotFactor = saturate((cosTheta - lgt.spotParams.y) / max(lgt.spotParams.x - lgt.spotParams.y, 1e-4));
                    atten *= spotFactor * spotFactor;
                }
                directLo += EvaluatePbrDirect(N, V, L, lightCol * atten, albedo, metallic, roughness, F0, clearcoat, ccRough, subsurface);
            }
        }
    }

    // 3. Pre-Integrated Split-Sum GGX IBL + Fdez-Aguera Multi-Scattering Energy Conservation
    float NdotV = max(dot(N, V), 1e-4);
    float3 R = reflect(-V, N);

    float hemiT = N.y * 0.5 + 0.5;
    float3 irradiance = lerp(gGroundColorAndFogDens.rgb, lerp(gSkyHorizonAndFogStart.rgb, gSkyZenithAndAmbient.rgb, saturate(N.y)), hemiT);
    float2 brdf = gBrdfLut.SampleLevel(gLinearClamp, float2(NdotV, roughness), 0);
    float3 prefilteredEnv = SamplePrefilteredEnv(R, roughness, irradiance);

    float3 diffuseIBL, specularIBL;
    ComputeMultiScatterIBL(F0, brdf, albedo, metallic, prefilteredEnv, irradiance, diffuseIBL, specularIBL);

    if (clearcoat > 0.001)
    {
        float Fc = (0.04 + 0.96 * pow(saturate(1.0 - NdotV), 5.0)) * clearcoat;
        float3 ccRefl = SamplePrefilteredEnv(R, ccRough, irradiance);
        specularIBL = specularIBL * (1.0 - Fc) + ccRefl * Fc;
    }

    float3 ambientLo = (diffuseIBL + specularIBL) * gSkyZenithAndAmbient.w * ao;

    // Water Fresnel boost for mirror-sharp alpine sky & cloud reflections
    if ((gTextureIndices.w & MAT_FLAG_WATER) != 0)
    {
        float waterFresnel = 0.05 + 0.95 * pow(1.0 - NdotV, 4.4);
        float3 sharpWaterRefl = SamplePrefilteredEnv(R, 0.04, irradiance);
        ambientLo = lerp(ambientLo, sharpWaterRefl * 1.18, waterFresnel * 0.78);
        opacity = saturate(lerp(0.68, 0.97, waterFresnel));
    }

    // 4. Emissive
    float3 emissive = gEmissiveAndStrength.rgb * gEmissiveAndStrength.w;
    float3 color = directLo + ambientLo + emissive;

    // 5. Exponential Height + Distance Atmospheric Aerial Perspective Fog
    float fogDensity = gGroundColorAndFogDens.w;
    if (fogDensity > 1e-5)
    {
        float dist = length(input.worldPos - gCameraPosAndTime.xyz);
        float fogDist = max(0.0, dist - gSkyHorizonAndFogStart.w);
        float heightAtten = exp(-max(input.worldPos.y - 1.5, 0.0) * 0.042);
        float fogFactor = 1.0 - exp(-fogDist * fogDensity * (0.45 + 0.55 * heightAtten));
        float3 viewDir = normalize(input.worldPos - gCameraPosAndTime.xyz);
        float3 fogColor = EvaluateProceduralSky(viewDir, sunDir, gSkyZenithAndAmbient.rgb, gSkyHorizonAndFogStart.rgb,
                                                gGroundColorAndFogDens.rgb, gSunColorAndShadowBias.rgb, false);
        color = lerp(color, fogColor, saturate(fogFactor * 0.88));
    }

    // 6. Editor Selection Fresnel Rim
    if (gUvAndSelection.z > 0.5)
    {
        float rim = pow(1.0 - NdotV, 2.5);
        color += float3(1.0, 0.56, 0.12) * (0.10 + rim * 0.75);
    }

    return float4(color, opacity);
}
