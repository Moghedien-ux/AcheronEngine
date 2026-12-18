// Acheron Engine 27.0 — Visibility Buffer Tile Classify & Material Compute Shader (cs_6_6)
// Evaluates exact perspective-correct analytical barycentric derivatives + PBR G-Buffer shading
// only on active 8x8 tiles containing Visibility Buffer geometry (eliminating quad overdraw).

#include "Common.hlsli"

struct GpuVertex
{
    float3 position;
    float3 normal;
    float4 tangent;
    float2 texCoord;
    float4 color;
    uint4  boneIndices;
    float4 boneWeights;
};

struct GpuMeshlet
{
    uint vertexOffset;
    uint triangleOffset;
    uint vertexCount;
    uint triangleCount;
    uint lodLevel;
    uint submeshIndex;
    uint pad0;
    uint pad1;
};

struct VisDrawDesc
{
    row_major float4x4 world;
    row_major float4x4 normalMatrix;
    float4 baseColor;
    float4 pbrParams;
    float4 emissiveAndStrength;
    float4 uvAndSelection;
    float4 clearcoatAndUvOffset;
    float4 specialParams;
    uint4  textureIndices;
    float4 styleParams0;
    float4 styleParams1;
    row_major float4x4 prevWorld;
    float4 heroBrdfParams;
    uint4  visMeta;  // x: isInstanced, y: instanceBase, z: doubleSided, w: reserved
    float4 visExtra; // x: maxWorldScale, yzw: reserved
};

struct VisibleClusterRecord
{
    uint drawIndex;
    uint meshletIndex;
    uint instanceIndex;
    uint flags; // bit 0: SW rasterized, bit 1: doubleSided, bits 8..15: lodLevel
};

cbuffer VisShadeCB : register(b2)
{
    uint4 gShadeMeta; // x: screenW, y: screenH, z: debugViewMode, w: tilesX
};

StructuredBuffer<uint64_t>             gVisBuffer         : register(t0, space0);
StructuredBuffer<VisibleClusterRecord> gVisibleClusters   : register(t1, space0);
StructuredBuffer<VisDrawDesc>          gVisDraws          : register(t2, space0);
StructuredBuffer<GpuVertex>            gVisVertices       : register(t3, space0);
StructuredBuffer<GpuMeshlet>           gVisMeshlets       : register(t4, space0);
StructuredBuffer<uint>                 gVisMeshletVerts   : register(t5, space0);
StructuredBuffer<uint>                 gVisMeshletTris    : register(t6, space0);
StructuredBuffer<GpuInstanceData>      gInstances         : register(t7, space0);
StructuredBuffer<uint>                 gVisActiveTiles    : register(t8, space0);
Texture2D<float4>                      gWindField         : register(t9, space0);
Texture2D                              gTextures[256]     : register(t0, space1);

RWTexture2D<float4>        gOutAlbedoMetal    : register(u0, space0);
RWTexture2D<float4>        gOutNormalRough    : register(u1, space0);
RWTexture2D<float4>        gOutEmissiveAo     : register(u2, space0);
RWTexture2D<float4>        gOutSurfaceMeta    : register(u3, space0);
RWTexture2D<float2>        gOutVelocity       : register(u4, space0);
RWStructuredBuffer<uint>   gVisActiveTilesOut : register(u5, space0);
RWByteAddressBuffer        gVisIndirectArgs   : register(u6, space0);
RWByteAddressBuffer        gVisStats          : register(u7, space0);

SamplerState gAnisoWrap   : register(s0);
SamplerState gLinearClamp : register(s1);

groupshared uint s_tileHasVis;

[numthreads(8, 8, 1)]
void CSVisTileClassify(uint3 tid : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint gtidIdx : SV_GroupIndex)
{
    if (gtidIdx == 0u) s_tileHasVis = 0u;
    GroupMemoryBarrierWithGroupSync();

    if (tid.x < gShadeMeta.x && tid.y < gShadeMeta.y)
    {
        const uint64_t vis = gVisBuffer[tid.y * gShadeMeta.x + tid.x];
        if ((vis & 0xFFFFFFFFull) != 0xFFFFFFFFull)
        {
            InterlockedOr(s_tileHasVis, 1u);
        }
    }
    GroupMemoryBarrierWithGroupSync();

    if (gtidIdx == 0u && s_tileHasVis != 0u)
    {
        uint slot = 0u;
        gVisIndirectArgs.InterlockedAdd(32u, 1u, slot);
        gVisActiveTilesOut[slot] = (gid.y << 16u) | (gid.x & 0xFFFFu);
        gVisStats.InterlockedAdd(20u, 1u);
    }
}

