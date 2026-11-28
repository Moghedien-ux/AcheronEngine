#include "Common.hlsli"

StructuredBuffer<GpuLight>           gLights       : register(t0, space0);
Texture2D<float>                     gShadowMap    : register(t1, space0);
StructuredBuffer<row_major float4x4> gBoneMatrices : register(t2, space0);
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

    float angle = frac(sin(dot(worldPos.xz, float2(12.9898, 78.233))) * 43758.5453) * 6.2831853;
    float s = sin(angle);
    float c = cos(angle);
    float2x2 rot = float2x2(c, -s, s, c);

    float2 atlasOffset = kCascadeAtlasOffsets[cascadeIdx];
    float radius = gShadowParams.x * 1.95; // Atlas texel size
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
            gBoneMatrices[min(input.boneIndices.x, 63u)] * input.boneWeights.x +
            gBoneMatrices[min(input.boneIndices.y, 63u)] * input.boneWeights.y +
            gBoneMatrices[min(input.boneIndices.z, 63u)] * input.boneWeights.z +
            gBoneMatrices[min(input.boneIndices.w, 63u)] * input.boneWeights.w;

        localPos = mul(localPos, skin);
        localN   = mul(float4(localN, 0.0), skin).xyz;
        localT   = mul(float4(localT, 0.0), skin).xyz;
    }

    float4 worldPos = mul(localPos, gWorld);
    float3 rawN = mul(float4(localN, 0.0), gNormalMatrix).xyz;
    float3 N = (dot(rawN, rawN) > 1e-8) ? normalize(rawN) : float3(0.0, 1.0, 0.0);

    // Foliage organic GPU wind sway (weighted by vertex color alpha!)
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

    float3 albedo;
    float metallic   = saturate(gPbrParams.x);
    float roughness  = clamp(gPbrParams.y, 0.04, 1.0);
    float ao         = saturate(gPbrParams.z);
    float clearcoat  = saturate(gClearcoatAndUvOffset.x);
    float ccRough    = clamp(gClearcoatAndUvOffset.y, 0.04, 1.0);
    float subsurface = saturate(gSpecialParams.x);
    float opacity    = gBaseColor.a;

    // -------------------------------------------------------------------------
    // Special Surface A: 4-Layer Triplanar Landscape Splatting (Grass / Path / Cliff Rock / Snow)
    // -------------------------------------------------------------------------
    if ((gTextureIndices.w & MAT_FLAG_TERRAIN_SPLAT) != 0)
    {
        float3 wp = input.worldPos;
        float slope = 1.0 - saturate(N.y);

        // Painted RGBA splat weights (R=Grass, G=Dirt/StonePath, B=CliffRock, A=AlpineSnow)
        float4 splat = max(input.color, 0.0001);
        // Auto-blend cliff rock on steep slopes & snow on high peaks
        splat.b += smoothstep(0.22, 0.48, slope) * 2.2;
        splat.a += smoothstep(9.5, 14.5, wp.y) * saturate(1.0 - slope * 1.4) * 1.5;
        splat /= max(splat.r + splat.g + splat.b + splat.a, 1e-4);

        // Multi-scale procedural + triplanar texture detail
        float nMicro = Fbm2D(wp.xz * 0.45);
        float nMacro = Fbm2D(wp.xz * 0.065);
        float triX   = Fbm2D(wp.zy * 0.38);
        float triZ   = Fbm2D(wp.xy * 0.38);
        float3 triW  = abs(N);
        triW = triW / max(triW.x + triW.y + triW.z, 1e-4);
        float rockPattern = triX * triW.x + nMicro * triW.y + triZ * triW.z;

        float3 grassCol = lerp(float3(0.14, 0.30, 0.11), float3(0.28, 0.46, 0.16), saturate(nMacro * 0.7 + nMicro * 0.45));
        float3 pathCol  = lerp(float3(0.42, 0.36, 0.27), float3(0.58, 0.52, 0.42), nMicro);
        float3 cliffCol = lerp(float3(0.24, 0.25, 0.27), float3(0.48, 0.46, 0.43), rockPattern);
        float3 snowCol  = lerp(float3(0.84, 0.90, 0.96), float3(0.98, 0.99, 1.00), nMicro);

        // Wet shoreline darkening near water level
        float shoreWet = 1.0 - smoothstep(gCloudAndWindParams.w - 0.3, gCloudAndWindParams.w + 1.4, wp.y);

        albedo = grassCol * splat.r + pathCol * splat.g + cliffCol * splat.b + snowCol * splat.a;
        albedo = lerp(albedo, float3(0.48, 0.44, 0.34), shoreWet * 0.65);
        roughness = lerp(0.86 * splat.r + 0.78 * splat.g + 0.90 * splat.b + 0.42 * splat.a, 0.28, shoreWet);
        metallic = 0.0;

        // Perturb terrain normal with micro-detail normal map
        float3 mapN = gTextures[NonUniformResourceIndex(normalIdx)].Sample(gAnisoWrap, wp.xz * 0.22).xyz * 2.0 - 1.0;
        mapN.xy *= 0.65 + splat.b * 0.75;
        float3x3 TBN = float3x3(normalize(input.tangent), normalize(input.bitangent), N);
        N = normalize(mul(mapN, TBN));
    }
    // -------------------------------------------------------------------------
    // Special Surface B: Animated Gerstner Water with Capillary Ripples & Foam
    // -------------------------------------------------------------------------
    else if ((gTextureIndices.w & MAT_FLAG_WATER) != 0)
    {
        float t = gCameraPosAndTime.w;
        float2 uv1 = input.worldPos.xz * 0.11 + float2(t * 0.045, t * 0.025);
        float2 uv2 = input.worldPos.xz * 0.19 - float2(t * 0.032, -t * 0.048);
        float3 n1 = gTextures[NonUniformResourceIndex(normalIdx)].Sample(gAnisoWrap, uv1).xyz * 2.0 - 1.0;
        float3 n2 = gTextures[NonUniformResourceIndex(normalIdx)].Sample(gAnisoWrap, uv2).xyz * 2.0 - 1.0;
        float3 rippleN = normalize(float3((n1.xy + n2.xy) * 0.36, 1.0));
        float3x3 TBN = float3x3(normalize(input.tangent), normalize(input.bitangent), N);
        N = normalize(mul(rippleN, TBN));

        float foamNoise = Fbm2D(input.worldPos.xz * 0.35 + float2(t * 0.15, -t * 0.10));
        float crestFoam = smoothstep(0.66, 0.86, foamNoise) * 0.25;
        albedo    = lerp(gBaseColor.rgb, float3(0.88, 0.95, 0.98), crestFoam);
        metallic  = 0.02;
        roughness = lerp(0.055, 0.35, crestFoam);
        clearcoat = 0.95;
        ccRough   = 0.04;
        opacity   = saturate(0.76 + crestFoam * 0.22);
    }
    // -------------------------------------------------------------------------
    // Standard PBR Surface (Bindless Albedo + Normal + Metallic/Roughness + Clearcoat)
    // -------------------------------------------------------------------------
    else
    {
        float4 texAlbedo = gTextures[NonUniformResourceIndex(albedoIdx)].Sample(gAnisoWrap, input.uv);
        albedo = texAlbedo.rgb * gBaseColor.rgb * input.color.rgb;

        float4 texMR = gTextures[NonUniformResourceIndex(mrIdx)].Sample(gAnisoWrap, input.uv);
        metallic  = saturate(gPbrParams.x * texMR.b);
        roughness = clamp(gPbrParams.y * texMR.g, 0.04, 1.0);
        ao        = saturate(gPbrParams.z * texMR.r);

        if (gPbrParams.w > 0.001)
        {
            float3 mapN = gTextures[NonUniformResourceIndex(normalIdx)].Sample(gAnisoWrap, input.uv).xyz * 2.0 - 1.0;
            mapN.xy *= gPbrParams.w;
            float3x3 TBN = float3x3(normalize(input.tangent), normalize(input.bitangent), N);
            N = normalize(mul(mapN, TBN));
        }
    }

    float3 V = normalize(gCameraPosAndTime.xyz - input.worldPos);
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

    // 3. Sky & Cloud IBL Reflections
    float NdotV = max(dot(N, V), 1e-4);
    float3 R = reflect(-V, N);
    float3 F_ibl = FresnelSchlickRoughness(NdotV, F0, roughness);
    float3 kD_ibl = (1.0 - F_ibl) * (1.0 - metallic);

    float hemiT = N.y * 0.5 + 0.5;
    float3 irradiance = lerp(gGroundColorAndFogDens.rgb, lerp(gSkyHorizonAndFogStart.rgb, gSkyZenithAndAmbient.rgb, saturate(N.y)), hemiT);
    float3 diffuseIBL = irradiance * albedo * kD_ibl;

    float3 sharpRefl = EvaluateProceduralSky(R, sunDir, gSkyZenithAndAmbient.rgb, gSkyHorizonAndFogStart.rgb,
                                             gGroundColorAndFogDens.rgb, gSunColorAndShadowBias.rgb, false,
                                             gCameraPosAndTime.w * gCloudAndWindParams.y, gCloudAndWindParams.x * 0.7);
    float3 prefilteredEnv = lerp(sharpRefl, irradiance, roughness * roughness);
    float3 specularIBL = prefilteredEnv * F_ibl * (1.0 - roughness * 0.62);

    if (clearcoat > 0.001)
    {
        float Fc = (0.04 + 0.96 * pow(saturate(1.0 - NdotV), 5.0)) * clearcoat;
        float3 ccRefl = lerp(sharpRefl, irradiance, ccRough * ccRough);
        specularIBL = specularIBL * (1.0 - Fc) + ccRefl * Fc;
    }

    float3 ambientLo = (diffuseIBL + specularIBL) * gSkyZenithAndAmbient.w * ao;

    // Water Fresnel boost for crystal-clear alpine reflections
    if ((gTextureIndices.w & MAT_FLAG_WATER) != 0)
    {
        float waterFresnel = 0.06 + 0.94 * pow(1.0 - NdotV, 4.2);
        ambientLo = lerp(ambientLo, sharpRefl * 1.15, waterFresnel * 0.72);
        opacity = saturate(lerp(0.68, 0.96, waterFresnel));
    }

    // 4. Emissive
    float3 emissive = gEmissiveAndStrength.rgb * gEmissiveAndStrength.w;
    float3 color = directLo + ambientLo + emissive;

    // 5. Exponential Height + Distance Atmospheric Fog
    float fogDensity = gGroundColorAndFogDens.w;
    if (fogDensity > 1e-5)
    {
        float dist = length(input.worldPos - gCameraPosAndTime.xyz);
        float fogDist = max(0.0, dist - gSkyHorizonAndFogStart.w);
        float heightAtten = exp(-max(input.worldPos.y - 1.5, 0.0) * 0.045);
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
