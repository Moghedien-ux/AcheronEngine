// Acheron Engine 9.0 — Deferred PBR Multi-Light Lighting Pass
// Evaluates 4-Cascade PCF CSM + 32-Tile Local Point/Spot Shadow Atlas + up to 128 Dynamic Lights +
// True Dark-Interior DXR Sky Occlusion + Colored Local Bounce GI + Dual-Lobe Skin/Eye Specular +
// Roughness-Filtered Hardware DXR 1.1 Reflections + Screen-Space Contact Shadows!

#include "Common.hlsli"

struct LocalShadowTile
{
    row_major float4x4 viewProj;
    float4 uvBounds; // x: uOffset, y: vOffset, z: uScale, w: vScale
};

cbuffer DeferredParamsCB : register(b2)
{
    float4 gDxrWeights;         // x: rtShadowStr, y: rtAoStr, z: rtBounceStr, w: rtReflStr
    float4 gScreenAndContact;   // xy: invScreen, z: contactShadowStr, w: ssaoStr
    float4 gSunScreenAndDebug;  // xy: sunScreenUV, z: debugViewMode, w: weatherWetness
    float4 gInteriorGiParams;   // x: interiorSkyOcclusionStr, y: localShadowStrength, z: localBounceStr, w: localTileCount
    float4 gCloudShadowParams;  // xy: camWorldXZ, z: invCloudShadowSpan (1/240), w: cloudShadowStr
    float4 gAerialParams;       // x: aerialPerspectiveStr, y: fogStart, z: fogDensity, w: unused
};

Texture2D<float4> gGBufAlbedoMetal  : register(t0);
Texture2D<float4> gGBufNormalRough  : register(t1);
Texture2D<float4> gGBufEmissiveAo   : register(t2);
Texture2D<float4> gGBufSurfaceMeta  : register(t3);
Texture2D<float>  gDepthTex         : register(t4);
Texture2D<float>  gShadowAtlas      : register(t5);
Texture2D<float4> gBrdfLut          : register(t6);
Texture2D<float4> gEnvMap           : register(t7);
Texture2D<float4> gRtGiTex          : register(t8);
Texture2D<float4> gRtReflTex        : register(t9);
Texture2D<float4> gSsaoTex          : register(t10);
StructuredBuffer<GpuLight> gLights  : register(t11);
Texture2D<float>  gLocalShadowAtlas : register(t12);
StructuredBuffer<LocalShadowTile> gLocalShadowTiles : register(t13);
Texture2D<float>  gCloudShadowMap   : register(t14);

// Acheron 12.0 — Virtual Shadow Map (page table + resident depth atlas)
Texture2D<float>        gVsmAtlas      : register(t15);
StructuredBuffer<uint4> gVsmPageTable  : register(t16);
// Acheron 12.5 — Physical Sky-View LUT + Colored Multi-Bounce GI
Texture2D<float4>       gSkyViewLut    : register(t17);
Texture2D<float4>       gRtBounceTex   : register(t18);
// Acheron 14.0 — Unified 3D Froxel Fog, 3D Clustered Lights & DXR DDGI Probe Volume
Texture3D<float4>       gFroxelFog           : register(t19);
StructuredBuffer<uint2> gClusterGrid         : register(t20);
StructuredBuffer<uint>  gClusterLightIndices : register(t21);
Texture2D<float4>       gDdgiIrradiance      : register(t22);
Texture2D<float2>       gDdgiDepth           : register(t23);
// Acheron 15.0 — Multi-Bounce Screen-Space Global Illumination
Texture2D<float4>       gSsgiTex             : register(t24);
// Acheron 17.0 — Synced Terrain Heightfield for Distant Mountain Horizon Shadows
Texture2D<float>        gTerrainHeightMap    : register(t25);
// Acheron 20.0 — 3D Frustum Aerial Perspective Scattering LUT
Texture3D<float4>       gAerialPerspectiveLut : register(t26);
// Acheron 21.0 — Per-Probe Relocated Offsets & Active Mask
StructuredBuffer<float4> gDdgiProbeOffsets    : register(t27);
// Acheron 23.0 — 2nd Far-World Toroidal DDGI Cascade + Parallax-Corrected Local Reflection Probe Atlas
Texture2D<float4>        gDdgiFarIrradiance   : register(t28);
Texture2D<float2>        gDdgiFarDepth        : register(t29);
StructuredBuffer<float4> gDdgiFarProbeOffsets : register(t30);
Texture2D<float4>        gLocalReflProbeAtlas : register(t31);

cbuffer VsmCB : register(b3)
{
    row_major float4x4 gVsmClipmapVP[4];
    float4 gVsmParams;            // x: enable, y: pagesPerAxis (16), z: atlasPagesPerAxis (16), w: pageTexels (128)
    float4 gVsmClipmapTexelWorld; // world texel size per clipmap 0..3
    int4   gVsmToroidalOrigin[4]; // xy: originPageX, originPageY
};

cbuffer ClusterDdgiCB : register(b4)
{
    float4 gClusterDimsAndEnable;     // xyz: 16, 9, 24, w: clusteredEnable
    float4 gClusterZRange;            // x: clusterNear, y: clusterFar, z: froxelFogEnable, w: ddgiStrength
    float4 gDdgiOriginAndSpacingX;    // xyz: gridMinWorldPos, w: spacingXZ
    float4 gDdgiDimsAndSpacingY;      // xyz: 12, 6, 12, w: spacingY
    float4 gSsgiParams;               // x: ssgiStrength, y: underwaterCausticsEnable, z: bentNormalsEnable, w: aerialLutEnable
    int4   gDdgiScrollOffset;         // xyz: toroidal integer wrap offset, w: reserved
    float4 gTerrainShadowBounds;      // xy: minXZ, z: invWidth, w: invDepth
    // Acheron 23.0 — Far DDGI Cascade & Local Reflection Probes
    float4 gDdgiFarOriginAndSpacingX; // xyz: far gridMinWorldPos, w: far spacingXZ
    float4 gDdgiFarDimsAndSpacingY;   // xyz: 12, 6, 12, w: far spacingY
    int4   gDdgiFarScrollOffset;      // xyz: far toroidal integer wrap offset, w: ddgiFarEnable
    float4 gReflProbeCountAndFlags;   // x: activeProbeCount (0..4), y: localProbesEnable (0/1), zw: reserved
    float4 gReflProbePosRadius[4];    // xyz: probe world pos, w: intensity
    float4 gReflProbeBoxExtents[4];   // xyz: half-extents, w: blendDistance
};

SamplerState           gLinearClamp : register(s0);
SamplerComparisonState gShadowCmp   : register(s1);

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

float3 ReconstructWorldDef(float2 uv, float depth)
{
    float4 ndc = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0);
    float4 wp  = mul(ndc, gInvViewProj);
    return wp.xyz / max(abs(wp.w), 1e-5) * (wp.w >= 0.0 ? 1.0 : -1.0);
}

float2 VogelDiskSample(int idx, int count, float phi)
{
    static const float kGoldenAngle = 2.39996323;
    float r = sqrt((float(idx) + 0.5) / float(count));
    float theta = float(idx) * kGoldenAngle + phi;
    return float2(cos(theta), sin(theta)) * r;
}

float SampleCascadeDef(uint cascadeIdx, float3 worldPos, float3 N, float3 L, float2 screenPx)
{
    float normalBias = gShadowParams.w * (1.0 + float(cascadeIdx) * 0.72);
    float3 biasedPos = worldPos + N * normalBias;
    float4 lp = mul(float4(biasedPos, 1.0), gCascadeViewProj[cascadeIdx]);
    float3 proj = lp.xyz / max(lp.w, 1e-5);
    float2 uv = float2(proj.x * 0.5 + 0.5, 0.5 - proj.y * 0.5);
    if (uv.x < 0.002 || uv.x > 0.998 || uv.y < 0.002 || uv.y > 0.998 || proj.z <= 0.0 || proj.z >= 1.0)
        return 1.0;

    float2 atlasOff = float2((cascadeIdx & 1) * 0.5, (cascadeIdx >> 1) * 0.5);
    float2 atlasUv  = atlasOff + uv * 0.5;
    float2 uvMin    = atlasOff + 0.0006;
    float2 uvMax    = atlasOff + 0.4994;

    float ndotl = max(dot(N, L), 0.0);
    float bias  = max(gSunColorAndShadowBias.w * (1.0 - ndotl) * 2.4, gSunColorAndShadowBias.w * 0.55);
    float texel = gShadowParams.x * (1.15 + float(cascadeIdx) * 0.45);
    float phi   = frac(52.9829189 * frac(dot(screenPx, float2(0.06711056, 0.00583715)))) * TWO_PI;

    // Stage 1: Contact-Hardening PCSS Blocker Search (8-tap IGN-rotated Vogel disk)
    uint atlasW = 4096u, atlasH = 4096u;
    gShadowAtlas.GetDimensions(atlasW, atlasH);
    float searchRadius = texel * (cascadeIdx == 0u ? 5.2 : (cascadeIdx == 1u ? 3.8 : 2.6));

    float blockerSum   = 0.0;
    float blockerCount = 0.0;
    [unroll]
    for (int b = 0; b < 8; ++b)
    {
        float2 off = VogelDiskSample(b, 8, phi) * searchRadius;
        float2 sUv = clamp(atlasUv + off, uvMin, uvMax);
        int2   px  = int2(sUv * float2(atlasW, atlasH));
        float  sd  = gShadowAtlas.Load(int3(px, 0));
        if (sd < proj.z - bias)
        {
            blockerSum   += sd;
            blockerCount += 1.0;
        }
    }

    if (blockerCount < 0.5) return 1.0;

    // Stage 2: Blocker-distance penumbra radius (sharp contact shadows, soft tall canopies)
    float avgBlocker = blockerSum / blockerCount;
    float depthDiff  = max(proj.z - avgBlocker, 0.0);
    float penumbraScale = (cascadeIdx == 0u) ? 165.0 : ((cascadeIdx == 1u) ? 105.0 : 65.0);
    float filterRadius = clamp(depthDiff * penumbraScale * texel, texel * 0.65, texel * (cascadeIdx == 0u ? 6.2 : 3.8));

    // Stage 3: 16-tap IGN-rotated Vogel PCF filter at physical penumbra radius
    float lit = 0.0;
    [unroll]
    for (int i = 0; i < 16; ++i)
    {
        float2 off = VogelDiskSample(i, 16, phi + 1.0472) * filterRadius;
        float2 sUv = clamp(atlasUv + off, uvMin, uvMax);
        lit += gShadowAtlas.SampleCmpLevelZero(gShadowCmp, sUv, proj.z - bias);
    }
    return lit * (1.0 / 16.0);
}