void EvalVisShadeWorldPos(GpuVertex gv, VisDrawDesc draw, row_major float4x4 instWorld, row_major float4x4 instPrevWorld,
                          out float4 outWorldPos, out float4 outPrevWorldPos)
{
    outWorldPos     = mul(float4(gv.position, 1.0), instWorld);
    outPrevWorldPos = mul(float4(gv.position, 1.0), instPrevWorld);
    if ((draw.textureIndices.w & MAT_FLAG_FOLIAGE_WIND) != 0u)
    {
        float t  = gCameraPosAndTime.w;
        float tP = t - (1.0 / 60.0);
        float w = gv.color.a * draw.specialParams.y * gCloudAndWindParams.z;
        float2 wUv = (outWorldPos.xz - gSnowTrailBounds.xy) / 160.0 + 0.5;
        float4 wf = (wUv.x > 0.01 && wUv.x < 0.99 && wUv.y > 0.01 && wUv.y < 0.99)
            ? gWindField.SampleLevel(gLinearClamp, wUv, 0)
            : float4(0.86, 0.51, 0.5, 0.0);

        float wfAmp    = 0.35 + 0.65 * saturate(wf.z + wf.w);
        float trunkW   = saturate(gv.color.a) * w;
        float branchPh = outWorldPos.x * 0.45 + outWorldPos.z * 0.37;
        float leafPh   = dot(outWorldPos.xyz, float3(2.3, 1.7, 2.9));

        float2 pushXZ  = wf.xy * (wfAmp * 0.90)
                       + float2(sin(t  * 2.1 + branchPh), cos(t  * 1.7 + outWorldPos.z * 0.48)) * 0.38
                       + float2(sin(t  * 6.4 + leafPh),   cos(t  * 5.9 - leafPh * 0.8)) * 0.14;
        float2 pushXZP = wf.xy * (wfAmp * 0.90)
                       + float2(sin(tP * 2.1 + branchPh), cos(tP * 1.7 + outPrevWorldPos.z * 0.48)) * 0.38
                       + float2(sin(tP * 6.4 + leafPh),   cos(tP * 5.9 - leafPh * 0.8)) * 0.14;

        float2 toFol   = outWorldPos.xz - gPlayerPosAndRadius.xz;
        float  pDist   = length(toFol);
        float  pRad    = max(gPlayerPosAndRadius.w * 1.45, 0.5);
        float  rustle  = saturate(1.0 - pDist / pRad) * w;
        float2 rustleV = (pDist > 1e-4) ? (toFol / pDist) * (rustle * 0.42) : float2(0.0, 0.0);

        outWorldPos.x     += pushXZ.x * trunkW * 0.24 + rustleV.x;
        outWorldPos.z     += pushXZ.y * trunkW * 0.24 + rustleV.y;
        outWorldPos.y     -= (abs(sin(t  * 2.1 + branchPh)) * 0.035 + rustle * 0.10) * trunkW;
        outPrevWorldPos.x += pushXZP.x * trunkW * 0.24 + rustleV.x;
        outPrevWorldPos.z += pushXZP.y * trunkW * 0.24 + rustleV.y;
        outPrevWorldPos.y -= (abs(sin(tP * 2.1 + branchPh)) * 0.035 + rustle * 0.10) * trunkW;
    }
}

float3 VisHsvToRgb(float h, float s, float v)
{
    float3 k = float3(1.0, 2.0 / 3.0, 1.0 / 3.0);
    float3 p = abs(frac(h.xxx + k) * 6.0 - 3.0);
    return v * lerp(float3(1.0, 1.0, 1.0), saturate(p - 1.0), s);
}

