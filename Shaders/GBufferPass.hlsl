// Acheron Engine 8.0 — Deferred PBR G-Buffer Geometry Pass (vs_6_0 / ps_6_0)
// Outputs 4 High-Precision MRTs:
//   SV_Target0 (R16G16B16A16_FLOAT): Albedo.rgb, Metallic
//   SV_Target1 (R16G16B16A16_FLOAT): WorldNormal.xyz, Roughness
//   SV_Target2 (R16G16B16A16_FLOAT): Emissive.rgb, MaterialAO
//   SV_Target3 (R8G8B8A8_UNORM):     Clearcoat, ClearcoatRoughness, Subsurface, SurfaceMask (1.0)

#include "Common.hlsli"

StructuredBuffer<GpuLight>           gLights        : register(t0, space0);
Texture2D<float>                     gShadowMap     : register(t1, space0);
StructuredBuffer<GpuBoneMatrix>      gBoneMatrices  : register(t2, space0);
Texture2D<float2>                    gBrdfLut       : register(t3, space0);
Texture2D<float4>                    gEnvMap        : register(t4, space0);
Texture2D<float>                     gSnowTrailMap  : register(t5, space0);
StructuredBuffer<GpuInstanceData>    gInstances     : register(t6, space0);
Texture2D<float4>                    gWindField     : register(t7, space0);
Texture2D                            gTextures[256] : register(t0, space1);

// Acheron 26.0 — Multi-Mip Streaming Virtual Texture sampling (page table + resident atlas + lock-free feedback)
cbuffer VtCB : register(b3)
{
    float4 gVtParams;      // x: enable, y: virtualResolution (8192), z: maxMip (3), w: atlasPagesPerAxis (16)
    float4 gVtWorldBounds; // xy: minXZ, z: invWidth, w: invDepth
    uint4  gVtFrameMeta;   // x: frameIndex, y: totalVirtualTiles (5440), z: unused, w: unused
};
StructuredBuffer<uint4> gVtPageTable : register(t8); // per virtual tile: physX, physY, mip, valid
Texture2D<float4>       gVtAtlas     : register(t9);
RWByteAddressBuffer     gVtFeedback  : register(u0);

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
    float4 curClip   : TEXCOORD6;
    float4 prevClip  : TEXCOORD7;
    float4 color     : COLOR0;
};

struct GBufferOut
{
    float4 albedoMetal : SV_Target0;
    float4 normalRough : SV_Target1;
    float4 emissiveAo  : SV_Target2;
    float4 surfaceMeta : SV_Target3;
    float2 velocity    : SV_Target4;
};

void EvaluateCobblestoneGB(float2 xz, out float3 col, out float rough, out float2 grad)
{
    float2 p = xz * 0.62;
    float row = floor(p.y);
    float2 st = float2(p.x + frac(row * 0.5), p.y);
    float2 cell = floor(st);
    float2 f = frac(st);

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

    float mossPatch = smoothstep(0.42, 0.72, Fbm2D(xz * 0.45));
    float3 mortarCol = lerp(float3(0.16, 0.14, 0.11), float3(0.14, 0.25, 0.10), mossPatch);

    col   = lerp(mortarCol, stoneBase, stoneMask);
    rough = lerp(0.94, 0.56 + micro * 0.22, stoneMask);

    float gx = (fc.x < 0.16) ? (1.0 - fc.x / 0.16) : ((fc.x > 0.84) ? -(fc.x - 0.84) / 0.16 : 0.0);
    float gy = (fc.y < 0.16) ? (1.0 - fc.y / 0.16) : ((fc.y > 0.84) ? -(fc.y - 0.84) / 0.16 : 0.0);
    grad = float2(gx, gy) * (0.45 + 0.35 * stoneMask);
}