float ComputeCsmDef(float3 worldPos, float3 N, float3 L, float viewDepth, float2 screenPx, out uint chosenCascade)
{
    chosenCascade = 3;
    if (gShadowParams.z < 0.5) return 1.0;

    if (viewDepth < gCascadeSplits.x)      chosenCascade = 0;
    else if (viewDepth < gCascadeSplits.y) chosenCascade = 1;
    else if (viewDepth < gCascadeSplits.z) chosenCascade = 2;
    else                                   chosenCascade = 3;

    float sh = SampleCascadeDef(chosenCascade, worldPos, N, L, screenPx);
    if (chosenCascade < 3)
    {
        float splitFar = (chosenCascade == 0) ? gCascadeSplits.x
                       : (chosenCascade == 1) ? gCascadeSplits.y : gCascadeSplits.z;
        float blendZone = splitFar * 0.14;
        float blendT = saturate((viewDepth - (splitFar - blendZone)) / max(blendZone, 0.01));
        if (blendT > 0.01)
        {
            float shNext = SampleCascadeDef(chosenCascade + 1, worldPos, N, L, screenPx);
            sh = lerp(sh, shNext, blendT);
        }
    }
    return lerp(1.0, sh, gShadowParams.y);
}

float3 MultiBounceAO(float visibility, float3 baseAlbedo)
{
    float3 a =  2.0404 * baseAlbedo - 0.3324;
    float3 b = -4.7951 * baseAlbedo + 0.6417;
    float3 c =  2.7552 * baseAlbedo + 0.6903;
    float  x = saturate(visibility);
    return max(x.xxx, ((x * a + b) * x + c) * x);
}

float ComputeSpecOcclusion(float NdotV, float aoVal, float rough)
{
    return saturate(pow(NdotV + aoVal, exp2(-16.0 * rough - 1.0)) - 1.0 + aoVal);
}

float ComputeBentSpecOcclusion(float3 R, float3 bentN, float aoVal, float rough)
{
    float baseOcc = saturate(pow(saturate(dot(R, bentN)) + aoVal, exp2(-16.0 * rough - 1.0)) - 1.0 + aoVal);
    float coneVis = saturate(dot(R, bentN) + 0.35 + rough * 0.65);
    return baseOcc * lerp(coneVis, 1.0, 0.35);
}

// LTC Polygon Vector-Irradiance Edge Integral (Heitz-Hill Rational Approximation)
float3 LtcEdgeVector(float3 v1, float3 v2)
{
    float x = dot(v1, v2);
    float y = abs(x);
    float a = 0.8543985 + (0.4965155 + 0.0145206 * y) * y;
    float b = 3.4175940 + (4.1616724 + y) * y;
    float v = a / max(b, 1e-4);
    float thetaSintheta = (x > 0.0) ? v : 0.5 * rsqrt(max(1.0 - x * x, 1e-7)) - v;
    return cross(v1, v2) * thetaSintheta;
}

float IntegrateLtcQuad(float3 p0, float3 p1, float3 p2, float3 p3, float3 N, float3 T1, float3 T2, float3 midDir, float aInv, float skew)
{
    float3 d0 = normalize(float3(dot(p0, T1) * aInv - dot(p0, N) * skew, dot(p0, T2) * aInv, max(dot(p0, N), -0.15)));
    float3 d1 = normalize(float3(dot(p1, T1) * aInv - dot(p1, N) * skew, dot(p1, T2) * aInv, max(dot(p1, N), -0.15)));
    float3 d2 = normalize(float3(dot(p2, T1) * aInv - dot(p2, N) * skew, dot(p2, T2) * aInv, max(dot(p2, N), -0.15)));
    float3 d3 = normalize(float3(dot(p3, T1) * aInv - dot(p3, N) * skew, dot(p3, T2) * aInv, max(dot(p3, N), -0.15)));

    float3 F = LtcEdgeVector(d0, d1) + LtcEdgeVector(d1, d2) + LtcEdgeVector(d2, d3) + LtcEdgeVector(d3, d0);
    float3 midL = float3(dot(midDir, T1) * aInv - dot(midDir, N) * skew, dot(midDir, T2) * aInv, dot(midDir, N));
    if (dot(F, midL) < 0.0) F = -F;

    float lenF = length(F);
    return saturate(0.5 * (lenF + max(F.z, 0.0)) / TWO_PI);
}

// Sample 32-Tile Local Shadow Atlas w/ Contact-Hardening Vogel-Disk PCSS
float SampleLocalShadowTile(uint tileIdx, float3 worldPos, float3 N, float3 L, float2 screenPx)
{
    uint maxTiles = (uint)(gInteriorGiParams.w + 0.5);
    if (tileIdx >= maxTiles) return 1.0;

    LocalShadowTile tile = gLocalShadowTiles[tileIdx];
    float3 biasedPos = worldPos + N * 0.055;
    float4 lp = mul(float4(biasedPos, 1.0), tile.viewProj);
    if (lp.w <= 0.001) return 1.0;

    float3 proj = lp.xyz / lp.w;
    float2 uv = float2(proj.x * 0.5 + 0.5, 0.5 - proj.y * 0.5);
    if (uv.x < 0.005 || uv.x > 0.995 || uv.y < 0.005 || uv.y > 0.995 || proj.z <= 0.0 || proj.z >= 1.0)
        return 1.0;

    float2 atlasUv = tile.uvBounds.xy + uv * tile.uvBounds.zw;
    float2 minUv   = tile.uvBounds.xy + float2(0.0005, 0.0008);
    float2 maxUv   = tile.uvBounds.xy + tile.uvBounds.zw - float2(0.0005, 0.0008);

    float ndotl = max(dot(N, L), 0.0);
    float bias  = max(0.00045 * (1.0 - ndotl) * 2.2, 0.00022);

    uint atlasW = 4096u, atlasH = 2048u;
    gLocalShadowAtlas.GetDimensions(atlasW, atlasH);
    float2 texel = float2(1.0 / float(atlasW), 1.0 / float(atlasH)) * 1.35;
    float  phi   = frac(52.9829189 * frac(dot(screenPx, float2(0.06711056, 0.00583715)))) * TWO_PI;

    // Stage 1: 4-tap IGN-rotated Vogel blocker search
    float2 searchRadius = texel * 3.8;
    float  blockerSum   = 0.0;
    float  blockerCount = 0.0;
    [unroll]
    for (int b = 0; b < 4; ++b)
    {
        float2 off = VogelDiskSample(b, 4, phi) * searchRadius;
        float2 sUv = clamp(atlasUv + off, minUv, maxUv);
        int2   px  = int2(sUv * float2(atlasW, atlasH));
        float  sd  = gLocalShadowAtlas.Load(int3(px, 0));
        if (sd < proj.z - bias)
        {
            blockerSum   += sd;
            blockerCount += 1.0;
        }
    }
    if (blockerCount < 0.5) return 1.0;

    // Stage 2: Contact-hardening penumbra radius scaled per tile texel
    float  avgBlocker   = blockerSum / blockerCount;
    float  depthDiff    = max(proj.z - avgBlocker, 0.0);
    float2 filterRadius = texel * clamp(depthDiff * 90.0, 0.75, 4.5);

    // Stage 3: 8-tap IGN-rotated Vogel disk PCF filter
    float lit = 0.0;
    [unroll]
    for (int i = 0; i < 8; ++i)
    {
        float2 off = VogelDiskSample(i, 8, phi + 0.7854) * filterRadius;
        float2 sUv = clamp(atlasUv + off, minUv, maxUv);
        lit += gLocalShadowAtlas.SampleCmpLevelZero(gShadowCmp, sUv, proj.z - bias);
    }
    return lit * 0.125;
}

uint SelectCubeFaceIndex(float3 lightToWorld)
{
    float3 a = abs(lightToWorld);
    if (a.x >= a.y && a.x >= a.z) return (lightToWorld.x >= 0.0) ? 0u : 1u;
    if (a.y >= a.x && a.y >= a.z) return (lightToWorld.y >= 0.0) ? 2u : 3u;
    return (lightToWorld.z >= 0.0) ? 4u : 5u;
}

