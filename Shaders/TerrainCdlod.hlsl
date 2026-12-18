// Acheron Engine 25.0 — Large-World GPU CDLOD Geomorphing Terrain Renderer (vs_6_0 / ps_6_0)
// Evaluates continuous crack-free CDLOD vertex geomorphing over the GPU-culled patch stream,
// analytical heightfield normals, snow-trail depression, and full 5-MRT PBR terrain splat G-Buffer.

#include "Common.hlsli"

struct TerrainPatchInstance
{
    float2 minXZ;
    float2 sizeXZ;
    float  lodLevel;
    float  morphStart;
    float  morphEnd;
    float  pad;
};

cbuffer TerrainRenderCB : register(b2)
{
    float4 gTerrainBounds;       // xy: minXZ, z: invWidth, w: invDepth
    float4 gTerrainTexelWorld;   // x: 1/512, y: worldWidth/512, z: worldDepth/512, w: reserved
    float4 gTerrainPbrParams;    // x: metallic, y: roughness, z: ao, w: normalStrength
    float4 gTerrainStyleParams0; // x: toonSteps, y: toonSmoothness, z: rimStrength, w: foliageTranslucency
    uint4  gTerrainMeta;         // x: normalTexIdx, y: matFlags, z: reserved, w: isSelected
};

cbuffer TerrainCascadeCB : register(b3)
{
    row_major float4x4 gCustomShadowVP;
    uint  gCascadeIdx;
    uint  gUseCustomVP;
    uint2 gCascadePad;
};

cbuffer VtCB : register(b4)
{
    float4 gVtParams;      // x: enable, y: virtualResolution (8192), z: maxMip (3), w: atlasPagesPerAxis (16)
    float4 gVtWorldBounds; // xy: minXZ, z: invWidth, w: invDepth
    uint4  gVtFrameMeta;   // x: frameIndex, y: totalVirtualTiles (5440), z: unused, w: unused
};

StructuredBuffer<TerrainPatchInstance> gPatches          : register(t0, space0);
Texture2D<float>                       gTerrainHeightMap : register(t1, space0);
Texture2D<float4>                      gTerrainSplatMap  : register(t2, space0);
Texture2D<float>                       gSnowTrailMap     : register(t3, space0);
StructuredBuffer<uint4>                gVtPageTable      : register(t4, space0);
Texture2D<float4>                      gVtAtlas          : register(t5, space0);
RWByteAddressBuffer                    gVtFeedback       : register(u0, space0);
Texture2D                              gTextures[256]    : register(t0, space1);

SamplerState                           gAnisoWrap        : register(s0);
SamplerState                           gLinearClamp      : register(s1);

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