// Acheron 26.0 — Multi-Mip Streaming Virtual Texture terrain albedo/roughness fetch.
float4 SampleVtAlbedo(float3 wp, float2 svPos, out bool resident)
{
    resident = false;
    if (gVtWorldBounds.z <= 1e-6 || gVtWorldBounds.w <= 1e-6)
        return float4(0.0, 0.0, 0.0, 0.85);

    static const uint kMipOff[4] = { 0u, 4096u, 5120u, 5376u };
    static const uint kMipDim[4] = { 64u, 32u, 16u, 8u };

    const float2 worldUv = saturate((wp.xz - gVtWorldBounds.xy) * gVtWorldBounds.zw);
    const float2 dx = ddx(worldUv) * gVtParams.y;
    const float2 dy = ddy(worldUv) * gVtParams.y;
    const float  rho = max(dot(dx, dx), dot(dy, dy));
    const uint   maxMip = min((uint)(gVtParams.z + 0.5), 3u);
    const uint   desiredMip = min((uint)floor(max(0.5 * log2(max(rho, 1.0)), 0.0)), maxMip);

    if ((((uint)svPos.x) & 3u) == (gVtFrameMeta.x & 3u) &&
        (((uint)svPos.y) & 3u) == ((gVtFrameMeta.x >> 2u) & 3u))
    {
        const uint reqDim = kMipDim[desiredMip];
        const uint rx = min((uint)(worldUv.x * (float)reqDim), reqDim - 1u);
        const uint ry = min((uint)(worldUv.y * (float)reqDim), reqDim - 1u);
        const uint reqFlat = kMipOff[desiredMip] + ry * reqDim + rx;
        if (reqFlat < gVtFrameMeta.y)
        {
            uint slot;
            gVtFeedback.InterlockedOr(reqFlat * 4u, 1u, slot);
        }
    }

    const float atlasPages = max(gVtParams.w, 1.0);
    [unroll]
    for (uint m = 0u; m < 4u; ++m)
    {
        if (m < desiredMip) continue;
        const uint dim = kMipDim[m];
        const uint tx  = min((uint)(worldUv.x * (float)dim), dim - 1u);
        const uint ty  = min((uint)(worldUv.y * (float)dim), dim - 1u);
        const uint4 pg = gVtPageTable[kMipOff[m] + ty * dim + tx];
        if (pg.w != 0u)
        {
            resident = true;
            const float2 inTile  = saturate(worldUv * (float)dim - float2((float)tx, (float)ty));
            const float2 innerUv = (4.0 + inTile * 120.0) / 128.0;
            const float2 atlasUV = (float2((float)pg.x, (float)pg.y) + innerUv) / atlasPages;
            const float4 s       = gVtAtlas.SampleLevel(gLinearClamp, atlasUV, 0);
            return float4(s.rgb * s.rgb, s.a);
        }
    }
    return float4(0.0, 0.0, 0.0, 0.85);
}