// Acheron 26.0 — 4-Clipmap Toroidal Virtual Shadow Map sampling with 8-tap IGN Vogel PCF.
bool SampleVsmClipmap(uint c, float3 worldPos, float3 N, float3 L, float2 screenPx, out float outShadow, out float outEdgeDist)
{
    outShadow = 1.0;
    outEdgeDist = 0.0;

    const float texelW = max(gVsmClipmapTexelWorld[c], 0.005);
    const float normalOff = clamp(gShadowParams.w * max(texelW / 0.022, 0.65), 0.02, 0.45);
    const float4 lp = mul(float4(worldPos + N * normalOff, 1.0), gVsmClipmapVP[c]);
    const float3 proj = lp.xyz / max(abs(lp.w), 1e-5);
    const float2 uv = float2(proj.x * 0.5 + 0.5, 0.5 - proj.y * 0.5);
    if (uv.x <= 0.002 || uv.x >= 0.998 || uv.y <= 0.002 || uv.y >= 0.998 || proj.z <= 0.0 || proj.z >= 1.0)
        return false;

    const uint lx = min((uint)(uv.x * 16.0), 15u);
    const uint ly = min((uint)(uv.y * 16.0), 15u);
    const uint torX = (uint)((gVsmToroidalOrigin[c].x + int(lx)) & 15);
    const uint torY = (uint)((gVsmToroidalOrigin[c].y + int(ly)) & 15);
    const uint4 pg = gVsmPageTable[c * 256u + torY * 16u + torX];
    if (pg.w == 0u) return false;

    const float  atlasTiles = max(gVsmParams.z, 1.0);
    const float  pageSpan   = 1.0 / atlasTiles;
    const float2 pageBase   = float2((float)pg.x, (float)pg.y) * pageSpan;
    const float2 inTile     = float2(frac(uv.x * 16.0), frac(uv.y * 16.0));
    const float2 atlasUv    = pageBase + inTile * pageSpan;
    const float  atlasRes   = max(gVsmParams.z * gVsmParams.w, 128.0);
    const float  halfTex    = 0.75 / atlasRes;
    const float2 minUv      = pageBase + halfTex;
    const float2 maxUv      = pageBase + pageSpan - halfTex;

    const float ndotl = max(dot(N, L), 0.0);
    const float bias  = max(gSunColorAndShadowBias.w * (1.0 - ndotl) * 2.1, gSunColorAndShadowBias.w * 0.50) * (0.70 + 0.30 * (float)c);

    const float phi = frac(52.9829189 * frac(dot(screenPx, float2(0.06711056, 0.00583715)))) * TWO_PI;
    const float2 filterRadius = float2(1.0 / atlasRes, 1.0 / atlasRes) * (1.35 * (1.0 + 0.12 * (float)c));

    float lit = 0.0;
    [unroll]
    for (int i = 0; i < 8; ++i)
    {
        const float2 off = VogelDiskSample(i, 8, phi) * filterRadius;
        const float2 sUv = clamp(atlasUv + off, minUv, maxUv);
        lit += gVsmAtlas.SampleCmpLevelZero(gShadowCmp, sUv, proj.z - bias);
    }

    outShadow   = lit * 0.125;
    outEdgeDist = min(min(uv.x, 1.0 - uv.x), min(uv.y, 1.0 - uv.y));
    return true;
}

float SampleVsmDef(float3 worldPos, float3 N, float3 L, float2 screenPx, out bool hit)
{
    hit = false;
    [unroll]
    for (uint c = 0u; c < 4u; ++c)
    {
        float s0 = 1.0;
        float edgeDist = 0.0;
        if (SampleVsmClipmap(c, worldPos, N, L, screenPx, s0, edgeDist))
        {
            hit = true;
            if (edgeDist < 0.06 && c < 3u)
            {
                float sNext = 1.0;
                float nextEdge = 0.0;
                if (SampleVsmClipmap(c + 1u, worldPos, N, L, screenPx, sNext, nextEdge))
                {
                    return lerp(sNext, s0, smoothstep(0.0, 0.06, edgeDist));
                }
            }
            return s0;
        }
    }
    return 1.0;
}

float3 SamplePrefilteredEnvDef(float3 R, float roughness, float3 irradiance)
{
    if ((gLightMeta.w & 1u) != 0u)
    {
        float2 uv = DirToEquirectUV(R);
        float3 sharp = gEnvMap.SampleLevel(gLinearClamp, uv, 0).rgb;
        float3 soft  = 0.25 * (
            gEnvMap.SampleLevel(gLinearClamp, uv + float2( 0.015 * roughness,  0.008 * roughness), 0).rgb +
            gEnvMap.SampleLevel(gLinearClamp, uv + float2(-0.015 * roughness,  0.008 * roughness), 0).rgb +
            gEnvMap.SampleLevel(gLinearClamp, uv + float2( 0.015 * roughness, -0.008 * roughness), 0).rgb +
            gEnvMap.SampleLevel(gLinearClamp, uv + float2(-0.015 * roughness, -0.008 * roughness), 0).rgb);
        float3 envSample = lerp(sharp, soft, saturate(roughness * 1.4));
        return lerp(envSample, irradiance, roughness * roughness * 0.65);
    }
    return irradiance;
}

float2 OctEncodeDef(float3 n)
{
    float2 sc = n.xz / max(abs(n.x) + abs(n.y) + abs(n.z), 1e-5);
    if (n.y < 0.0)
    {
        float2 sg = float2(n.x >= 0.0 ? 1.0 : -1.0, n.z >= 0.0 ? 1.0 : -1.0);
        sc = (1.0 - abs(sc.yx)) * sg;
    }
    return sc * 0.5 + 0.5;
}

float3 EvaluateDdgiCascade(
    float3 worldPos,
    float3 N,
    float3 V,
    float2 octN,
    float3 gridOrigin,
    float3 spacing,
    uint3  dims,
    int3   scrollOffset,
    Texture2D<float4> irrTex,
    Texture2D<float2> depthTex,
    StructuredBuffer<float4> offsetsBuf,
    out float weightOut)
{
    float biasScale = clamp(spacing.x / 4.5, 1.0, 2.5);
    float3 biasPos  = worldPos + N * (0.24 * biasScale) + V * (0.08 * biasScale);
    float3 gridRel  = (biasPos - gridOrigin) / max(spacing, float3(0.1, 0.1, 0.1));
    uint3  maxIdx   = dims - 1u;
    float3 clamped  = clamp(gridRel, float3(0, 0, 0), float3(maxIdx));
    uint3  baseC    = min((uint3)floor(clamped), maxIdx - 1u);
    float3 alpha3   = saturate(clamped - float3(baseC));

    float3 ddgiAccum  = float3(0.0, 0.0, 0.0);
    float  ddgiWeight = 0.0;

    [unroll]
    for (uint pIdx = 0u; pIdx < 8u; ++pIdx)
    {
        uint3 off = uint3(pIdx & 1u, (pIdx >> 1u) & 1u, (pIdx >> 2u) & 1u);
        uint3 gp  = min(baseC + off, maxIdx);
        float3 trilinear = lerp(1.0 - alpha3, alpha3, float3(off));
        float  w = trilinear.x * trilinear.y * trilinear.z;

        int3 ddgiDims = int3(dims);
        int3 physGp   = ((int3(gp) + scrollOffset) % ddgiDims + ddgiDims) % ddgiDims;
        uint probeId  = (uint)((physGp.z * ddgiDims.y + physGp.y) * ddgiDims.x + physGp.x);
        float4 pOff   = offsetsBuf[probeId];
        bool hasOffsetData = (abs(pOff.x) + abs(pOff.y) + abs(pOff.z) + abs(pOff.w)) > 1e-4;

        float3 probePos = gridOrigin + float3(gp) * spacing + pOff.xyz;
        float3 toProbe  = probePos - worldPos;
        float  distP    = length(toProbe);
        float3 dirToP   = toProbe / max(distP, 1e-4);

        float backW = saturate(dot(dirToP, N) * 0.5 + 0.5);
        w *= (backW * backW + 0.04);
        if (hasOffsetData && pOff.w < 0.25) w *= 0.05;

        float2 tileCoord = float2(probeId % 36u, probeId / 36u);
        float2 irrUv     = (tileCoord * 8.0 + 1.0 + octN * 6.0) / float2(288.0, 192.0);
        float4 irrSample = irrTex.SampleLevel(gLinearClamp, irrUv, 0);
        w *= max(irrSample.a, 0.05);

        float2 dOct    = OctEncodeDef(-dirToP);
        float2 depthUv = (tileCoord * 16.0 + 1.0 + dOct * 14.0) / float2(576.0, 384.0);
        float2 moments = depthTex.SampleLevel(gLinearClamp, depthUv, 0);
        if (distP > moments.x)
        {
            float variance = max(abs(moments.y - moments.x * moments.x), 0.05);
            float diffD    = distP - moments.x;
            float cheb     = variance / (variance + diffD * diffD);
            w *= max(cheb * cheb * cheb, 0.05);
        }

        ddgiAccum  += irrSample.rgb * w;
        ddgiWeight += w;
    }

    weightOut = ddgiWeight;
    return (ddgiWeight > 1e-4) ? (ddgiAccum / ddgiWeight) : float3(0.0, 0.0, 0.0);
}