void EvalTerrainVertex(uint vid, uint instId, out float3 outWorldPos, out float3 outNormal, out float4 outSplat)
{
    const TerrainPatchInstance patch = gPatches[instId];
    const uint gx = vid % 17u;
    const uint gz = vid / 17u;
    const float2 gridCoord = float2((float)gx, (float)gz);

    const float2 baseXZ = patch.minXZ + (gridCoord / 16.0) * patch.sizeXZ;
    const float2 baseUv = saturate((baseXZ - gTerrainBounds.xy) * gTerrainBounds.zw);
    const float  baseH  = gTerrainHeightMap.SampleLevel(gLinearClamp, baseUv, 0);
    const float3 baseP  = float3(baseXZ.x, baseH, baseXZ.y);

    const float camDist = length(baseP - gCameraPosAndTime.xyz);
    const float morphK  = saturate((camDist - patch.morphStart) / max(patch.morphEnd - patch.morphStart, 1e-4));

    // Geomorph odd grid coordinates smoothly onto parent even lattice (even corners/edges stay locked -> zero cracks)
    const float2 morphedGrid = gridCoord - (frac(gridCoord * 0.5) * 2.0) * morphK;
    const float2 worldXZ     = patch.minXZ + (morphedGrid / 16.0) * patch.sizeXZ;
    const float2 hmUv        = saturate((worldXZ - gTerrainBounds.xy) * gTerrainBounds.zw);

    float  h     = gTerrainHeightMap.SampleLevel(gLinearClamp, hmUv, 0);
    outSplat     = gTerrainSplatMap.SampleLevel(gLinearClamp, hmUv, 0);

    const float epsUv  = max(gTerrainTexelWorld.x, 1.0 / 512.0);
    const float stepX  = max(gTerrainTexelWorld.y, 0.25);
    const float stepZ  = max(gTerrainTexelWorld.z, 0.25);
    const float hL     = gTerrainHeightMap.SampleLevel(gLinearClamp, saturate(hmUv - float2(epsUv, 0.0)), 0);
    const float hR     = gTerrainHeightMap.SampleLevel(gLinearClamp, saturate(hmUv + float2(epsUv, 0.0)), 0);
    const float hD     = gTerrainHeightMap.SampleLevel(gLinearClamp, saturate(hmUv - float2(0.0, epsUv)), 0);
    const float hU     = gTerrainHeightMap.SampleLevel(gLinearClamp, saturate(hmUv + float2(0.0, epsUv)), 0);
    outNormal          = normalize(float3((hL - hR) / (2.0 * stepX), 1.0, (hD - hU) / (2.0 * stepZ)));

    // Real-time Deformable Snow Trail vertex depression
    if (gWeatherParams.w > 0.01)
    {
        float2 trUv = (worldXZ - gSnowTrailBounds.xy) / max(gSnowTrailBounds.z * 2.0, 1.0) + 0.5;
        if (trUv.x > 0.01 && trUv.x < 0.99 && trUv.y > 0.01 && trUv.y < 0.99)
        {
            float trailD      = gSnowTrailMap.SampleLevel(gLinearClamp, trUv, 0);
            float snowPresent = saturate(outSplat.a + gWeatherParams.x);
            h -= trailD * 0.24 * snowPresent * gWeatherParams.w;
        }
    }

    outWorldPos = float3(worldXZ.x, h, worldXZ.y);
}

PSInput VSMain(uint vid : SV_VertexID, uint instId : SV_InstanceID)
{
    PSInput output;
    float3 worldPos;
    float3 N;
    float4 splat;
    EvalTerrainVertex(vid, instId, worldPos, N, splat);

    float4 wp4     = float4(worldPos, 1.0);
    float4 viewPos = mul(wp4, gView);
    output.svPos     = mul(wp4, gViewProj);
    output.worldPos  = worldPos;
    output.viewDepth = max(viewPos.z, 0.0);
    output.curClip   = mul(wp4, gUnjitteredViewProj);
    output.prevClip  = mul(wp4, gPrevViewProj);

    float3 T = float3(1.0, 0.0, 0.0) - N.x * N;
    if (dot(T, T) > 1e-8)
    {
        T = normalize(T);
    }
    else
    {
        T = normalize(cross(float3(0.0, 0.0, 1.0), N));
    }
    float3 B = cross(N, T);

    output.normal    = N;
    output.tangent   = T;
    output.bitangent = B;
    output.uv        = saturate((worldPos.xz - gTerrainBounds.xy) * gTerrainBounds.zw);
    output.color     = splat;
    return output;
}

float4 VSMain_Shadow(uint vid : SV_VertexID, uint instId : SV_InstanceID) : SV_Position
{
    float3 worldPos;
    float3 N;
    float4 splat;
    EvalTerrainVertex(vid, instId, worldPos, N, splat);
    const row_major float4x4 shadowVP = (gUseCustomVP != 0u) ? gCustomShadowVP : gCascadeViewProj[min(gCascadeIdx, 3u)];
    return mul(float4(worldPos, 1.0), shadowVP);
}