PSInput VSMain(VSInput input, uint instId : SV_InstanceID)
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

    float4x4 worldMat     = gWorld;
    float4x4 prevWorldMat = gPrevWorld;
    float4x4 normalMat    = gNormalMatrix;
    float4   instTint     = float4(1.0, 1.0, 1.0, 1.0);
    if ((gTextureIndices.w & MAT_FLAG_INSTANCED) != 0u)
    {
        uint idx = (uint)(gSpecialParams.w + 0.5) + instId;
        GpuInstanceData idata = gInstances[idx];
        worldMat     = idata.world;
        prevWorldMat = idata.prevWorld;
        normalMat    = idata.normalMatrix;
        instTint     = idata.colorTint;
    }

    float4 worldPos     = mul(localPos, worldMat);
    float4 prevWorldPos = mul(localPos, prevWorldMat);
    float3 rawN = mul(float4(localN, 0.0), normalMat).xyz;
    float3 N = (dot(rawN, rawN) > 1e-8) ? normalize(rawN) : float3(0.0, 1.0, 0.0);

    // Foliage 3-Tier Hierarchical Wind (Trunk Sway -> Branch Bend -> Leaf Flutter) + Actor Bush Rustle
    if ((gTextureIndices.w & MAT_FLAG_FOLIAGE_WIND) != 0)
    {
        float t  = gCameraPosAndTime.w;
        float tP = t - (1.0 / 60.0);
        float w = input.color.a * gSpecialParams.y * gCloudAndWindParams.z;
        float2 wUv = (worldPos.xz - gSnowTrailBounds.xy) / 160.0 + 0.5;
        float4 wf = (wUv.x > 0.01 && wUv.x < 0.99 && wUv.y > 0.01 && wUv.y < 0.99)
            ? gWindField.SampleLevel(gLinearClamp, wUv, 0)
            : float4(0.86, 0.51, 0.5, 0.0);

        float wfAmp    = 0.35 + 0.65 * saturate(wf.z + wf.w);
        float trunkW   = saturate(input.color.a) * w;
        float branchPh = worldPos.x * 0.45 + worldPos.z * 0.37;
        float leafPh   = dot(worldPos.xyz, float3(2.3, 1.7, 2.9));

        float2 pushXZ  = wf.xy * (wfAmp * 0.90)
                       + float2(sin(t  * 2.1 + branchPh), cos(t  * 1.7 + worldPos.z * 0.48)) * 0.38
                       + float2(sin(t  * 6.4 + leafPh),   cos(t  * 5.9 - leafPh * 0.8)) * 0.14;
        float2 pushXZP = wf.xy * (wfAmp * 0.90)
                       + float2(sin(tP * 2.1 + branchPh), cos(tP * 1.7 + prevWorldPos.z * 0.48)) * 0.38
                       + float2(sin(tP * 6.4 + leafPh),   cos(tP * 5.9 - leafPh * 0.8)) * 0.14;

        // Interactive physical bush/shrub rustling when actor pushes through foliage
        float2 toFol   = worldPos.xz - gPlayerPosAndRadius.xz;
        float  pDist   = length(toFol);
        float  pRad    = max(gPlayerPosAndRadius.w * 1.45, 0.5);
        float  rustle  = saturate(1.0 - pDist / pRad) * w;
        float2 rustleV = (pDist > 1e-4) ? (toFol / pDist) * (rustle * 0.42) : float2(0.0, 0.0);

        worldPos.x     += pushXZ.x * trunkW * 0.24 + rustleV.x;
        worldPos.z     += pushXZ.y * trunkW * 0.24 + rustleV.y;
        worldPos.y     -= (abs(sin(t  * 2.1 + branchPh)) * 0.035 + rustle * 0.10) * trunkW;
        prevWorldPos.x += pushXZP.x * trunkW * 0.24 + rustleV.x;
        prevWorldPos.z += pushXZP.y * trunkW * 0.24 + rustleV.y;
        prevWorldPos.y -= (abs(sin(tP * 2.1 + branchPh)) * 0.035 + rustle * 0.10) * trunkW;
    }

    // Real-time Deformable Snow Trail vertex depression
    if ((gTextureIndices.w & MAT_FLAG_TERRAIN_SPLAT) != 0 && gWeatherParams.w > 0.01)
    {
        float2 trUv = (worldPos.xz - gSnowTrailBounds.xy) / max(gSnowTrailBounds.z * 2.0, 1.0) + 0.5;
        if (trUv.x > 0.01 && trUv.x < 0.99 && trUv.y > 0.01 && trUv.y < 0.99)
        {
            float trailD = gSnowTrailMap.SampleLevel(gLinearClamp, trUv, 0);
            float snowPresent = saturate(input.color.a + gWeatherParams.x);
            worldPos.y     -= trailD * 0.24 * snowPresent * gWeatherParams.w;
            prevWorldPos.y -= trailD * 0.24 * snowPresent * gWeatherParams.w;
        }
    }

    float4 viewPos   = mul(worldPos, gView);
    output.svPos     = mul(worldPos, gViewProj);
    output.worldPos  = worldPos.xyz;
    output.viewDepth = max(viewPos.z, 0.0);
    output.curClip   = mul(worldPos,     gUnjitteredViewProj);
    output.prevClip  = mul(prevWorldPos, gPrevViewProj);

    float3 rawT = mul(float4(localT, 0.0), worldMat).xyz;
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
    output.color     = input.color * instTint;
    return output;
}