// Acheron 23.0 — Lagarde-Zanuttini Box-Projected Parallax-Corrected Local Reflection Probe Sampling
float3 SampleLocalReflectionProbes(float3 worldPos, float3 R, float roughness, float3 irradiance, out float weightOut)
{
    weightOut = 0.0;
    const uint probeCount = min((uint)(gReflProbeCountAndFlags.x + 0.5), 4u);
    if (gReflProbeCountAndFlags.y < 0.5 || probeCount == 0u) return float3(0.0, 0.0, 0.0);

    float3 accumCol = float3(0.0, 0.0, 0.0);
    float  accumW   = 0.0;

    for (uint pi = 0u; pi < probeCount; ++pi)
    {
        float3 probePos  = gReflProbePosRadius[pi].xyz;
        float  intensity = max(gReflProbePosRadius[pi].w, 0.0);
        float3 boxHalf   = max(gReflProbeBoxExtents[pi].xyz, float3(0.5, 0.5, 0.5));
        float  blendDist = max(gReflProbeBoxExtents[pi].w, 0.25);

        float3 localP    = abs(worldPos - probePos);
        float3 innerNorm = (boxHalf - localP) / blendDist;
        float  boxW      = saturate(min(innerNorm.x, min(innerNorm.y, innerNorm.z)) + 0.5);
        if (boxW <= 0.001) continue;

        float3 boxMin = probePos - boxHalf;
        float3 boxMax = probePos + boxHalf;
        float3 safeR  = float3(
            (abs(R.x) > 1e-5) ? R.x : 1e-5,
            (abs(R.y) > 1e-5) ? R.y : 1e-5,
            (abs(R.z) > 1e-5) ? R.z : 1e-5);
        float3 tFirst  = (boxMax - worldPos) / safeR;
        float3 tSecond = (boxMin - worldPos) / safeR;
        float3 tMax    = max(tFirst, tSecond);
        float  tHit    = min(tMax.x, min(tMax.y, tMax.z));
        float3 corrDir = normalize((worldPos + R * tHit) - probePos);

        float2 octUv = OctEncodeDef(corrDir);
        float2 tileMin = float2((float(pi) * 256.0 + 1.0) / 1024.0, 1.0 / 256.0);
        float2 tileMax = float2((float(pi) * 256.0 + 255.0) / 1024.0, 255.0 / 256.0);
        float2 baseUv  = float2((float(pi) * 256.0 + 1.0 + octUv.x * 254.0) / 1024.0, (1.0 + octUv.y * 254.0) / 256.0);

        float2 blurSpan = float2(roughness * (10.0 / 1024.0), roughness * (10.0 / 256.0));
        float3 sharp = gLocalReflProbeAtlas.SampleLevel(gLinearClamp, clamp(baseUv, tileMin, tileMax), 0).rgb;
        float3 soft  = 0.25 * (
            gLocalReflProbeAtlas.SampleLevel(gLinearClamp, clamp(baseUv + float2( blurSpan.x,  blurSpan.y), tileMin, tileMax), 0).rgb +
            gLocalReflProbeAtlas.SampleLevel(gLinearClamp, clamp(baseUv + float2(-blurSpan.x,  blurSpan.y), tileMin, tileMax), 0).rgb +
            gLocalReflProbeAtlas.SampleLevel(gLinearClamp, clamp(baseUv + float2( blurSpan.x, -blurSpan.y), tileMin, tileMax), 0).rgb +
            gLocalReflProbeAtlas.SampleLevel(gLinearClamp, clamp(baseUv + float2(-blurSpan.x, -blurSpan.y), tileMin, tileMax), 0).rgb);

        float3 probeCol = lerp(lerp(sharp, soft, saturate(roughness * 1.35)), irradiance, roughness * roughness * 0.55) * intensity;
        accumCol += probeCol * boxW;
        accumW   += boxW;
    }

    weightOut = saturate(accumW);
    return (accumW > 1e-4) ? (accumCol / accumW) : float3(0.0, 0.0, 0.0);
}

float ComputeLinearDistDef(float2 uv, float depth)
{
    return (depth >= 0.9998) ? 1e5 : length(ReconstructWorldDef(uv, depth) - gCameraPosAndTime.xyz);
}

void BilateralUpsampleHalfRes(
    float2 uv, float curDist, bool readSsao, bool readSsgi,
    out float4 outRtGi, out float outSsao, out float3 outBentN, out float3 outSsgi)
{
    uint2 rtDim = uint2(1u, 1u);
    gRtGiTex.GetDimensions(rtDim.x, rtDim.y);
    float2 halfDims = max(float2(rtDim), float2(2.0, 2.0));
    float2 invHalf  = 1.0 / halfDims;
    float2 fCoord   = uv * halfDims - 0.5;
    float2 baseIdx  = floor(fCoord);
    float2 fracUV   = saturate(fCoord - baseIdx);

    float  sigma = max(curDist * 0.035, 0.04);
    float  wSum  = 0.0;
    float4 accRt = float4(0.0, 0.0, 0.0, 0.0);
    float  accAo = 0.0;
    float3 accBn = float3(0.0, 0.0, 0.0);
    float3 accGi = float3(0.0, 0.0, 0.0);

    [unroll]
    for (int dy = 0; dy <= 1; ++dy)
    {
        [unroll]
        for (int dx = 0; dx <= 1; ++dx)
        {
            float2 tapUv   = clamp((baseIdx + float2(dx, dy) + 0.5) * invHalf, invHalf * 0.5, 1.0 - invHalf * 0.5);
            float  tapD    = gDepthTex.SampleLevel(gLinearClamp, tapUv, 0);
            float  tapDist = ComputeLinearDistDef(tapUv, tapD);
            float  bilinW  = ((dx == 0) ? (1.0 - fracUV.x) : fracUV.x) * ((dy == 0) ? (1.0 - fracUV.y) : fracUV.y);
            float  depthW  = exp(-abs(tapDist - curDist) / sigma);
            float  w       = max(bilinW * depthW, 1e-5);

            accRt += gRtGiTex.SampleLevel(gLinearClamp, tapUv, 0) * w;
            if (readSsao)
            {
                float4 ssaoSample = gSsaoTex.SampleLevel(gLinearClamp, tapUv, 0);
                accAo += ssaoSample.a * w;
                accBn += ssaoSample.rgb * w;
            }
            if (readSsgi) accGi += gSsgiTex.SampleLevel(gLinearClamp, tapUv, 0).rgb * w;
            wSum += w;
        }
    }

    float invW = 1.0 / max(wSum, 1e-5);
    outRtGi  = accRt * invW;
    outSsao  = readSsao ? (accAo * invW) : 1.0;
    outBentN = (readSsao && dot(accBn, accBn) > 1e-5) ? normalize(accBn) : float3(0.0, 1.0, 0.0);
    outSsgi  = readSsgi ? (accGi * invW) : float3(0.0, 0.0, 0.0);
}

// Acheron 17.0 — Distant Terrain Heightfield Horizon Shadow Raymarch (beyond CSM range)
float SampleTerrainHorizonShadow(float3 worldPos, float3 sunDir)
{
    if (gTerrainShadowBounds.z <= 1e-6 || gTerrainShadowBounds.w <= 1e-6) return 1.0;
    if (sunDir.y <= 0.015 || sunDir.y >= 0.70) return 1.0;

    float t = 3.5;
    float vis = 1.0;
    [unroll]
    for (int s = 0; s < 12; ++s)
    {
        float3 sp = worldPos + sunDir * t;
        float2 uv = (sp.xz - gTerrainShadowBounds.xy) * gTerrainShadowBounds.zw;
        if (uv.x <= 0.005 || uv.x >= 0.995 || uv.y <= 0.005 || uv.y >= 0.995) break;

        float terrainY = gTerrainHeightMap.SampleLevel(gLinearClamp, uv, 0);
        float clearance = sp.y - terrainY;
        vis = min(vis, saturate(clearance / (0.35 + t * 0.035) + 0.15));
        t *= 1.38;
    }
    return lerp(0.18, 1.0, vis);
}