bool SampleStreamingVtTerrain(float2 worldUv, float2 svPos, out float3 outAlbedo, out float outRoughness)
{
    outAlbedo = float3(0.0, 0.0, 0.0);
    outRoughness = 0.85;

    static const uint kMipOff[4] = { 0u, 4096u, 5120u, 5376u };
    static const uint kMipDim[4] = { 64u, 32u, 16u, 8u };

    const float2 uvClamped = saturate(worldUv);
    const float2 dx = ddx(uvClamped) * gVtParams.y;
    const float2 dy = ddy(uvClamped) * gVtParams.y;
    const float  rho = max(dot(dx, dx), dot(dy, dy));
    const uint   maxMip = min((uint)(gVtParams.z + 0.5), 3u);
    const uint   desiredMip = min((uint)floor(max(0.5 * log2(max(rho, 1.0)), 0.0)), maxMip);

    if ((((uint)svPos.x) & 3u) == (gVtFrameMeta.x & 3u) &&
        (((uint)svPos.y) & 3u) == ((gVtFrameMeta.x >> 2u) & 3u))
    {
        const uint reqDim = kMipDim[desiredMip];
        const uint rx = min((uint)(uvClamped.x * (float)reqDim), reqDim - 1u);
        const uint ry = min((uint)(uvClamped.y * (float)reqDim), reqDim - 1u);
        const uint reqFlat = kMipOff[desiredMip] + ry * reqDim + rx;
        if (reqFlat < gVtFrameMeta.y)
        {
            uint prev;
            gVtFeedback.InterlockedOr(reqFlat * 4u, 1u, prev);
        }
    }

    const float atlasPages = max(gVtParams.w, 1.0);
    [unroll]
    for (uint m = 0u; m < 4u; ++m)
    {
        if (m < desiredMip) continue;
        const uint dim = kMipDim[m];
        const uint tx  = min((uint)(uvClamped.x * (float)dim), dim - 1u);
        const uint ty  = min((uint)(uvClamped.y * (float)dim), dim - 1u);
        const uint4 pg = gVtPageTable[kMipOff[m] + ty * dim + tx];
        if (pg.w != 0u)
        {
            const float2 inTile  = saturate(uvClamped * (float)dim - float2((float)tx, (float)ty));
            const float2 innerUv = (4.0 + inTile * 120.0) / 128.0;
            const float2 atlasUv = (float2((float)pg.x, (float)pg.y) + innerUv) / atlasPages;
            const float4 s       = gVtAtlas.SampleLevel(gLinearClamp, atlasUv, 0);
            outAlbedo    = s.rgb * s.rgb;
            outRoughness = s.a;
            return true;
        }
    }
    return false;
}