float SampleTerrainHeightMicro(float3 wp, float4 splat)
{
    float cliffW = splat.b;
    float grassW = splat.r;
    float snowW  = splat.a;
    float h = 0.0;
    if (cliffW > 0.02)
    {
        float strata = sin(wp.y * 2.9 + ValueNoise2D(wp.xz * 0.28) * 4.2);
        float grit   = ValueNoise2D(wp.xz * 2.7 + float2(wp.y * 0.65, -wp.y * 0.45));
        float fine   = ValueNoise2D(wp.xz * 7.6 + wp.y * 1.4);
        h += cliffW * (strata * 0.24 + grit * 0.42 + fine * 0.22);
    }
    if (grassW > 0.02)
    {
        h += grassW * (ValueNoise2D(wp.xz * 3.4) * 0.22 + ValueNoise2D(wp.xz * 8.5) * 0.10);
    }
    if (snowW > 0.02)
    {
        float sastrugi = sin(wp.x * 1.45 + wp.z * 0.92 + ValueNoise2D(wp.xz * 0.65) * 2.5);
        h += snowW * (sastrugi * 0.14 + ValueNoise2D(wp.xz * 5.2) * 0.08);
    }
    return h;
}

float3 EvaluateTerrainMicroNormalGrad(float3 wp, float4 splat, float viewDist)
{
    float fade = (saturate(1.0 - viewDist / 165.0) * 0.62 + 0.22);
    const float eps = 0.09;
    float hx = SampleTerrainHeightMicro(wp + float3(eps, 0.0, 0.0), splat)
             - SampleTerrainHeightMicro(wp - float3(eps, 0.0, 0.0), splat);
    float hy = SampleTerrainHeightMicro(wp + float3(0.0, eps, 0.0), splat)
             - SampleTerrainHeightMicro(wp - float3(0.0, eps, 0.0), splat);
    float hz = SampleTerrainHeightMicro(wp + float3(0.0, 0.0, eps), splat)
             - SampleTerrainHeightMicro(wp - float3(0.0, 0.0, eps), splat);
    return float3(hx, hy * 0.65, hz) * (1.85 * fade);
}

float2 EvaluateRainRippleNormal(float2 wpXZ, float t)
{
    float2 total = float2(0.0, 0.0);
    [unroll]
    for (int i = 0; i < 2; ++i)
    {
        float2 p   = wpXZ * (1.35 + float(i) * 0.85) + float2(float(i) * 11.7, float(i) * 5.3);
        float2 fl  = floor(p);
        float2 fr  = frac(p) - 0.5;
        float  rnd = ValueNoise2D(fl * 0.73 + 3.1);
        float  ph  = frac(t * (1.25 + rnd * 0.4) + rnd * 6.28);
        float2 off = float2(ValueNoise2D(fl + 1.3), ValueNoise2D(fl + 7.9)) - 0.5;
        float2 d   = fr - off * 0.45;
        float  len = length(d);
        float  ring = sin((len - ph * 0.65) * 32.0) * exp(-len * 6.0) * (1.0 - ph);
        total += (len > 1e-4 ? (d / len) : float2(0.0, 0.0)) * ring;
    }
    return total * 0.42;
}