float4 PSMain(VSOut input) : SV_Target
{
    float depth = gDepthTex.Sample(gLinearClamp, input.uv);
    if (depth >= 0.9998)
    {
        discard;
    }

    float4 gb0      = gGBufAlbedoMetal.Sample(gLinearClamp, input.uv);
    float4 gb1      = gGBufNormalRough.Sample(gLinearClamp, input.uv);
    float4 gb2      = gGBufEmissiveAo.Sample(gLinearClamp, input.uv);
    float4 surfMeta = gGBufSurfaceMeta.Sample(gLinearClamp, input.uv);

    float3 albedo     = gb0.rgb;
    float  metallic   = saturate(gb0.a);
    float3 N          = (dot(gb1.xyz, gb1.xyz) > 1e-4) ? normalize(gb1.xyz) : float3(0.0, 1.0, 0.0);
    float  roughness  = clamp(gb1.a, 0.04, 1.0);
    float3 emissive   = gb2.rgb;
    float  ao         = saturate(gb2.a);
    float  clearcoat  = surfMeta.r;
    float  ccRough    = max(surfMeta.g, 0.04);
    float  subsurface = surfMeta.b;

    float3 worldPos  = ReconstructWorldDef(input.uv, depth);
    float3 camToPos  = worldPos - gCameraPosAndTime.xyz;
    float  distToCam = length(camToPos);
    float3 V         = -camToPos / max(distToCam, 1e-4);
    float  NdotV     = max(dot(N, V), 0.001);
    float  viewDepth = max(mul(float4(worldPos, 1.0), gView).z, 0.0);

    float3 sunDir = normalize(gSunDirAndIntensity.xyz);
    uint cascadeIdx = 0;
    float sunShadow = ComputeCsmDef(worldPos, N, sunDir, viewDepth, input.pos.xy, cascadeIdx);

    // Acheron 26.0 — Multi-Clipmap Virtual Shadow Map path (falls back gracefully to CSM on uncached pages)
    if (gVsmParams.x > 0.5)
    {
        bool vsmHit = false;
        const float vsmShadow = SampleVsmDef(worldPos, N, sunDir, input.pos.xy, vsmHit);
        if (vsmHit) sunShadow = vsmShadow;
    }

    // Live Cloudscape Shadow Projection across landscape, structures & valleys!
    if (gCloudShadowParams.w > 0.01)
    {
        float2 csUv = (worldPos.xz - gCloudShadowParams.xy) * gCloudShadowParams.z + 0.5;
        if (csUv.x > 0.01 && csUv.x < 0.99 && csUv.y > 0.01 && csUv.y < 0.99)
        {
            float cVis = gCloudShadowMap.SampleLevel(gLinearClamp, csUv, 0);
            sunShadow *= lerp(1.0, cVis, gCloudShadowParams.w);
        }
    }

    // Distant Terrain Heightfield Horizon Shadows (fills mountain/valley occlusion beyond CSM range)
    if (gTerrainShadowBounds.z > 1e-6 && gShadowParams.z > 0.5)
    {
        float distFade = smoothstep(gCascadeSplits.z * 0.75, gCascadeSplits.w * 1.15, viewDepth);
        if (distFade > 0.005)
        {
            float thSh = SampleTerrainHorizonShadow(worldPos, sunDir);
            sunShadow *= lerp(1.0, thSh, distFade * gShadowParams.y);
        }
    }

    // Hardware DXR 1.1 RT Soft Shadows, RTAO, Long-Range Sky Visibility & Roughness Reflections (Depth-Aware Bilateral Upsample)
    bool   readSsao = (gScreenAndContact.w > 0.001);
    bool   readSsgi = (gSsgiParams.x > 0.001);
    float4 rtGi     = float4(1.0, 1.0, 1.0, 0.0);
    float  ssaoRaw  = 1.0;
    float3 ssaoBentN = N;
    float3 ssgiRad  = float3(0.0, 0.0, 0.0);
    BilateralUpsampleHalfRes(input.uv, distToCam, readSsao, readSsgi, rtGi, ssaoRaw, ssaoBentN, ssgiRad);
    bool   useBentN = readSsao && (gSsgiParams.z > 0.5);
    float3 bentN    = useBentN ? normalize(lerp(N, ssaoBentN, 0.72)) : N;

    float  rtVal  = saturate(rtGi.a * 2.0);
    float  dxrSh  = (gDxrWeights.x > 0.001) ? lerp(1.0, lerp(0.35, 1.0, rtGi.r), gDxrWeights.x * rtVal) : 1.0;
    sunShadow     = (gDxrWeights.x > 0.001) ? lerp(sunShadow, min(sunShadow, dxrSh), saturate(gDxrWeights.x)) : sunShadow;
    float  dxrAo  = (gDxrWeights.y > 0.001) ? lerp(1.0, rtGi.g, gDxrWeights.y * rtVal) : 1.0;
    float  ssao   = readSsao ? lerp(1.0, ssaoRaw, gScreenAndContact.w * (gDxrWeights.y > 0.001 ? 0.35 : 1.0)) : 1.0;
    float  finalAo = ao * dxrAo * ssao;

    // True Interior Cave Occlusion: when enclosed under a cavern ceiling, rtGi.b -> 0 blocks sky ambient leak!
    float skyVis = (rtVal > 0.05) ? saturate(rtGi.b) : 1.0;
    float interiorSkyFactor = lerp(1.0, lerp(0.05, 1.0, skyVis), saturate(gInteriorGiParams.x) * rtVal);

    // Screen-Space Micro Contact Shadows
    float contactSh = 1.0;
    if (gScreenAndContact.z > 0.001 && depth < 0.996)
    {
        float2 rayDir2D = normalize(gSunScreenAndDebug.xy - input.uv + 1e-5);
        float2 stepPx   = rayDir2D * gScreenAndContact.xy * 2.1;
        float occ = 0.0;
        [unroll]
        for (int cs = 1; cs <= 5; ++cs)
        {
            float2 cuv = clamp(input.uv + stepPx * float(cs), float2(0.001, 0.001), float2(0.999, 0.999));
            float sd = gDepthTex.SampleLevel(gLinearClamp, cuv, 0);
            float diff = depth - sd;
            if (diff > 0.00008 && diff < 0.0032) occ = max(occ, 1.0 - float(cs) * 0.16);
        }
        contactSh = 1.0 - occ * 0.36 * gScreenAndContact.z;
    }

    // Immediate G-Buffer Debug Visualizers
    uint dbg = (uint)(gSunScreenAndDebug.z + 0.5);
    if (dbg == 1) return float4(albedo, 1.0);
    if (dbg == 2) return float4(pow(saturate(N * 0.5 + 0.5), 2.2) * 0.85, 1.0);
    if (dbg == 3) return float4(pow(saturate(roughness), 2.2).xxx * 0.85, 1.0);
    if (dbg == 4) return float4(pow(saturate(metallic), 2.2).xxx * 0.85, 1.0);
    if (dbg == 5) return float4((sunShadow * contactSh).xxx, 1.0);
    if (dbg == 6)
    {
        float3 cCol[4] = { float3(0.2, 0.9, 0.3), float3(0.95, 0.85, 0.15), float3(0.95, 0.4, 0.15), float3(0.9, 0.2, 0.7) };
        return float4(cCol[cascadeIdx] * (0.45 + 0.55 * sunShadow), 1.0);
    }
    if (dbg == 13 || dbg == 14)
    {
        float keyLight = saturate(dot(N, sunDir) * 0.5 + 0.5);
        float fill = 0.28 + 0.72 * lerp(0.38, 1.0, keyLight * lerp(0.55, 1.0, sunShadow));
        return float4(albedo * fill * finalAo, viewDepth);
    }

    float3 F0 = lerp(float3(0.04, 0.04, 0.04), albedo, metallic);
    uint shadingId = (uint)round(surfMeta.a * 15.0);

    // =========================================================================
    // Acheron 10.0 Versatile Shading Model Dispatch (Unlit / StylizedToon / Foliage / PBR)
    // =========================================================================
    if (shadingId == 4u)
    {
        return float4(albedo + emissive, viewDepth);
    }

    if (shadingId == 2u || shadingId == 3u)
    {
        float3 color = float3(0.0, 0.0, 0.0);
        float  ndotl = dot(N, sunDir);
        float  visSun = sunShadow * contactSh;
        float3 sunTint = gSunColorAndShadowBias.rgb * clamp(gSunDirAndIntensity.w * 0.30, 0.55, 1.38);

        if (shadingId == 2u)
        {
            // Stylized Cel / Painterly Ramp Shading (per-material toonSteps, toonSmoothness, rimStrength)
            float steps  = clamp(surfMeta.r * 8.0, 2.0, 6.0);
            float smooth = clamp(surfMeta.g, 0.015, 0.45);
            float rimStr = surfMeta.b * 2.0;

            float halfLam = saturate(ndotl * 0.5 + 0.5) * lerp(0.32, 1.0, visSun);
            float scaled  = halfLam * steps;
            float bandIdx = floor(scaled);
            float bandF   = smoothstep(0.5 - smooth, 0.5 + smooth, frac(scaled));
            float ramp    = saturate((bandIdx + bandF) / steps);

            // Stylized color-theory shadow shift (saturated cool/warm shadow tint + atmospheric emerald cavern bounce)
            float3 shadowHue = lerp(float3(0.46, 0.42, 0.54), float3(0.32, 0.52, 0.44), saturate(N.y * 0.5 + 0.5));
            float3 shadowCol = albedo * shadowHue * lerp(0.56, 0.95, interiorSkyFactor) * lerp(0.62, 1.0, finalAo);
            float3 caveMist  = float3(0.035, 0.085, 0.072) * (1.0 - interiorSkyFactor);
            float3 litCol    = albedo * sunTint * lerp(0.76, 1.08, finalAo);
            color = lerp(shadowCol + caveMist, litCol, ramp);

            // Crisp stepped specular highlight (gives clean stylized hair/armor shine!)
            float3 H = normalize(sunDir + V);
            float specRaw = pow(saturate(dot(N, H)), lerp(64.0, 12.0, roughness));
            float specBand = smoothstep(0.35 - smooth * 0.4, 0.42 + smooth * 0.4, specRaw);
            color += (lerp(float3(1.0, 0.96, 0.90), albedo, metallic) * specBand * (1.0 - roughness * 0.65) * 0.42 * visSun);

            // Subtle artistic Fresnel Rim Highlight (warm sunlit edge without blowing out dark suits)
            float rimFres = pow(1.0 - NdotV, 3.2);
            float rimStep = smoothstep(0.36, 0.66, rimFres) * saturate(ndotl * 0.5 + 0.60);
            color += gSunColorAndShadowBias.rgb * (rimStep * rimStr * 0.42 * lerp(0.35, 1.0, interiorSkyFactor));
        }
        else
        {
            // Botanical Stylized Foliage Shading (painterly canopy cloud + backlit sunlit petal glow!)
            float translucency = surfMeta.r * 2.0;
            float rimStr       = surfMeta.g * 2.0;

            float wrap = saturate(ndotl * 0.48 + 0.56);
            float litBand = smoothstep(0.18, 0.78, wrap * lerp(0.46, 1.0, visSun));
            float canopyGrad = lerp(0.74, 1.14, saturate(N.y * 0.5 + 0.5));

            // Warm rose/emerald painterly foliage shadow tint + radiant backlit sun scatter
            float3 shCol  = albedo * float3(0.56, 0.44, 0.60) * lerp(0.45, 0.96, interiorSkyFactor) * lerp(0.65, 1.0, finalAo);
            float3 sunCol = albedo * sunTint * canopyGrad;
            color = lerp(shCol, sunCol, litBand);

            float backScatter = pow(saturate(dot(-V, sunDir)), 2.6) * translucency * lerp(0.35, 1.0, visSun);
            float fresRim     = pow(1.0 - NdotV, 2.6) * rimStr * 0.35;
            color += albedo * gSunColorAndShadowBias.rgb * (backScatter * 0.65 + fresRim);
        }

        // Clustered local lights (shrine lanterns, torches, elemental glows) with clean stylized response
        bool useClusteredSt = (gClusterDimsAndEnable.w > 0.5);
        uint stClusterOff = 0u;
        uint stLoopCount  = min(gLightMeta.x, 128u);
        if (useClusteredSt)
        {
            uint cx = min((uint)(input.uv.x * gClusterDimsAndEnable.x), (uint)gClusterDimsAndEnable.x - 1u);
            uint cy = min((uint)(input.uv.y * gClusterDimsAndEnable.y), (uint)gClusterDimsAndEnable.y - 1u);
            uint cz = min((uint)(FroxelSliceFromDepth(viewDepth, gClusterZRange.x, gClusterZRange.y) * gClusterDimsAndEnable.z),
                          (uint)gClusterDimsAndEnable.z - 1u);
            uint cIdx = (cz * (uint)gClusterDimsAndEnable.y + cy) * (uint)gClusterDimsAndEnable.x + cx;
            uint2 hdr = gClusterGrid[cIdx];
            stClusterOff = hdr.x;
            stLoopCount  = min(hdr.y, 64u);
        }
        for (uint ci = 0u; ci < stLoopCount; ++ci)
        {
            uint i = useClusteredSt ? gClusterLightIndices[stClusterOff + ci] : ci;
            GpuLight lgt = gLights[i];
            uint lType = (uint)(lgt.positionAndType.w + 0.5);
            if (lType == LIGHT_DIRECTIONAL) continue;
            float3 toL = lgt.positionAndType.xyz - worldPos;
            float dSq = dot(toL, toL);
            float rng = max(lgt.directionAndRange.w, 0.01);
            if (dSq >= rng * rng) continue;
            float dist = sqrt(max(dSq, 1e-6));
            float3 L = toL / dist;
            float r = dist / rng;
            float win = saturate(1.0 - r * r * r * r);
            float att = (win * win) / (dSq + 0.65);
            if (lType == LIGHT_SPOT)
            {
                float cosAng = dot(-L, normalize(lgt.directionAndRange.xyz));
                float cone = saturate((cosAng - lgt.spotParams.y) / max(lgt.spotParams.x - lgt.spotParams.y, 1e-4));
                att *= cone * cone;
            }
            else if (lType == LIGHT_AREA_RECT || lType == LIGHT_AREA_DISK)
            {
                float facing = dot(-L, normalize(lgt.directionAndRange.xyz));
                att *= (lgt.spotParams.w > 0.5) ? abs(facing) : saturate(facing);
            }
            float lWrap = smoothstep(0.15, 0.72, saturate(dot(N, L) * 0.5 + 0.5));
            color += albedo * lgt.colorAndIntensity.rgb * (lgt.colorAndIntensity.w * att * lWrap * 0.42);
        }

        color += emissive;

        // Unified 3D Froxel Volumetric In-Scattering + stylized distance atmospheric perspective
        if (gClusterZRange.z > 0.5 && viewDepth > 0.25)
        {
            float  fZ = FroxelSliceFromDepth(viewDepth, 0.25, 140.0);
            float4 fx = gFroxelFog.SampleLevel(gLinearClamp, float3(input.uv, fZ), 0);
            color = color * lerp(1.0, fx.a, 0.78) + fx.rgb * (0.72 * interiorSkyFactor);
        }

        float fogStart = gSkyHorizonAndFogStart.w;
        float fogDens  = gGroundColorAndFogDens.w;
        if (fogDens > 1e-6 || gAerialParams.x > 0.01)
        {
            float fogDist = max(distToCam - fogStart * 0.5, 0.0);
            float fogFactor = saturate(1.0 - exp(-fogDist * (fogDens * 0.75 + gAerialParams.x * 0.0022)));
            float3 fogCol = lerp(gSkyHorizonAndFogStart.rgb, gSkyZenithAndAmbient.rgb, 0.28) * interiorSkyFactor;
            color = lerp(color, fogCol, fogFactor * 0.62);
        }
        return float4(color, viewDepth);
    }

    // Dual-Lobe Skin & Physical Corneal Eye Upgrade (shadingId == 6u -> Cornea/Sclera, effSubsurface > 0.2 -> Pore Micro-Skin)
    float heroSheen       = (shadingId == 5u) ? surfMeta.r : 0.0;
    float heroAniso       = (shadingId == 5u) ? (surfMeta.g * 2.0 - 1.0) : 0.0;
    float heroIridescence = (shadingId == 5u) ? surfMeta.b : 0.0;
    bool  isPhysicalEye   = (shadingId == 6u);
    float effClearcoat    = isPhysicalEye ? 0.92 : ((shadingId == 5u) ? 0.0 : clearcoat);
    float effCcRough      = isPhysicalEye ? 0.04 : ((shadingId == 5u) ? 0.12 : ccRough);
    float effSubsurface   = isPhysicalEye ? max(surfMeta.r, 0.28) : ((shadingId == 5u) ? 0.0 : subsurface);
    if (!isPhysicalEye && effSubsurface > 0.20)
    {
        effClearcoat = max(effClearcoat, effSubsurface * 0.38);
        effCcRough   = min(effCcRough, 0.22);
    }

    float3 upAxis = abs(N.y) < 0.96 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    float3 surfT  = normalize(cross(upAxis, N));
    float3 surfB  = cross(N, surfT);
    if (!isPhysicalEye && effSubsurface > 0.20 && distToCam < 18.0)
    {
        float poreFade = (1.0 - smoothstep(4.0, 18.0, distToCam)) * effSubsurface;
        float poreU    = ValueNoise3D(worldPos * 68.0) - 0.5;
        float poreV    = ValueNoise3D(worldPos * 68.0 + float3(5.2, 1.7, 3.1)) - 0.5;
        N = normalize(N + (surfT * poreU + surfB * poreV) * (0.14 * poreFade));
    }
    if (isPhysicalEye)
    {
        // Corneal dome parallax caustic focusing inside iris cone + wet tear meniscus specular
        float3 irisN = normalize(lerp(N, refract(-V, N, 1.0 / 1.376), 0.35));
        float  irisRing = saturate(1.0 - abs(dot(irisN, V) - 0.72) * 3.5);
        albedo = lerp(albedo, albedo * (1.18 + 0.32 * irisRing), saturate(dot(N, V)));
        roughness = min(roughness, 0.06);
    }
    float3 sheenCol = lerp(float3(1.0, 1.0, 1.0), albedo, 0.35);
    float3 iridTint = (heroIridescence > 0.01) ? EvaluateThinFilmIridescence(NdotV, heroIridescence) : float3(1.0, 1.0, 1.0);

    // 1. Directional Sun PBR + Clearcoat + Subsurface + Hero BRDF Extensions
    float3 sunRad = gSunColorAndShadowBias.rgb * gSunDirAndIntensity.w * (sunShadow * contactSh);
    float3 Lo = EvaluatePbrDirect(N, V, sunDir, sunRad, albedo, metallic, roughness, F0 * iridTint, effClearcoat, effCcRough, effSubsurface);
    if (shadingId == 5u)
    {
        float ndl = max(dot(N, sunDir), 0.0);
        if (ndl > 0.0)
        {
            float3 H = normalize(V + sunDir);
            float ndh = saturate(dot(N, H));
            if (heroSheen > 0.01)
            {
                float dSheen = DistributionCharlie(max(roughness, 0.35), ndh);
                float vSheen = VisibilityNeubelt(NdotV, ndl);
                Lo += sheenCol * (dSheen * vSheen * heroSheen * sunRad * ndl);
            }
            if (abs(heroAniso) > 0.01)
            {
                float r2 = max(roughness * roughness, 0.02);
                float aspect = sqrt(max(1.0 - 0.9 * abs(heroAniso), 0.05));
                float ax = (heroAniso >= 0.0) ? (r2 / aspect) : (r2 * aspect);
                float ay = (heroAniso >= 0.0) ? (r2 * aspect) : (r2 / aspect);
                float dAniso = DistributionGGXAniso(ndh, dot(surfT, H), dot(surfB, H), ax, ay);
                Lo += F0 * iridTint * (dAniso * 0.22 * abs(heroAniso) * sunRad * ndl);
            }
        }
    }

    // 2. 3D Clustered Light Loop (supports up to 1,024 dynamic lights!) + 32-Tile Local Shadow Atlas + Colored Bounce GI
    float3 localBounceAccum = float3(0.0, 0.0, 0.0);
    bool useClustered = (gClusterDimsAndEnable.w > 0.5);
    uint clusterOffset = 0u;
    uint loopCount = min(gLightMeta.x, 128u);
    if (useClustered)
    {
        uint cx = min((uint)(input.uv.x * gClusterDimsAndEnable.x), (uint)gClusterDimsAndEnable.x - 1u);
        uint cy = min((uint)(input.uv.y * gClusterDimsAndEnable.y), (uint)gClusterDimsAndEnable.y - 1u);
        uint cz = min((uint)(FroxelSliceFromDepth(viewDepth, gClusterZRange.x, gClusterZRange.y) * gClusterDimsAndEnable.z),
                      (uint)gClusterDimsAndEnable.z - 1u);
        uint cIdx = (cz * (uint)gClusterDimsAndEnable.y + cy) * (uint)gClusterDimsAndEnable.x + cx;
        uint2 hdr = gClusterGrid[cIdx];
        clusterOffset = hdr.x;
        loopCount     = min(hdr.y, 64u);
    }

    for (uint ci = 0u; ci < loopCount; ++ci)
    {
        uint i = useClustered ? gClusterLightIndices[clusterOffset + ci] : ci;
        GpuLight lgt = gLights[i];
        uint lType = (uint)(lgt.positionAndType.w + 0.5);
        float3 L;
        float  attenuation = 1.0;
        float  localShadow = 1.0;
        float  effRough = roughness;

        if (lType == LIGHT_DIRECTIONAL)
        {
            L = normalize(-lgt.directionAndRange.xyz);
        }
        else if (lType == LIGHT_AREA_RECT || lType == LIGHT_AREA_DISK)
        {
            float3 toCenter = lgt.positionAndType.xyz - worldPos;
            float  distSq   = dot(toCenter, toCenter);
            float  range    = max(lgt.directionAndRange.w, 0.01);
            if (distSq >= range * range) continue;

            float3 lightFwd = normalize(lgt.directionAndRange.xyz);
            float  facing   = dot(-normalize(toCenter + 1e-5), lightFwd);
            float  faceAtt  = (lgt.spotParams.w > 0.5) ? 1.0 : step(0.0, facing);
            if (faceAtt <= 0.001) continue;

            float3 upRef    = (abs(lightFwd.y) < 0.96) ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
            float3 lightR   = normalize(cross(upRef, lightFwd));
            float3 lightU   = cross(lightFwd, lightR);

            float halfW = max(lgt.spotParams.x * 0.5, 0.05);
            float halfH = max(lgt.spotParams.y * 0.5, 0.05);
            if (lType == LIGHT_AREA_DISK)
            {
                float radEq = max(halfW, halfH) * 0.8862;
                halfW = radEq;
                halfH = radEq;
            }

            float3 p0 = toCenter - lightR * halfW - lightU * halfH;
            float3 p1 = toCenter + lightR * halfW - lightU * halfH;
            float3 p2 = toCenter + lightR * halfW + lightU * halfH;
            float3 p3 = toCenter - lightR * halfW + lightU * halfH;

            float3 t1Raw = V - N * dot(V, N);
            float3 T1    = (dot(t1Raw, t1Raw) > 1e-5) ? normalize(t1Raw) : ((abs(N.y) < 0.96) ? normalize(cross(float3(0, 1, 0), N)) : normalize(cross(float3(1, 0, 0), N)));
            float3 T2    = cross(N, T1);
            float3 nUp   = float3(0.0, 0.0, 0.0);

            // Analytical LTC Diffuse + GGX Specular polygon integration
            float ltcDiff = IntegrateLtcQuad(p0, p1, p2, p3, N, T1, T2, toCenter, 1.0, 0.0);
            float rLtc    = clamp(roughness, 0.06, 1.0);
            float aInv    = 1.0 / (rLtc * (0.85 + 0.55 * (1.0 - NdotV)));
            float skew    = saturate((1.0 - NdotV) * (1.0 - rLtc)) * 0.55;
            float ltcSpec = IntegrateLtcQuad(p0, p1, p2, p3, N, T1, T2, toCenter, aInv, skew);

            float ratio  = sqrt(distSq) / range;
            float win    = saturate(1.0 - ratio * ratio * ratio * ratio);
            float3 Fspec = F0 + (1.0 - F0) * pow(1.0 - NdotV, 5.0);
            float3 kD    = (1.0 - Fspec) * (1.0 - metallic);
            float3 lRad  = lgt.colorAndIntensity.rgb * (lgt.colorAndIntensity.w * (win * win) * 2.2);

            Lo += lRad * (albedo * kD * ltcDiff + Fspec * ltcSpec);
            localBounceAccum += lRad * ltcDiff * 0.5;
            continue;
        }
        else
        {
            float3 toLight = lgt.positionAndType.xyz - worldPos;
            float distSq = dot(toLight, toLight);
            float range = max(lgt.directionAndRange.w, 0.01);
            if (distSq >= range * range) continue;

            float dist = sqrt(max(distSq, 1e-6));
            L = toLight / dist;
            float ratio = dist / range;
            float win = saturate(1.0 - ratio * ratio * ratio * ratio);
            attenuation = (win * win) / (distSq + 0.55);

            if (lType == LIGHT_SPOT)
            {
                float3 spotDir = normalize(lgt.directionAndRange.xyz);
                float cosAng = dot(-L, spotDir);
                float cone = saturate((cosAng - lgt.spotParams.y) / max(lgt.spotParams.x - lgt.spotParams.y, 1e-4));
                attenuation *= cone * cone;

                if (lgt.spotParams.z >= 0.0 && attenuation > 0.002)
                {
                    uint tileIdx = (uint)(lgt.spotParams.z + 0.5);
                    float sVal = SampleLocalShadowTile(tileIdx, worldPos, N, L, input.pos.xy);
                    localShadow = lerp(1.0, sVal, gInteriorGiParams.y);
                }
            }
            else if (lType == LIGHT_POINT)
            {
                if (lgt.spotParams.z >= 0.0 && attenuation > 0.002)
                {
                    uint baseTile = (uint)(lgt.spotParams.z + 0.5);
                    uint faceIdx  = SelectCubeFaceIndex(-toLight);
                    float sVal = SampleLocalShadowTile(baseTile + faceIdx, worldPos, N, L, input.pos.xy);
                    localShadow = lerp(1.0, sVal, gInteriorGiParams.y);
                }
            }
        }

        if (attenuation > 0.0005)
        {
            float3 rawRad = lgt.colorAndIntensity.rgb * (lgt.colorAndIntensity.w * attenuation);
            Lo += EvaluatePbrDirect(N, V, L, rawRad * localShadow, albedo, metallic, effRough, F0 * iridTint, effClearcoat, effCcRough, effSubsurface);
            localBounceAccum += rawRad * (0.25 + 0.75 * localShadow);
        }
    }

    // 3. Pre-Integrated Multi-Scattering GGX IBL + World-Space 3D DDGI Probes + Roughness-Filtered DXR Reflections
    float hemi = saturate(bentN.y * 0.5 + 0.5);
    float3 irradiance = lerp(gGroundColorAndFogDens.rgb, lerp(gSkyHorizonAndFogStart.rgb * 0.72, gSkyZenithAndAmbient.rgb * 0.85, hemi), hemi);
    irradiance *= interiorSkyFactor;

    // Sample Dual-Cascade Toroidal 3D DDGI Irradiance Probe Volumes (Near 4.5m + Far 18m cross-fade)
    if (gClusterZRange.w > 0.01)
    {
        float2 octN        = OctEncodeDef(bentN);
        float3 nearSpacing = float3(gDdgiOriginAndSpacingX.w, gDdgiDimsAndSpacingY.w, gDdgiOriginAndSpacingX.w);
        uint3  nearDims    = uint3(gDdgiDimsAndSpacingY.xyz);

        float nearWeight = 0.0;
        float3 nearIrr = EvaluateDdgiCascade(
            worldPos, N, V, octN,
            gDdgiOriginAndSpacingX.xyz, nearSpacing, nearDims, gDdgiScrollOffset.xyz,
            gDdgiIrradiance, gDdgiDepth, gDdgiProbeOffsets, nearWeight);

        float farWeight = 0.0;
        float3 farIrr   = float3(0.0, 0.0, 0.0);
        if (gDdgiFarScrollOffset.w != 0)
        {
            float3 farSpacing = float3(gDdgiFarOriginAndSpacingX.w, gDdgiFarDimsAndSpacingY.w, gDdgiFarOriginAndSpacingX.w);
            uint3  farDims    = uint3(gDdgiFarDimsAndSpacingY.xyz);
            farIrr = EvaluateDdgiCascade(
                worldPos, N, V, octN,
                gDdgiFarOriginAndSpacingX.xyz, farSpacing, farDims, gDdgiFarScrollOffset.xyz,
                gDdgiFarIrradiance, gDdgiFarDepth, gDdgiFarProbeOffsets, farWeight);
        }

        if (nearWeight > 1e-4 || farWeight > 1e-4)
        {
            float3 nearSpan = float3(max(nearDims - 1u, 1u)) * nearSpacing;
            float3 relNear  = (worldPos - gDdgiOriginAndSpacingX.xyz) / max(nearSpan, float3(1.0, 1.0, 1.0));
            float3 edgeDist = min(relNear, 1.0 - relNear);
            float  nearCov  = saturate(min(edgeDist.x, min(edgeDist.y, edgeDist.z)) / 0.16);

            float3 ddgiIrr = nearIrr;
            if (nearWeight > 1e-4 && farWeight > 1e-4)
                ddgiIrr = lerp(farIrr, nearIrr, nearCov);
            else if (farWeight > 1e-4)
                ddgiIrr = farIrr;

            float ddgiBlend = saturate(gClusterZRange.w) * 0.68 * lerp(0.35, 1.0, interiorSkyFactor);
            irradiance = lerp(irradiance, max(irradiance * 0.52 + ddgiIrr * 0.58, 0.0), ddgiBlend);
        }
    }

    // Acheron 15.0 — Near-field Screen-Space Indirect Bounce GI (SSGI, bilateral depth-upsampled)
    if (gSsgiParams.x > 0.001)
    {
        irradiance += ssgiRad * (gSsgiParams.x * 0.42);
    }

    float4 rtBounce = (gDxrWeights.z > 0.001) ? gRtBounceTex.Sample(gLinearClamp, input.uv) : float4(0.0, 0.0, 0.0, 0.0);
    float3 multiBounceGi = rtBounce.rgb * saturate(rtBounce.a) * gDxrWeights.z * 0.78;
    float3 skyBounceLift = (gDxrWeights.z > 0.001)
        ? float3(0.70, 0.85, 1.06) * (skyVis * 0.18 * gDxrWeights.z * rtVal) + multiBounceGi
        : float3(0.0, 0.0, 0.0);

    // Colored Local Light Bounce GI (illuminates cave vaults with warm campfire/torch bounce!)
    float3 localBounceGi = localBounceAccum * (0.14 * gInteriorGiParams.z);

    float3 R = reflect(-V, N);
    float3 prefilteredEnv = SamplePrefilteredEnvDef(R, roughness, irradiance) * lerp(0.18, 1.0, interiorSkyFactor);

    float localProbeW = 0.0;
    float3 localProbeEnv = SampleLocalReflectionProbes(worldPos, R, roughness, irradiance, localProbeW);
    if (localProbeW > 0.001)
    {
        prefilteredEnv = lerp(prefilteredEnv, localProbeEnv, localProbeW * 0.85);
    }

    if (gDxrWeights.w > 0.001)
    {
        float4 rtRefl = gRtReflTex.Sample(gLinearClamp, input.uv);
        float reflWeight = saturate(rtRefl.a) * gDxrWeights.w * (1.0 - smoothstep(0.42, 0.82, roughness));
        reflWeight = saturate(reflWeight * (1.0 + gSunScreenAndDebug.w * 0.55));
        prefilteredEnv = lerp(prefilteredEnv, rtRefl.rgb, reflWeight);
    }

    float2 brdf = ((gLightMeta.w & 1u) != 0u)
        ? gBrdfLut.SampleLevel(gLinearClamp, float2(NdotV, roughness), 0).rg
        : float2(saturate(1.0 - roughness * 0.65), pow(1.0 - NdotV, 5.0) * (1.0 - roughness));

    float3 diffIbl = float3(0, 0, 0);
    float3 specIbl = float3(0, 0, 0);
    ComputeMultiScatterIBL(
        F0 * iridTint, brdf, albedo, metallic,
        prefilteredEnv * gSkyZenithAndAmbient.w,
        (irradiance + skyBounceLift) * gSkyZenithAndAmbient.w + localBounceGi,
        diffIbl, specIbl);
    float3 diffAo = MultiBounceAO(finalAo, albedo);
    float  specAo = useBentN
        ? ComputeBentSpecOcclusion(R, bentN, finalAo, roughness)
        : ComputeSpecOcclusion(NdotV, finalAo, roughness);
    float3 ambient = diffIbl * diffAo + specIbl * specAo;

    if (heroSheen > 0.01)
    {
        float sheenRim = pow(1.0 - NdotV, 3.0);
        ambient += sheenCol * (sheenRim * heroSheen * 0.32 * irradiance * diffAo);
    }
    else if (!isPhysicalEye && effSubsurface > 0.20)
    {
        float peachFuzz = pow(1.0 - NdotV, 3.4);
        ambient += lerp(float3(1.0, 0.88, 0.82), albedo, 0.45) * (peachFuzz * effSubsurface * 0.24 * irradiance * diffAo);
    }

    if (effClearcoat > 0.01)
    {
        float ccF = 0.04 + 0.96 * pow(1.0 - NdotV, 5.0);
        ambient += prefilteredEnv * (ccF * effClearcoat * gSkyZenithAndAmbient.w * ComputeSpecOcclusion(NdotV, finalAo, effCcRough));
    }

    float3 color = ambient + Lo + emissive;

    // Acheron 19.0 — World-Space Chromatic Submerged Underwater Caustics & Depth Absorption
    if (gSsgiParams.y > 0.5 && gCloudAndWindParams.w > -500.0)
    {
        float subDepth = gCloudAndWindParams.w - worldPos.y;
        if (subDepth > 0.02)
        {
            float2 cUv   = worldPos.xz * 0.85 + sunDir.xz * (subDepth * 0.45);
            float  ct    = gCameraPosAndTime.w;
            float  cFade = saturate(N.y * 0.85 + 0.15) * exp(-subDepth * 0.22) * smoothstep(0.02, 0.28, subDepth) * sunShadow * interiorSkyFactor;
            if (cFade > 0.002)
            {
                float3 causCol = float3(0.0, 0.0, 0.0);
                [unroll]
                for (int ch = 0; ch < 3; ++ch)
                {
                    float2 dispUv = cUv + float2((float(ch) - 1.0) * 0.035, (float(ch) - 1.0) * 0.022);
                    float ca1 = ValueNoise2D(dispUv * 1.15 + float2( ct * 0.42, -ct * 0.26));
                    float ca2 = ValueNoise2D(dispUv * 1.82 - float2( ct * 0.31, -ct * 0.46));
                    float c   = pow(saturate(1.0 - abs(ca1 - ca2) * 3.8), 3.0);
                    if (ch == 0)      causCol.r = c;
                    else if (ch == 1) causCol.g = c;
                    else              causCol.b = c;
                }
                color += causCol * gSunColorAndShadowBias.rgb * (gSunDirAndIntensity.w * 0.42 * cFade * albedo);
            }
            color *= lerp(float3(1.0, 1.0, 1.0), exp(-float3(0.24, 0.07, 0.035) * min(subDepth, 12.0)), 0.45);
        }
    }

    // 4. Unified 3D Froxel Volumetric In-Scattering + Atmospheric Aerial Perspective
    if (gClusterZRange.z > 0.5 && viewDepth > 0.25)
    {
        float  fZ = FroxelSliceFromDepth(viewDepth, 0.25, 140.0);
        float4 fx = gFroxelFog.SampleLevel(gLinearClamp, float3(input.uv, fZ), 0);
        color = color * lerp(1.0, fx.a, 0.88) + fx.rgb * (0.95 * interiorSkyFactor);
    }

    float fogStart = gSkyHorizonAndFogStart.w;
    float fogDens  = gGroundColorAndFogDens.w;
    float aerial   = max(gAerialParams.x, 0.0);
    if (gSsgiParams.w > 0.5 && aerial > 0.01 && distToCam > 4.0)
    {
        float  apZ = saturate(sqrt(saturate(distToCam / 400.0)));
        float4 ap  = gAerialPerspectiveLut.SampleLevel(gLinearClamp, float3(input.uv, apZ), 0);
        float  apBlend = saturate(aerial * smoothstep(4.0, 28.0, distToCam) * 0.72);
        color = color * lerp(1.0, saturate(ap.a), apBlend) + ap.rgb * (interiorSkyFactor * apBlend);
    }
    if (fogDens > 1e-6 || aerial > 0.01)
    {
        float fogDist = max(distToCam - fogStart * 0.45, 0.0);
        float heightFade = exp(-max(worldPos.y + 4.0, 0.0) * 0.022);
        float scatterRate = fogDens * (0.45 + 0.55 * heightFade) + aerial * 0.0026 * (0.35 + 0.65 * heightFade);
        float fogFactor = saturate(1.0 - exp(-fogDist * scatterRate));
        float3 viewRay = normalize(camToPos);
        float3 fogCol = (gAerialParams.w > 0.5)
            ? gSkyViewLut.SampleLevel(gLinearClamp, AtmoSkyViewDirToUV(float3(viewRay.x, max(viewRay.y, -0.02), viewRay.z)), 0).rgb * interiorSkyFactor
            : EvaluateProceduralSky(viewRay, sunDir,
                gSkyZenithAndAmbient.rgb, gSkyHorizonAndFogStart.rgb,
                gGroundColorAndFogDens.rgb, gSunColorAndShadowBias.rgb, false) * interiorSkyFactor;
        color = lerp(color, fogCol, fogFactor * lerp(0.55, 0.85, saturate(aerial)));
    }

    // Store linear viewDepth in .a so OceanWater & Refractive surfaces compute exact submergence depth!
    return float4(color, viewDepth);
}