[numthreads(8, 8, 1)]
void CSVisTileShade(uint3 gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    const uint packedTile = gVisActiveTiles[gid.x];
    const uint px = (packedTile & 0xFFFFu) * 8u + gtid.x;
    const uint py = (packedTile >> 16u) * 8u + gtid.y;
    if (px >= gShadeMeta.x || py >= gShadeMeta.y) return;

    const uint64_t vis = gVisBuffer[py * gShadeMeta.x + px];
    const uint payload = uint(vis & 0xFFFFFFFFull);
    if (payload == 0xFFFFFFFFu) return;

    const uint visClusterIdx = payload >> 8u;
    const uint triIdx        = payload & 0xFFu;
    const VisibleClusterRecord vc = gVisibleClusters[visClusterIdx];
    const VisDrawDesc draw   = gVisDraws[vc.drawIndex];
    const GpuMeshlet  m      = gVisMeshlets[vc.meshletIndex];

    row_major float4x4 instWorld     = draw.world;
    row_major float4x4 instPrevWorld = draw.prevWorld;
    row_major float4x4 instNormalMat = draw.normalMatrix;
    float4 instTint = float4(1.0, 1.0, 1.0, 1.0);
    if (draw.visMeta.x != 0u)
    {
        GpuInstanceData inst = gInstances[vc.instanceIndex];
        instWorld     = inst.world;
        instPrevWorld = inst.prevWorld;
        instNormalMat = inst.normalMatrix;
        instTint      = inst.colorTint;
    }

    const uint packedTri = gVisMeshletTris[m.triangleOffset + min(triIdx, m.triangleCount - 1u)];
    const uint vIdx0 = gVisMeshletVerts[m.vertexOffset + (packedTri & 0xFFu)];
    const uint vIdx1 = gVisMeshletVerts[m.vertexOffset + ((packedTri >> 8u) & 0xFFu)];
    const uint vIdx2 = gVisMeshletVerts[m.vertexOffset + ((packedTri >> 16u) & 0xFFu)];

    const GpuVertex gv0 = gVisVertices[vIdx0];
    const GpuVertex gv1 = gVisVertices[vIdx1];
    const GpuVertex gv2 = gVisVertices[vIdx2];

    float4 wp0, pwp0, wp1, pwp1, wp2, pwp2;
    EvalVisShadeWorldPos(gv0, draw, instWorld, instPrevWorld, wp0, pwp0);
    EvalVisShadeWorldPos(gv1, draw, instWorld, instPrevWorld, wp1, pwp1);
    EvalVisShadeWorldPos(gv2, draw, instWorld, instPrevWorld, wp2, pwp2);

    const float4 c0 = mul(wp0, gViewProj);
    const float4 c1 = mul(wp1, gViewProj);
    const float4 c2 = mul(wp2, gViewProj);

    // Analytical perspective-correct homogeneous barycentrics + exact screen-space gradients
    const float ndcX = ((float)px + 0.5) * (2.0 / float(gShadeMeta.x)) - 1.0;
    const float ndcY = 1.0 - ((float)py + 0.5) * (2.0 / float(gShadeMeta.y));

    const float3 cx = float3(c0.x, c1.x, c2.x);
    const float3 cy = float3(c0.y, c1.y, c2.y);
    const float3 cw = float3(c0.w, c1.w, c2.w);
    const float3 uVec = cx - ndcX * cw;
    const float3 vVec = cy - ndcY * cw;

    const float3 b = cross(uVec, vVec);
    const float  sumB = b.x + b.y + b.z;
    const float  invSumB = (abs(sumB) > 1e-12) ? (1.0 / sumB) : 0.0;
    const float3 lambda = (abs(sumB) > 1e-12) ? (b * invSumB) : float3(1.0 / 3.0, 1.0 / 3.0, 1.0 / 3.0);

    const float3 db_dNdcX = cross(-cw, vVec);
    const float3 db_dNdcY = cross(uVec, -cw);
    const float  sumDbX   = db_dNdcX.x + db_dNdcX.y + db_dNdcX.z;
    const float  sumDbY   = db_dNdcY.x + db_dNdcY.y + db_dNdcY.z;

    const float3 dlambda_dNdcX = (db_dNdcX - lambda * sumDbX) * invSumB;
    const float3 dlambda_dNdcY = (db_dNdcY - lambda * sumDbY) * invSumB;
    const float3 dlambda_dx    = dlambda_dNdcX * (2.0 / float(gShadeMeta.x));
    const float3 dlambda_dy    = dlambda_dNdcY * (-2.0 / float(gShadeMeta.y));

    const float3 worldPos     = wp0.xyz * lambda.x + wp1.xyz * lambda.y + wp2.xyz * lambda.z;
    const float3 prevWorldPos = pwp0.xyz * lambda.x + pwp1.xyz * lambda.y + pwp2.xyz * lambda.z;
    const float  viewDepth    = max(mul(float4(worldPos, 1.0), gView).z, 0.0);

    const float3 rn0 = mul(float4(gv0.normal, 0.0), instNormalMat).xyz;
    const float3 rn1 = mul(float4(gv1.normal, 0.0), instNormalMat).xyz;
    const float3 rn2 = mul(float4(gv2.normal, 0.0), instNormalMat).xyz;
    const float3 n0 = (dot(rn0, rn0) > 1e-8) ? normalize(rn0) : float3(0.0, 1.0, 0.0);
    const float3 n1 = (dot(rn1, rn1) > 1e-8) ? normalize(rn1) : float3(0.0, 1.0, 0.0);
    const float3 n2 = (dot(rn2, rn2) > 1e-8) ? normalize(rn2) : float3(0.0, 1.0, 0.0);
    float3 N = normalize(n0 * lambda.x + n1 * lambda.y + n2 * lambda.z);

    // Front-face check: for CW front-facing triangles sumB < 0 in homogeneous cross convention
    const bool isFrontFace = (sumB < 0.0) || (draw.visMeta.z == 0u);
    if (!isFrontFace) N = -N;

    const float3 V = normalize(gCameraPosAndTime.xyz - worldPos);

    // Debug visualizers: 13 = Clusters (SW micro-clusters highlighted cyan-gold), 14 = LODs
    if (gShadeMeta.z == 13u || gShadeMeta.z == 14u)
    {
        float3 vizCol;
        if (gShadeMeta.z == 13u)
        {
            const uint clusterSalt = vc.meshletIndex + ((draw.visMeta.x != 0u) ? (vc.instanceIndex - draw.visMeta.y) * 7u : 0u);
            float hue = frac(float(clusterSalt) * 0.61803398875 + 0.13);
            float sat = ((vc.flags & 1u) != 0u) ? 0.92 : 0.72;
            float val = ((vc.flags & 1u) != 0u) ? 0.98 : 0.74;
            vizCol = VisHsvToRgb(hue, sat, val);
        }
        else
        {
            const uint lodLvl = (vc.flags >> 8u) & 0xFFu;
            vizCol = (lodLvl == 0u) ? float3(0.12, 0.88, 0.44)
                   : (lodLvl == 1u) ? float3(0.96, 0.72, 0.14)
                                    : float3(0.95, 0.24, 0.32);
        }

        gOutAlbedoMetal[uint2(px, py)] = float4(vizCol, 0.0);
        gOutNormalRough[uint2(px, py)] = float4(N, 0.55);
        gOutEmissiveAo[uint2(px, py)]  = float4(0.0, 0.0, 0.0, 1.0);
        gOutSurfaceMeta[uint2(px, py)] = float4(0.0, 0.5, 0.0, 1.0 / 15.0);
        gOutVelocity[uint2(px, py)]    = float2(0.0, 0.0);
        return;
    }

    const float3 rt0 = mul(float4(gv0.tangent.xyz, 0.0), instWorld).xyz;
    const float3 rt1 = mul(float4(gv1.tangent.xyz, 0.0), instWorld).xyz;
    const float3 rt2 = mul(float4(gv2.tangent.xyz, 0.0), instWorld).xyz;
    float3 T = rt0 * lambda.x + rt1 * lambda.y + rt2 * lambda.z;
    T = T - dot(T, N) * N;
    if (dot(T, T) > 1e-8)
    {
        T = normalize(T);
    }
    else
    {
        float3 fallbackUp = abs(N.y) < 0.99 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
        T = normalize(cross(fallbackUp, N));
    }
    const float handedness = (gv0.tangent.w * lambda.x + gv1.tangent.w * lambda.y + gv2.tangent.w * lambda.z) < 0.0 ? -1.0 : 1.0;
    const float3 B = cross(N, T) * handedness;
    const float3x3 TBN = float3x3(T, B, N);

    const float2 uv0 = gv0.texCoord * draw.uvAndSelection.xy + draw.clearcoatAndUvOffset.zw;
    const float2 uv1 = gv1.texCoord * draw.uvAndSelection.xy + draw.clearcoatAndUvOffset.zw;
    const float2 uv2 = gv2.texCoord * draw.uvAndSelection.xy + draw.clearcoatAndUvOffset.zw;
    float2 uv     = uv0 * lambda.x    + uv1 * lambda.y    + uv2 * lambda.z;
    float2 duv_dx = uv0 * dlambda_dx.x + uv1 * dlambda_dx.y + uv2 * dlambda_dx.z;
    float2 duv_dy = uv0 * dlambda_dy.x + uv1 * dlambda_dy.y + uv2 * dlambda_dy.z;

    const float4 vertColor = (gv0.color * lambda.x + gv1.color * lambda.y + gv2.color * lambda.z) * instTint;

    const uint albedoIdx = min(draw.textureIndices.x, 255u);
    const uint normalIdx = min(draw.textureIndices.y, 255u);
    const uint mrIdx     = min(draw.textureIndices.z, 255u);

    float effectivePom = (draw.heroBrdfParams.w > 0.001) ? draw.heroBrdfParams.w : (gWeatherParams.z * 0.028);
    float pomHeight = 1.0;
    if (effectivePom > 0.001 && draw.pbrParams.w > 0.20 && viewDepth < 28.0)
    {
        float3 viewTS = normalize(float3(dot(V, TBN[0]), dot(V, TBN[1]), max(dot(V, N), 0.22)));
        float pomFade = saturate(1.0 - viewDepth / 28.0) * effectivePom;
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

    const float4 texAlbedo = gTextures[NonUniformResourceIndex(albedoIdx)].SampleGrad(gAnisoWrap, uv, duv_dx, duv_dy);
    float3 albedo     = texAlbedo.rgb * draw.baseColor.rgb * vertColor.rgb;
    float  metallic   = saturate(draw.pbrParams.x);
    float  roughness  = clamp(draw.pbrParams.y, 0.04, 1.0);
    float  ao         = saturate(draw.pbrParams.z);
    float  clearcoat  = saturate(draw.clearcoatAndUvOffset.x);
    float  ccRough    = clamp(draw.clearcoatAndUvOffset.y, 0.04, 1.0);
    float  subsurface = saturate(draw.specialParams.x);

    if ((draw.textureIndices.w & MAT_FLAG_SHADING_FOLIAGE) != 0u)
    {
        float cluster = ValueNoise3D(worldPos * 3.8);
        float sprig   = ValueNoise3D(worldPos * 9.5 + float3(2.3, 5.1, 1.7));
        float petal   = ValueNoise3D(worldPos * 19.0);
        float dapple  = lerp(0.68, 1.24, saturate(cluster * 0.55 + sprig * 0.45));
        float sparkle = smoothstep(0.66, 0.92, petal) * 0.22;
        albedo = albedo * dapple + float3(sparkle, sparkle * 0.94, sparkle * 0.96) * saturate(N.y * 0.6 + 0.5);
        float3 leafGrad = float3(sprig - 0.5, (cluster - 0.5) * 0.5, petal - 0.5) * 0.32;
        N = normalize(N + leafGrad);
    }

    const float4 texMR = gTextures[NonUniformResourceIndex(mrIdx)].SampleGrad(gAnisoWrap, uv, duv_dx, duv_dy);
    metallic  = saturate(draw.pbrParams.x * texMR.b);
    roughness = clamp(draw.pbrParams.y * texMR.g, 0.04, 1.0);
    ao        = saturate(draw.pbrParams.z * texMR.r);
    ao       *= lerp(0.78, 1.0, saturate(pomHeight * 1.15));

    if (draw.pbrParams.w > 0.001)
    {
        float3 mapN = gTextures[NonUniformResourceIndex(normalIdx)].SampleGrad(gAnisoWrap, uv, duv_dx, duv_dy).xyz * 2.0 - 1.0;
        mapN.xy *= draw.pbrParams.w;
        N = normalize(mul(mapN, TBN));
    }

    if (gWeatherParams.x > 0.01)
    {
        float upMask = smoothstep(0.42, 0.78, N.y) * gWeatherParams.x;
        float snNoise = Fbm2D(worldPos.xz * 0.85);
        float snowMask = saturate(upMask * (0.65 + 0.55 * snNoise));
        float spark = pow(ValueNoise2D(worldPos.xz * 22.0 + V.xz * 2.5), 14.0) * 0.65;
        float3 snCol = float3(0.86, 0.92, 0.99) + spark;
        albedo = lerp(albedo, snCol, snowMask);
        roughness = lerp(roughness, 0.34, snowMask);
        metallic *= (1.0 - snowMask);
        subsurface = max(subsurface, snowMask * 0.30);
    }

    if (gWeatherParams.y > 0.01)
    {
        float wetPuddle = smoothstep(0.35, 0.75, Fbm2D(worldPos.xz * 0.42)) * saturate(N.y * 1.4 - 0.15);
        float wet = saturate(gWeatherParams.y * (0.45 + 0.75 * wetPuddle));
        albedo *= lerp(1.0, 0.60, wet);
        roughness = lerp(roughness, 0.09, wet);
        clearcoat = max(clearcoat, wet * 0.85);
        ccRough   = min(ccRough, 0.06);

        if (wetPuddle > 0.15 && gWeatherParams.y > 0.25)
        {
            float t = gCameraPosAndTime.w;
            float2 rc = floor(worldPos.xz * 2.6);
            float2 rf = frac(worldPos.xz * 2.6) - 0.5;
            float rt = frac(t * 1.35 + Hash21(rc));
            float ring = sin((length(rf) - rt * 0.45) * 42.0) * exp(-abs(length(rf) - rt * 0.45) * 14.0) * (1.0 - rt);
            N = normalize(N + float3(rf.x, 0.0, rf.y) * ring * wet * 0.55);
        }
    }

    float3 emissive = draw.emissiveAndStrength.rgb * draw.emissiveAndStrength.w;
    if (draw.uvAndSelection.z > 0.5)
    {
        float rim = pow(1.0 - saturate(dot(N, V)), 3.0);
        emissive += float3(1.0, 0.62, 0.12) * rim * 1.25;
    }

    // Analytical Specular Anti-Aliasing from exact screen-space barycentric normal derivatives
    if (gSnowTrailBounds.w > 0.001)
    {
        const float3 dndu = n0 * dlambda_dx.x + n1 * dlambda_dx.y + n2 * dlambda_dx.z;
        const float3 dndv = n0 * dlambda_dy.x + n1 * dlambda_dy.y + n2 * dlambda_dy.z;
        const float  variance = dot(dndu, dndu) + dot(dndv, dndv);
        const float  kernelRoughSq = min(2.0 * variance * gSnowTrailBounds.w, 0.18);
        roughness = sqrt(clamp(roughness * roughness + kernelRoughSq, 0.0016, 1.0));
    }

    float4 surfaceMeta;
    if ((draw.textureIndices.w & MAT_FLAG_SHADING_UNLIT) != 0u)
    {
        surfaceMeta = float4(0.0, 0.0, 0.0, 4.0 / 15.0);
    }
    else if ((draw.textureIndices.w & MAT_FLAG_SHADING_FOLIAGE) != 0u)
    {
        surfaceMeta = float4(saturate(draw.styleParams0.w * 0.5), saturate(draw.styleParams0.z * 0.5), 0.0, 3.0 / 15.0);
    }
    else if ((draw.textureIndices.w & MAT_FLAG_SHADING_TOON) != 0u)
    {
        surfaceMeta = float4(saturate(draw.styleParams0.x / 8.0), saturate(draw.styleParams0.y), saturate(draw.styleParams0.z * 0.5), 2.0 / 15.0);
    }
    else if ((draw.textureIndices.w & MAT_FLAG_SHADING_EYE) != 0u)
    {
        surfaceMeta = float4(saturate(draw.specialParams.x), saturate(draw.clearcoatAndUvOffset.y), saturate(draw.pbrParams.y), 6.0 / 15.0);
    }
    else if (draw.heroBrdfParams.x > 0.01 || abs(draw.heroBrdfParams.y) > 0.01 || draw.heroBrdfParams.z > 0.01)
    {
        surfaceMeta = float4(saturate(draw.heroBrdfParams.x), saturate(draw.heroBrdfParams.y * 0.5 + 0.5), saturate(draw.heroBrdfParams.z), 5.0 / 15.0);
    }
    else
    {
        surfaceMeta = float4(clearcoat, ccRough, subsurface, 1.0 / 15.0);
    }

    const float4 curClip  = mul(float4(worldPos, 1.0),     gUnjitteredViewProj);
    const float4 prevClip = mul(float4(prevWorldPos, 1.0), gPrevViewProj);
    const float2 curNdc   = curClip.xy  / max(abs(curClip.w),  1e-5);
    const float2 prevNdc  = prevClip.xy / max(abs(prevClip.w), 1e-5);
    const float2 curUv    = float2(curNdc.x  * 0.5 + 0.5, 0.5 - curNdc.y  * 0.5);
    const float2 prevUv   = float2(prevNdc.x * 0.5 + 0.5, 0.5 - prevNdc.y * 0.5);

    gOutAlbedoMetal[uint2(px, py)] = float4(max(albedo, 0.0), metallic);
    gOutNormalRough[uint2(px, py)] = float4(N, roughness);
    gOutEmissiveAo[uint2(px, py)]  = float4(max(emissive, 0.0), ao);
    gOutSurfaceMeta[uint2(px, py)] = surfaceMeta;
    gOutVelocity[uint2(px, py)]    = curUv - prevUv;
}