GBufferOut PSMain(PSInput input, bool isFrontFace : SV_IsFrontFace)
{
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

    if ((gTextureIndices.w & MAT_FLAG_TERRAIN_SPLAT) != 0)
    {
        float3 wp = input.worldPos;
        float slope = 1.0 - saturate(N.y);

        float4 splat = max(input.color, 0.0001);
        splat.b += smoothstep(0.20, 0.46, slope) * 2.5;
        splat.a += smoothstep(9.2, 14.2, wp.y) * saturate(1.0 - slope * 1.45) * 1.65;
        splat.a += gWeatherParams.x * saturate(1.0 - slope * 1.35) * 2.4;
        splat /= max(splat.r + splat.g + splat.b + splat.a, 1e-4);

        float nMicro = Fbm2D(wp.xz * 0.52);
        float nBlade = ValueNoise2D(wp.xz * 3.8);
        float nMacro = Fbm2D(wp.xz * 0.062);

        float strata = 0.5 + 0.5 * sin(wp.y * 2.4 + Fbm2D(wp.xz * 0.25) * 4.5);
        float triX   = Fbm2D(float2(wp.z * 0.34, wp.y * 0.52));
        float triZ   = Fbm2D(float2(wp.x * 0.34, wp.y * 0.52));
        float3 triW  = abs(N);
        triW = triW / max(triW.x + triW.y + triW.z, 1e-4);
        float rockPattern = (triX * triW.x + nMicro * triW.y + triZ * triW.z) * 0.72 + strata * 0.28;

        float3 grassDeep = float3(0.11, 0.26, 0.08);
        float3 grassLush = float3(0.26, 0.44, 0.14);
        float3 grassWarm = float3(0.32, 0.40, 0.14);
        float3 grassCol  = lerp(grassDeep, grassLush, saturate(nMacro * 0.65 + nMicro * 0.45));
        grassCol = lerp(grassCol, grassWarm, smoothstep(0.62, 0.88, nMacro) * 0.45) * (0.85 + nBlade * 0.26);

        float3 cobbleCol;
        float  cobbleRough;
        float2 cobbleGrad;
        EvaluateCobblestoneGB(wp.xz, cobbleCol, cobbleRough, cobbleGrad);

        float3 cliffCol = lerp(float3(0.19, 0.20, 0.23), float3(0.50, 0.47, 0.42), rockPattern);
        float  mossCrevice = smoothstep(0.32, 0.72, N.y) * smoothstep(0.42, 0.74, nMacro) * splat.b;
        cliffCol = lerp(cliffCol, float3(0.15, 0.29, 0.09), mossCrevice * 0.55);
        ao *= lerp(1.0, 0.72 + 0.28 * strata, splat.b);
        if ((gTextureIndices.w & MAT_FLAG_SHADING_TOON) != 0u)
        {
            // Painterly stylized landscape palette (vibrant emerald/lime grass + warm layered ochre sandstone cliffs)
            float3 stGrassDark = float3(0.14, 0.36, 0.08);
            float3 stGrassSun  = float3(0.32, 0.62, 0.14);
            float3 stGrassGold = float3(0.46, 0.66, 0.16);
            grassCol = lerp(stGrassDark, stGrassSun, saturate(nMacro * 0.60 + nMicro * 0.45));
            grassCol = lerp(grassCol, stGrassGold, smoothstep(0.58, 0.85, nMacro) * 0.48) * (0.90 + nBlade * 0.18);
            cliffCol = lerp(float3(0.36, 0.25, 0.14), float3(0.76, 0.62, 0.38), rockPattern);
        }
        float  sparkle  = pow(ValueNoise2D(wp.xz * 22.0 + V.xz * 2.8), 14.0) * 0.78;
        float3 snowCol  = lerp(float3(0.78, 0.87, 0.96), float3(0.99, 0.99, 1.00), nMicro) + sparkle;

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
                    snowCol = lerp(snowCol, float3(0.46, 0.62, 0.82), saturate(dC * 0.72));
                    ao *= lerp(1.0, 0.68, saturate(dC));
                }
            }
        }

        float shoreWet = 1.0 - smoothstep(gCloudAndWindParams.w - 0.35, gCloudAndWindParams.w + 1.45, wp.y);
        float wetness  = saturate(gWeatherParams.y);
        float flatMask = smoothstep(0.14, 0.015, slope);
        float pudNoise = Fbm2D(wp.xz * 0.22 + float2(1.7, -2.3)) * 0.65 + ValueNoise2D(wp.xz * 0.85) * 0.35;
        float pudMask  = saturate((pudNoise - lerp(0.86, 0.44, wetness)) * 6.5) * flatMask * smoothstep(0.05, 0.25, wetness) * (1.0 - splat.a * 0.85);

        albedo     = grassCol * splat.r + cobbleCol * splat.g + cliffCol * splat.b + snowCol * splat.a;
        albedo     = lerp(albedo, float3(0.38, 0.35, 0.28), shoreWet * 0.72);
        roughness  = lerp(0.88 * splat.r + cobbleRough * splat.g + 0.90 * splat.b + 0.34 * splat.a, 0.16, shoreWet);
        if (gVtParams.x > 0.5)
        {
            bool vtRes = false;
            const float4 vtSample = SampleVtAlbedo(wp, input.svPos.xy, vtRes);
            if (vtRes)
            {
                albedo    = vtSample.rgb + sparkle * splat.a;
                roughness = vtSample.a;
            }
        }
        albedo    *= lerp(1.0, 0.56, saturate(wetness * 0.55 + pudMask * 0.65));
        roughness  = lerp(roughness, 0.035, pudMask);
        clearcoat  = max(clearcoat, pudMask * 0.88);
        metallic   = 0.0;
        subsurface = max(subsurface, splat.a * 0.35);

        // Whiteout Triplanar Normal Mapping across XY, XZ, ZY projections (zero cliff stretching)
        float3 triPowW = pow(max(abs(N), 0.01), 4.0);
        triPowW /= max(triPowW.x + triPowW.y + triPowW.z, 1e-4);
        float3 nX = gTextures[NonUniformResourceIndex(normalIdx)].Sample(gAnisoWrap, wp.zy * 0.26).xyz * 2.0 - 1.0;
        float3 nY = gTextures[NonUniformResourceIndex(normalIdx)].Sample(gAnisoWrap, wp.xz * 0.26).xyz * 2.0 - 1.0;
        float3 nZ = gTextures[NonUniformResourceIndex(normalIdx)].Sample(gAnisoWrap, wp.xy * 0.26).xyz * 2.0 - 1.0;
        float3 mapN = nX * triPowW.x + nY * triPowW.y + nZ * triPowW.z;
        mapN.xy = mapN.xy * (0.68 + splat.b * 0.82) + cobbleGrad * splat.g * 0.75 + trailGrad;
        float3x3 TBN = float3x3(normalize(input.tangent), normalize(input.bitangent), N);
        N = normalize(mul(mapN, TBN) - EvaluateTerrainMicroNormalGrad(wp, splat, input.viewDepth));
        if (pudMask > 0.02)
        {
            float2 rip = EvaluateRainRippleNormal(wp.xz, gCameraPosAndTime.w);
            float3 pudN = normalize(float3(rip.x * 0.55, 1.0, rip.y * 0.55));
            N = normalize(lerp(N, pudN, pudMask * 0.92));
        }
    }
    else
    {
        float2 uv = input.uv;
        float3x3 TBN = float3x3(normalize(input.tangent), normalize(input.bitangent), N);

        // 8-Step Linear-Interpolated Relief POM + Per-Material heightScale + Micro-Cavity AO
        float effectivePom = (gHeroBrdfParams.w > 0.001) ? gHeroBrdfParams.w : (gWeatherParams.z * 0.028);
        float pomHeight = 1.0;
        if (effectivePom > 0.001 && gPbrParams.w > 0.20 && input.viewDepth < 28.0 && (gTextureIndices.w & MAT_FLAG_SKINNED) == 0)
        {
            float3 viewTS = normalize(float3(dot(V, TBN[0]), dot(V, TBN[1]), max(dot(V, N), 0.22)));
            float pomFade = saturate(1.0 - input.viewDepth / 28.0) * effectivePom;
            float2 deltaUv = (viewTS.xy / max(viewTS.z, 0.28)) * pomFade;
            const int kPomSteps = 8;
            float layerDepth = 1.0 / float(kPomSteps);
            float curLayer  = 0.0;
            float prevLayer = 0.0;
            float2 curUv  = uv;
            float2 prevUv = uv;
            float curH  = dot(gTextures[NonUniformResourceIndex(albedoIdx)].SampleLevel(gAnisoWrap, curUv, 0).rgb, float3(0.33, 0.5, 0.17));
            float prevH = curH;
            [unroll]
            for (int ps = 0; ps < kPomSteps; ++ps)
            {
                if (curLayer >= (1.0 - curH)) break;
                prevUv    = curUv;
                prevH     = curH;
                prevLayer = curLayer;
                curUv    -= deltaUv * layerDepth;
                curLayer += layerDepth;
                curH = dot(gTextures[NonUniformResourceIndex(albedoIdx)].SampleLevel(gAnisoWrap, curUv, 0).rgb, float3(0.33, 0.5, 0.17));
            }
            float afterDepth  = (1.0 - curH)  - curLayer;
            float beforeDepth = (1.0 - prevH) - prevLayer;
            float w = saturate(afterDepth / min(afterDepth - beforeDepth, -1e-4));
            uv        = lerp(curUv, prevUv, w);
            pomHeight = lerp(curH, prevH, w);
        }

        float4 texAlbedo = gTextures[NonUniformResourceIndex(albedoIdx)].Sample(gAnisoWrap, uv);
        albedo = texAlbedo.rgb * gBaseColor.rgb * input.color.rgb;

        // Painterly leaf-cluster & dappled blossom petal detail for ShadingModel::Foliage
        if ((gTextureIndices.w & MAT_FLAG_SHADING_FOLIAGE) != 0u)
        {
            float3 wp = input.worldPos;
            float cluster = ValueNoise3D(wp * 3.8);
            float sprig   = ValueNoise3D(wp * 9.5 + float3(2.3, 5.1, 1.7));
            float petal   = ValueNoise3D(wp * 19.0);
            float dapple  = lerp(0.68, 1.24, saturate(cluster * 0.55 + sprig * 0.45));
            float sparkle = smoothstep(0.66, 0.92, petal) * 0.22;
            albedo = albedo * dapple + float3(sparkle, sparkle * 0.94, sparkle * 0.96) * saturate(N.y * 0.6 + 0.5);
            // Subtle painterly foliage clump normal variation
            float3 leafGrad = float3(sprig - 0.5, (cluster - 0.5) * 0.5, petal - 0.5) * 0.32;
            N = normalize(N + leafGrad);
        }

        float4 texMR = gTextures[NonUniformResourceIndex(mrIdx)].Sample(gAnisoWrap, uv);
        metallic  = saturate(gPbrParams.x * texMR.b);
        roughness = clamp(gPbrParams.y * texMR.g, 0.04, 1.0);
        ao        = saturate(gPbrParams.z * texMR.r);
        ao       *= lerp(0.78, 1.0, saturate(pomHeight * 1.15));

        if (gPbrParams.w > 0.001)
        {
            float3 mapN = gTextures[NonUniformResourceIndex(normalIdx)].Sample(gAnisoWrap, uv).xyz * 2.0 - 1.0;
            mapN.xy *= gPbrParams.w;
            N = normalize(mul(mapN, TBN));
        }

        // Dynamic Global Snow Accumulation on upward-facing surfaces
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
            subsurface = max(subsurface, snowMask * 0.30);
        }
    }

    // Dynamic Rain / Glacial Wetness (puddle glossy clearcoat + animated raindrop ripples!)
    if (gWeatherParams.y > 0.01)
    {
        float wetPuddle = smoothstep(0.35, 0.75, Fbm2D(input.worldPos.xz * 0.42)) * saturate(N.y * 1.4 - 0.15);
        float wet = saturate(gWeatherParams.y * (0.45 + 0.75 * wetPuddle));
        albedo *= lerp(1.0, 0.60, wet);
        roughness = lerp(roughness, 0.09, wet);
        clearcoat = max(clearcoat, wet * 0.85);
        ccRough   = min(ccRough, 0.06);

        if (wetPuddle > 0.15 && gWeatherParams.y > 0.25)
        {
            float t = gCameraPosAndTime.w;
            float2 rc = floor(input.worldPos.xz * 2.6);
            float2 rf = frac(input.worldPos.xz * 2.6) - 0.5;
            float rt = frac(t * 1.35 + Hash21(rc));
            float ring = sin((length(rf) - rt * 0.45) * 42.0) * exp(-abs(length(rf) - rt * 0.45) * 14.0) * (1.0 - rt);
            N = normalize(N + float3(rf.x, 0.0, rf.y) * ring * wet * 0.55);
        }
    }

    float3 emissive = gEmissiveAndStrength.rgb * gEmissiveAndStrength.w;
    if (gUvAndSelection.z > 0.5)
    {
        float rim = pow(1.0 - saturate(dot(N, V)), 3.0);
        emissive += float3(1.0, 0.62, 0.12) * rim * 1.25;
    }

    // Geometric Specular Anti-Aliasing (Kaplanyan-Hill normal-variance roughness filtering)
    if (gSnowTrailBounds.w > 0.001)
    {
        float3 dndu = ddx(N);
        float3 dndv = ddy(N);
        float  variance = dot(dndu, dndu) + dot(dndv, dndv);
        float  kernelRoughSq = min(2.0 * variance * gSnowTrailBounds.w, 0.18);
        roughness = sqrt(clamp(roughness * roughness + kernelRoughSq, 0.0016, 1.0));
    }

    GBufferOut o;
    o.albedoMetal = float4(max(albedo, 0.0), metallic);
    o.normalRough = float4(N, roughness);
    o.emissiveAo  = float4(max(emissive, 0.0), ao);

    if ((gTextureIndices.w & MAT_FLAG_SHADING_UNLIT) != 0u)
    {
        o.surfaceMeta = float4(0.0, 0.0, 0.0, 4.0 / 15.0);
    }
    else if ((gTextureIndices.w & MAT_FLAG_SHADING_FOLIAGE) != 0u)
    {
        o.surfaceMeta = float4(saturate(gStyleParams0.w * 0.5), saturate(gStyleParams0.z * 0.5), 0.0, 3.0 / 15.0);
    }
    else if ((gTextureIndices.w & MAT_FLAG_SHADING_TOON) != 0u)
    {
        o.surfaceMeta = float4(saturate(gStyleParams0.x / 8.0), saturate(gStyleParams0.y), saturate(gStyleParams0.z * 0.5), 2.0 / 15.0);
    }
    else if ((gTextureIndices.w & MAT_FLAG_SHADING_EYE) != 0u)
    {
        o.surfaceMeta = float4(saturate(gSpecialParams.x), saturate(gClearcoatAndUvOffset.y), saturate(gPbrParams.y), 6.0 / 15.0);
    }
    else if (gHeroBrdfParams.x > 0.01 || abs(gHeroBrdfParams.y) > 0.01 || gHeroBrdfParams.z > 0.01)
    {
        o.surfaceMeta = float4(saturate(gHeroBrdfParams.x), saturate(gHeroBrdfParams.y * 0.5 + 0.5), saturate(gHeroBrdfParams.z), 5.0 / 15.0);
    }
    else
    {
        o.surfaceMeta = float4(clearcoat, ccRough, subsurface, 1.0 / 15.0);
    }

    float2 curNdc  = input.curClip.xy  / max(abs(input.curClip.w),  1e-5);
    float2 prevNdc = input.prevClip.xy / max(abs(input.prevClip.w), 1e-5);
    float2 curUv   = float2(curNdc.x  * 0.5 + 0.5, 0.5 - curNdc.y  * 0.5);
    float2 prevUv  = float2(prevNdc.x * 0.5 + 0.5, 0.5 - prevNdc.y * 0.5);
    o.velocity = curUv - prevUv;
    return o;
}