void EvaluateCobblestoneCd(float2 xz, out float3 col, out float rough, out float2 grad)
{
    float2 p    = xz * 0.62;
    float  row  = floor(p.y);
    float2 st   = float2(p.x + frac(row * 0.5), p.y);
    float2 cell = floor(st);
    float2 f    = frac(st);

    float  warp = (ValueNoise2D(xz * 1.45) - 0.5) * 0.085;
    float2 fc   = saturate(f + warp);

    float edgeX = min(fc.x, 1.0 - fc.x);
    float edgeY = min(fc.y, 1.0 - fc.y);
    float joint = min(edgeX, edgeY);

    float stoneMask = smoothstep(0.045, 0.115, joint);
    float bevel     = smoothstep(0.045, 0.175, joint);
    float stoneRand = Hash21(cell + float2(13.7, 29.1));
    float micro     = Fbm2D(xz * 2.4);

    float3 stoneBase = lerp(float3(0.36, 0.34, 0.31), float3(0.55, 0.51, 0.44), stoneRand);
    stoneBase *= (0.84 + micro * 0.32) * (0.86 + bevel * 0.14);

    float  mossPatch = smoothstep(0.42, 0.72, Fbm2D(xz * 0.45));
    float3 mortarCol = lerp(float3(0.16, 0.14, 0.11), float3(0.14, 0.25, 0.10), mossPatch);

    col   = lerp(mortarCol, stoneBase, stoneMask);
    rough = lerp(0.94, 0.56 + micro * 0.22, stoneMask);

    float gx = (fc.x < 0.16) ? (1.0 - fc.x / 0.16) : ((fc.x > 0.84) ? -(fc.x - 0.84) / 0.16 : 0.0);
    float gy = (fc.y < 0.16) ? (1.0 - fc.y / 0.16) : ((fc.y > 0.84) ? -(fc.y - 0.84) / 0.16 : 0.0);
    grad = float2(gx, gy) * (0.45 + 0.35 * stoneMask);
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

GBufferOut PSMain_GBuffer(PSInput input, bool isFrontFace : SV_IsFrontFace)
{
    uint normalIdx = min(gTerrainMeta.x, 255u);
    uint matFlags  = gTerrainMeta.y;

    float3 N = normalize(input.normal);
    if (!isFrontFace) N = -N;
    float3 V = normalize(gCameraPosAndTime.xyz - input.worldPos);

    float3 wp    = input.worldPos;
    float  slope = 1.0 - saturate(N.y);
    float  ao    = saturate(gTerrainPbrParams.z);
    float  clearcoat  = 0.0;
    float  ccRough    = 0.06;
    float  subsurface = 0.0;

    float4 splat = max(input.color, 0.0001);
    splat.b += smoothstep(0.20, 0.46, slope) * 2.5;
    splat.a += smoothstep(9.2, 14.2, wp.y) * saturate(1.0 - slope * 1.45) * 1.65;
    splat.a += gWeatherParams.x * saturate(1.0 - slope * 1.35) * 2.4;
    splat /= max(splat.r + splat.g + splat.b + splat.a, 1e-4);

    float nMicro = Fbm2D(wp.xz * 0.52);
    float strata = 0.5 + 0.5 * sin(wp.y * 2.4 + Fbm2D(wp.xz * 0.25) * 4.5);

    float3 albedo    = float3(0.0, 0.0, 0.0);
    float  roughness = 0.85;
    float2 cobbleGrad = float2(0.0, 0.0);

    bool vtResident = false;
    if (gVtParams.x > 0.5)
    {
        vtResident = SampleStreamingVtTerrain(input.uv, input.svPos.xy, albedo, roughness);
    }

    if (vtResident)
    {
        // Close-up cobblestone mortar normal relief when on cobble band
        if (splat.g > 0.05 && input.viewDepth < 35.0)
        {
            float3 unusedCol;
            float  unusedRough;
            EvaluateCobblestoneCd(wp.xz, unusedCol, unusedRough, cobbleGrad);
        }
        // Live view-dependent snow sparkle + cliff strata AO modulation
        float sparkle = pow(ValueNoise2D(wp.xz * 22.0 + V.xz * 2.8), 14.0) * 0.78 * splat.a;
        albedo += sparkle;
        ao *= lerp(1.0, 0.72 + 0.28 * strata, splat.b);
    }
    else
    {
        float nBlade = ValueNoise2D(wp.xz * 3.8);
        float nMacro = Fbm2D(wp.xz * 0.062);

        float  triX   = Fbm2D(float2(wp.z * 0.34, wp.y * 0.52));
        float  triZ   = Fbm2D(float2(wp.x * 0.34, wp.y * 0.52));
        float3 triW   = abs(N);
        triW = triW / max(triW.x + triW.y + triW.z, 1e-4);
        float rockPattern = (triX * triW.x + nMicro * triW.y + triZ * triW.z) * 0.72 + strata * 0.28;

        float3 grassDeep = float3(0.11, 0.26, 0.08);
        float3 grassLush = float3(0.26, 0.44, 0.14);
        float3 grassWarm = float3(0.32, 0.40, 0.14);
        float3 grassCol  = lerp(grassDeep, grassLush, saturate(nMacro * 0.65 + nMicro * 0.45));
        grassCol = lerp(grassCol, grassWarm, smoothstep(0.62, 0.88, nMacro) * 0.45) * (0.85 + nBlade * 0.26);

        float3 cobbleCol;
        float  cobbleRough;
        EvaluateCobblestoneCd(wp.xz, cobbleCol, cobbleRough, cobbleGrad);

        float3 cliffCol    = lerp(float3(0.19, 0.20, 0.23), float3(0.50, 0.47, 0.42), rockPattern);
        float  mossCrevice = smoothstep(0.32, 0.72, N.y) * smoothstep(0.42, 0.74, nMacro) * splat.b;
        cliffCol = lerp(cliffCol, float3(0.15, 0.29, 0.09), mossCrevice * 0.55);
        ao *= lerp(1.0, 0.72 + 0.28 * strata, splat.b);
        if ((matFlags & MAT_FLAG_SHADING_TOON) != 0u)
        {
            float3 stGrassDark = float3(0.14, 0.36, 0.08);
            float3 stGrassSun  = float3(0.32, 0.62, 0.14);
            float3 stGrassGold = float3(0.46, 0.66, 0.16);
            grassCol = lerp(stGrassDark, stGrassSun, saturate(nMacro * 0.60 + nMicro * 0.45));
            grassCol = lerp(grassCol, stGrassGold, smoothstep(0.58, 0.85, nMacro) * 0.48) * (0.90 + nBlade * 0.18);
            cliffCol = lerp(float3(0.36, 0.25, 0.14), float3(0.76, 0.62, 0.38), rockPattern);
        }

        float  sparkle  = pow(ValueNoise2D(wp.xz * 22.0 + V.xz * 2.8), 14.0) * 0.78;
        float3 snowCol  = lerp(float3(0.78, 0.87, 0.96), float3(0.99, 0.99, 1.00), nMicro) + sparkle;
        float  shoreWet = 1.0 - smoothstep(gCloudAndWindParams.w - 0.35, gCloudAndWindParams.w + 1.45, wp.y);

        albedo    = grassCol * splat.r + cobbleCol * splat.g + cliffCol * splat.b + snowCol * splat.a;
        albedo    = lerp(albedo, float3(0.38, 0.35, 0.28), shoreWet * 0.72);
        roughness = lerp(0.88 * splat.r + cobbleRough * splat.g + 0.90 * splat.b + 0.34 * splat.a, 0.16, shoreWet);
    }

    float2 trailGrad = float2(0.0, 0.0);
    if (gWeatherParams.w > 0.01 && splat.a > 0.08)
    {
        float2 trUv = (wp.xz - gSnowTrailBounds.xy) / max(gSnowTrailBounds.z * 2.0, 1.0) + 0.5;
        if (trUv.x > 0.01 && trUv.x < 0.99 && trUv.y > 0.01 && trUv.y < 0.99)
        {
            float dC = gSnowTrailMap.SampleLevel(gLinearClamp, trUv, 0);
            if (dC > 0.005)
            {
                float e  = 1.0 / 512.0;
                float dR = gSnowTrailMap.SampleLevel(gLinearClamp, trUv + float2(e, 0.0), 0);
                float dU = gSnowTrailMap.SampleLevel(gLinearClamp, trUv + float2(0.0, e), 0);
                trailGrad = float2(dR - dC, dU - dC) * 18.0 * splat.a * gWeatherParams.w;
                albedo    = lerp(albedo, lerp(albedo, float3(0.46, 0.62, 0.82), saturate(dC * 0.72)), splat.a);
                ao       *= lerp(1.0, 0.68, saturate(dC));
            }
        }
    }

    float wetness  = saturate(gWeatherParams.y);
    float flatMask = smoothstep(0.14, 0.015, slope);
    float pudNoise = Fbm2D(wp.xz * 0.22 + float2(1.7, -2.3)) * 0.65 + ValueNoise2D(wp.xz * 0.85) * 0.35;
    float pudMask  = saturate((pudNoise - lerp(0.86, 0.44, wetness)) * 6.5) * flatMask * smoothstep(0.05, 0.25, wetness) * (1.0 - splat.a * 0.85);

    albedo          *= lerp(1.0, 0.56, saturate(wetness * 0.55 + pudMask * 0.65));
    roughness        = lerp(roughness, 0.035, pudMask);
    clearcoat        = max(clearcoat, pudMask * 0.88);
    float metallic   = 0.0;
    subsurface       = max(subsurface, splat.a * 0.35);

    // Whiteout Triplanar Normal Mapping across XY, XZ, ZY projections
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
        float2 rip  = EvaluateRainRippleNormal(wp.xz, gCameraPosAndTime.w);
        float3 pudN = normalize(float3(rip.x * 0.55, 1.0, rip.y * 0.55));
        N = normalize(lerp(N, pudN, pudMask * 0.92));
    }

    if (gWeatherParams.y > 0.01)
    {
        float wetPuddle = smoothstep(0.35, 0.75, Fbm2D(wp.xz * 0.42)) * saturate(N.y * 1.4 - 0.15);
        float wet       = saturate(gWeatherParams.y * (0.45 + 0.75 * wetPuddle));
        albedo    *= lerp(1.0, 0.60, wet);
        roughness  = lerp(roughness, 0.09, wet);
        clearcoat  = max(clearcoat, wet * 0.85);
        ccRough    = min(ccRough, 0.06);
    }

    float3 emissive = float3(0.0, 0.0, 0.0);
    if (gTerrainMeta.w != 0u)
    {
        float rim = pow(1.0 - saturate(dot(N, V)), 3.0);
        emissive += float3(1.0, 0.62, 0.12) * rim * 1.25;
    }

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
    if ((matFlags & MAT_FLAG_SHADING_TOON) != 0u)
    {
        o.surfaceMeta = float4(saturate(gTerrainStyleParams0.x / 8.0), saturate(gTerrainStyleParams0.y), saturate(gTerrainStyleParams0.z * 0.5), 2.0 / 15.0);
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
