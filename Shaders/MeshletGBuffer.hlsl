// Acheron Engine 12.5 — Hardware Mesh-Shader G-Buffer Pipeline (as_6_5 / ms_6_5 / ps_6_5)
// Executes per-cluster LOD cut, 6-plane frustum, backface normal-cone, and 5-mip Hi-Z
// occlusion culling inside the Amplification Shader, emits vertices/packed triangles in
// the Mesh Shader, and outputs the 4-MRT PBR G-Buffer (with Cluster & LOD visualizers).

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

struct GpuMeshletCullData
{
    float4 boundSphere; // xyz: local center, w: radius
    float4 normalCone;  // xyz: cone axis, w: sin(halfAngle) (>= 0.99 disables cone cull)
    float4 lodMetrics;  // x: lodError, y: parentError, z: radius, w: hash
};

cbuffer MeshletPassCB : register(b2)
{
    float4             gFrustumPlanes[6];
    row_major float4x4 gHiZViewProj;
    uint4              gMeshletRange;   // x: firstMeshlet, y: meshletCount, z: doubleSided, w: debugViewMode
    float4             gLodParams;      // x: projScaleY, y: lodErrorThresholdPx, z: maxWorldScale, w: lodCrossfadeWidthPx
    uint4              gCullFlags;      // x: frustumEnable, y: coneEnable, z: hiZEnable, w: pad
    float4             gHiZMipDims;     // x: mip0W, y: mip0H, z: hizBias, w: unused
    uint4              gInstanceRange;  // x: instanceBase, y: instanceCount, z: isInstanced, w: pad
};

StructuredBuffer<GpuVertex>          gVertices         : register(t0, space0);
StructuredBuffer<GpuMeshlet>         gMeshlets         : register(t1, space0);
StructuredBuffer<GpuMeshletCullData> gMeshletCull      : register(t2, space0);
StructuredBuffer<uint>               gMeshletVertices  : register(t3, space0);
StructuredBuffer<uint>               gMeshletTriangles : register(t4, space0);
Texture2D<float>                     gHiZMip0          : register(t5, space0);
Texture2D<float>                     gHiZMip1          : register(t6, space0);
Texture2D<float>                     gHiZMip2          : register(t7, space0);
Texture2D<float>                     gHiZMip3          : register(t8, space0);
Texture2D<float>                     gHiZMip4          : register(t9, space0);
Texture2D<float>                     gSnowTrailMap     : register(t10, space0);
Texture2D<float4>                    gWindField        : register(t11, space0);
StructuredBuffer<GpuInstanceData>    gInstances        : register(t12, space0);
Texture2D                            gTextures[256]    : register(t0, space1);
RWByteAddressBuffer                  gMeshletStats     : register(u0, space0);

SamplerState gAnisoWrap   : register(s0);
SamplerState gLinearClamp : register(s1);

struct MeshletPayload
{
    uint  meshletIndices[32];
    uint  instanceIndex;
    float crossfadeAlpha[32]; // per-meshlet signed crossfade alpha (1 = opaque, +a = fade-out, -a = fade-in)
};

struct MSOut
{
    float4               svPos     : SV_Position;
    float3               worldPos  : TEXCOORD0;
    float3               normal    : TEXCOORD1;
    float3               tangent   : TEXCOORD2;
    float3               bitangent : TEXCOORD3;
    float2               uv        : TEXCOORD4;
    float                viewDepth : TEXCOORD5;
    nointerpolation uint meshletId : TEXCOORD6;
    nointerpolation uint lodLevel  : TEXCOORD7;
    nointerpolation float xfadeAlpha : TEXCOORD8; // LOD crossfade alpha for dithered alpha test
    float4               curClip   : TEXCOORD9;
    float4               prevClip  : TEXCOORD10;
    float4               color     : COLOR1;
};

struct GBufferOut
{
    float4 albedoMetal : SV_Target0;
    float4 normalRough : SV_Target1;
    float4 emissiveAo  : SV_Target2;
    float4 surfaceMeta : SV_Target3;
    float2 velocity    : SV_Target4;
};

int2 LoadHiZDimsMeshlet(uint mip)
{
    uint2 d = uint2(1u, 1u);
    switch (mip)
    {
        case 0: gHiZMip0.GetDimensions(d.x, d.y); break;
        case 1: gHiZMip1.GetDimensions(d.x, d.y); break;
        case 2: gHiZMip2.GetDimensions(d.x, d.y); break;
        case 3: gHiZMip3.GetDimensions(d.x, d.y); break;
        default: gHiZMip4.GetDimensions(d.x, d.y); break;
    }
    return int2(max(d, uint2(1u, 1u)));
}

float LoadHiZMipTexelMeshlet(uint mip, int2 coord, int2 mipDim)
{
    int3 ic = int3(clamp(coord, int2(0, 0), mipDim - 1), 0);
    switch (mip)
    {
        case 0: return gHiZMip0.Load(ic);
        case 1: return gHiZMip1.Load(ic);
        case 2: return gHiZMip2.Load(ic);
        case 3: return gHiZMip3.Load(ic);
        default: return gHiZMip4.Load(ic);
    }
}

bool IsSphereOccludedHiZ(float3 centerWS, float radiusWS)
{
    static const float3 kCorners[8] = {
        float3(-1, -1, -1), float3( 1, -1, -1),
        float3(-1,  1, -1), float3( 1,  1, -1),
        float3(-1, -1,  1), float3( 1, -1,  1),
        float3(-1,  1,  1), float3( 1,  1,  1)
    };

    float2 minUv = float2(1e9, 1e9);
    float2 maxUv = float2(-1e9, -1e9);
    float  minZ  = 1.0;
    [unroll]
    for (int i = 0; i < 8; ++i)
    {
        float4 cp = mul(float4(centerWS + kCorners[i] * radiusWS, 1.0), gHiZViewProj);
        if (cp.w <= 0.25) return false;
        float3 ndc = cp.xyz / cp.w;
        float2 uv  = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
        minUv = min(minUv, uv);
        maxUv = max(maxUv, uv);
        minZ  = min(minZ, ndc.z);
    }
    if (minZ <= 0.0) return false;

    const float uvPad = 0.012;
    minUv -= uvPad;
    maxUv += uvPad;
    if (minUv.x < 0.01 || maxUv.x > 0.99 || minUv.y < 0.01 || maxUv.y > 0.99) return false;

    float2 rectPx = (maxUv - minUv) * gHiZMipDims.xy;
    float  maxDim = max(rectPx.x, rectPx.y);
    if (maxDim > 16.0) return false;

    uint   mip    = (uint)clamp(ceil(log2(max(maxDim, 1.0))), 0.0, 4.0);
    int2   mipDim = LoadHiZDimsMeshlet(mip);
    int2   c0     = int2(floor(minUv * float2(mipDim)));
    int2   c1     = int2(floor(maxUv * float2(mipDim)));
    if ((c1.x - c0.x) > 1 || (c1.y - c0.y) > 1) return false;

    float d0 = LoadHiZMipTexelMeshlet(mip, int2(c0.x, c0.y), mipDim);
    float d1 = LoadHiZMipTexelMeshlet(mip, int2(c1.x, c0.y), mipDim);
    float d2 = LoadHiZMipTexelMeshlet(mip, int2(c0.x, c1.y), mipDim);
    float d3 = LoadHiZMipTexelMeshlet(mip, int2(c1.x, c1.y), mipDim);
    float occluderMax = max(max(d0, d1), max(d2, d3));

    return (minZ > occluderMax + gHiZMipDims.z);
}

groupshared MeshletPayload s_payload;
groupshared uint s_visibleCount;
groupshared uint s_statTotal;
groupshared uint s_statLodCull;
groupshared uint s_statFrustCull;
groupshared uint s_statConeCull;
groupshared uint s_statHiZCull;
groupshared uint s_statTris;

[numthreads(32, 1, 1)]
void ASMain(uint gtid : SV_GroupThreadID, uint3 gid : SV_GroupID)
{
    uint instIdx = gInstanceRange.x + gid.y;
    if (gtid == 0u)
    {
        s_visibleCount  = 0u;
        s_statTotal     = 0u;
        s_statLodCull   = 0u;
        s_statFrustCull = 0u;
        s_statConeCull  = 0u;
        s_statHiZCull   = 0u;
        s_statTris      = 0u;
        s_payload.instanceIndex = instIdx;
    }
    GroupMemoryBarrierWithGroupSync();

    row_major float4x4 instWorld = gWorld;
    row_major float4x4 instNormalMat = gNormalMatrix;
    if (gInstanceRange.z != 0u)
    {
        GpuInstanceData inst = gInstances[instIdx];
        instWorld = inst.world;
        instNormalMat = inst.normalMatrix;
    }

    float sx = length(instWorld[0].xyz);
    float sy = length(instWorld[1].xyz);
    float sz = length(instWorld[2].xyz);
    float maxScale = max(max(sx, sy), max(sz, 0.001));
    if (gInstanceRange.z == 0u) maxScale = max(maxScale, gLodParams.z);
    float minScale = max(min(min(sx, sy), sz), 0.001);
    bool  isUniformScale = (maxScale <= minScale * 1.05);

    // Shared object/instance distance so all LOD0/LOD1/LOD2 clusters evaluate the exact same LOD cut (zero holes!)
    float3 objCenterWS = instWorld[3].xyz;
    float  objDist     = max(length(objCenterWS - gCameraPosAndTime.xyz), 0.25);

    uint localIdx = gid.x * 32u + gtid;
    if (localIdx < gMeshletRange.y)
    {
        uint mIdx = gMeshletRange.x + localIdx;
        GpuMeshletCullData cull = gMeshletCull[mIdx];

        float3 worldCenter = mul(float4(cull.boundSphere.xyz, 1.0), instWorld).xyz;
        float  worldRadius = max(cull.boundSphere.w * maxScale, 0.005);
        float3 viewToCenter = worldCenter - gCameraPosAndTime.xyz;
        float  centerDist   = length(viewToCenter);

        InterlockedAdd(s_statTotal, 1u);

        // 1. Continuous Screen-Space Error LOD Cut with Alpha-Dithered Crossfade
        //    Meshlets fade out via dithered alpha as parent error drops into transition band,
        //    while the next coarser LOD fades in with exact complementary Bayer pattern (zero holes/popping).
        float errPx = (cull.lodMetrics.x * maxScale / objDist) * gLodParams.x;
        float parentErrPx = (cull.lodMetrics.y >= 1e20)
            ? 1e20
            : (cull.lodMetrics.y * maxScale / objDist) * gLodParams.x;
        float threshold  = gLodParams.y;
        float xfadeWidth = max(gLodParams.w, 0.0);

        float myAlpha = 0.0;
        if (xfadeWidth <= 0.001)
        {
            myAlpha = ((errPx <= threshold) && (parentErrPx > threshold)) ? 1.0 : 0.0;
        }
        else if (errPx <= threshold && parentErrPx > threshold)
        {
            float pMargin = parentErrPx - threshold;
            myAlpha = (pMargin < xfadeWidth) ? clamp(pMargin / xfadeWidth, 0.02, 1.0) : 1.0;
        }
        else if (errPx > threshold && errPx < (threshold + xfadeWidth) && parentErrPx > (threshold + xfadeWidth))
        {
            float eMargin = errPx - threshold;
            myAlpha = -clamp(1.0 - eMargin / xfadeWidth, 0.02, 0.99);
        }

        bool visible = (abs(myAlpha) > 0.001);
        if (!visible)
        {
            InterlockedAdd(s_statLodCull, 1u);
        }

        // 2. 6-Plane View Frustum Sphere Test
        if (visible && gCullFlags.x != 0u)
        {
            [unroll]
            for (int p = 0; p < 6; ++p)
            {
                if (dot(gFrustumPlanes[p].xyz, worldCenter) + gFrustumPlanes[p].w < -worldRadius)
                {
                    visible = false;
                    break;
                }
            }
            if (!visible) InterlockedAdd(s_statFrustCull, 1u);
        }

        // 3. Conservative Backface Normal-Cone Test (skip on double-sided / foliage wind / non-uniform scale surfaces)
        if (visible && gCullFlags.y != 0u && isUniformScale && gMeshletRange.z == 0u && cull.normalCone.w < 0.99 && ((gTextureIndices.w & MAT_FLAG_FOLIAGE_WIND) == 0u))
        {
            float3 axisRaw = mul(float4(cull.normalCone.xyz, 0.0), instNormalMat).xyz;
            float  axisLenSq = dot(axisRaw, axisRaw);
            if (axisLenSq > 1e-6)
            {
                float3 axis = axisRaw * rsqrt(axisLenSq);
                if (dot(viewToCenter, axis) > cull.normalCone.w * centerDist + worldRadius)
                {
                    visible = false;
                    InterlockedAdd(s_statConeCull, 1u);
                }
            }
        }

        // 4. 5-Mip Hi-Z Occlusion Culling
        if (visible && gCullFlags.z != 0u && centerDist > worldRadius * 1.45)
        {
            if (IsSphereOccludedHiZ(worldCenter, worldRadius))
            {
                visible = false;
                InterlockedAdd(s_statHiZCull, 1u);
            }
        }

        if (visible)
        {
            uint slot = 0u;
            InterlockedAdd(s_visibleCount, 1u, slot);
            s_payload.meshletIndices[slot] = mIdx;
            s_payload.crossfadeAlpha[slot] = myAlpha;
            InterlockedAdd(s_statTris, gMeshlets[mIdx].triangleCount);
        }
    }

    GroupMemoryBarrierWithGroupSync();

    if (gtid == 0u)
    {
        if (s_statTotal > 0u)     gMeshletStats.InterlockedAdd(0u,  s_statTotal);
        if (s_visibleCount > 0u)  gMeshletStats.InterlockedAdd(4u,  s_visibleCount);
        if (s_statLodCull > 0u)   gMeshletStats.InterlockedAdd(8u,  s_statLodCull);
        if (s_statFrustCull > 0u) gMeshletStats.InterlockedAdd(12u, s_statFrustCull);
        if (s_statConeCull > 0u)  gMeshletStats.InterlockedAdd(16u, s_statConeCull);
        if (s_statHiZCull > 0u)   gMeshletStats.InterlockedAdd(20u, s_statHiZCull);
        if (s_statTris > 0u)      gMeshletStats.InterlockedAdd(24u, s_statTris);
    }

    DispatchMesh(s_visibleCount, 1u, 1u, s_payload);
}

[numthreads(64, 1, 1)]
[outputtopology("triangle")]
void MSMain(
    uint gtid : SV_GroupThreadID,
    uint gid  : SV_GroupID,
    in payload MeshletPayload payload,
    out vertices MSOut verts[64],
    out indices  uint3 tris[124])
{
    uint mIdx = payload.meshletIndices[gid];
    GpuMeshlet m = gMeshlets[mIdx];
    float meshletXfadeAlpha = payload.crossfadeAlpha[gid];

    row_major float4x4 instWorld     = gWorld;
    row_major float4x4 instPrevWorld = gPrevWorld;
    row_major float4x4 instNormalMat = gNormalMatrix;
    float4 instTint = float4(1.0, 1.0, 1.0, 1.0);
    if (gInstanceRange.z != 0u)
    {
        GpuInstanceData inst = gInstances[payload.instanceIndex];
        instWorld     = inst.world;
        instPrevWorld = inst.prevWorld;
        instNormalMat = inst.normalMatrix;
        instTint      = inst.colorTint;
    }

    SetMeshOutputCounts(m.vertexCount, m.triangleCount);

    if (gtid < m.vertexCount)
    {
        uint vIdx = gMeshletVertices[m.vertexOffset + gtid];
        GpuVertex gv = gVertices[vIdx];

        float4 worldPos     = mul(float4(gv.position, 1.0), instWorld);
        float4 prevWorldPos = mul(float4(gv.position, 1.0), instPrevWorld);
        float3 rawN = mul(float4(gv.normal, 0.0), instNormalMat).xyz;
        float3 N = (dot(rawN, rawN) > 1e-8) ? normalize(rawN) : float3(0.0, 1.0, 0.0);

        if ((gTextureIndices.w & MAT_FLAG_FOLIAGE_WIND) != 0u)
        {
            float t  = gCameraPosAndTime.w;
            float tP = t - (1.0 / 60.0);
            float w = gv.color.a * gSpecialParams.y * gCloudAndWindParams.z;
            float2 wUv = (worldPos.xz - gSnowTrailBounds.xy) / 160.0 + 0.5;
            float4 wf = (wUv.x > 0.01 && wUv.x < 0.99 && wUv.y > 0.01 && wUv.y < 0.99)
                ? gWindField.SampleLevel(gLinearClamp, wUv, 0)
                : float4(0.86, 0.51, 0.5, 0.0);

            float wfAmp    = 0.35 + 0.65 * saturate(wf.z + wf.w);
            float trunkW   = saturate(gv.color.a) * w;
            float branchPh = worldPos.x * 0.45 + worldPos.z * 0.37;
            float leafPh   = dot(worldPos.xyz, float3(2.3, 1.7, 2.9));

            float2 pushXZ  = wf.xy * (wfAmp * 0.90)
                           + float2(sin(t  * 2.1 + branchPh), cos(t  * 1.7 + worldPos.z * 0.48)) * 0.38
                           + float2(sin(t  * 6.4 + leafPh),   cos(t  * 5.9 - leafPh * 0.8)) * 0.14;
            float2 pushXZP = wf.xy * (wfAmp * 0.90)
                           + float2(sin(tP * 2.1 + branchPh), cos(tP * 1.7 + prevWorldPos.z * 0.48)) * 0.38
                           + float2(sin(tP * 6.4 + leafPh),   cos(tP * 5.9 - leafPh * 0.8)) * 0.14;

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

        if ((gTextureIndices.w & MAT_FLAG_TERRAIN_SPLAT) != 0u && gWeatherParams.w > 0.01)
        {
            float2 trUv = (worldPos.xz - gSnowTrailBounds.xy) / max(gSnowTrailBounds.z * 2.0, 1.0) + 0.5;
            if (trUv.x > 0.01 && trUv.x < 0.99 && trUv.y > 0.01 && trUv.y < 0.99)
            {
                float trailD = gSnowTrailMap.SampleLevel(gLinearClamp, trUv, 0);
                float snowPresent = saturate(gv.color.a + gWeatherParams.x);
                worldPos.y     -= trailD * 0.24 * snowPresent * gWeatherParams.w;
                prevWorldPos.y -= trailD * 0.24 * snowPresent * gWeatherParams.w;
            }
        }

        float4 viewPos = mul(worldPos, gView);
        float3 rawT = mul(float4(gv.tangent.xyz, 0.0), instWorld).xyz;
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
        float3 B = cross(N, T) * (gv.tangent.w < 0.0 ? -1.0 : 1.0);

        MSOut o;
        o.svPos     = mul(worldPos, gViewProj);
        o.worldPos  = worldPos.xyz;
        o.normal    = N;
        o.tangent   = T;
        o.bitangent = B;
        o.uv        = gv.texCoord * gUvAndSelection.xy + gClearcoatAndUvOffset.zw;
        o.viewDepth = max(viewPos.z, 0.0);
        o.meshletId = mIdx + (gInstanceRange.z != 0u ? (payload.instanceIndex - gInstanceRange.x) * 7u : 0u);
        o.lodLevel  = m.lodLevel;
        o.xfadeAlpha = meshletXfadeAlpha;
        o.curClip   = mul(worldPos,     gUnjitteredViewProj);
        o.prevClip  = mul(prevWorldPos, gPrevViewProj);
        o.color     = gv.color * instTint;
        verts[gtid] = o;
    }

    if (gtid < m.triangleCount)
    {
        uint p0 = gMeshletTriangles[m.triangleOffset + gtid];
        tris[gtid] = uint3(p0 & 0xFFu, (p0 >> 8u) & 0xFFu, (p0 >> 16u) & 0xFFu);
    }
    if (gtid + 64u < m.triangleCount)
    {
        uint tIdx = gtid + 64u;
        uint p1 = gMeshletTriangles[m.triangleOffset + tIdx];
        tris[tIdx] = uint3(p1 & 0xFFu, (p1 >> 8u) & 0xFFu, (p1 >> 16u) & 0xFFu);
    }
}

void EvaluateCobblestoneMS(float2 xz, out float3 col, out float rough, out float2 grad)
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

float3 MeshletHsvToRgb(float h, float s, float v)
{
    float3 k = float3(1.0, 2.0 / 3.0, 1.0 / 3.0);
    float3 p = abs(frac(h.xxx + k) * 6.0 - 3.0);
    return v * lerp(float3(1.0, 1.0, 1.0), saturate(p - 1.0), s);
}

float SampleTerrainHeightMicroMS(float3 wp, float4 splat)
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

float3 EvaluateTerrainMicroNormalGradMS(float3 wp, float4 splat, float viewDist)
{
    float fade = (saturate(1.0 - viewDist / 165.0) * 0.62 + 0.22);
    const float eps = 0.09;
    float hx = SampleTerrainHeightMicroMS(wp + float3(eps, 0.0, 0.0), splat)
             - SampleTerrainHeightMicroMS(wp - float3(eps, 0.0, 0.0), splat);
    float hy = SampleTerrainHeightMicroMS(wp + float3(0.0, eps, 0.0), splat)
             - SampleTerrainHeightMicroMS(wp - float3(0.0, eps, 0.0), splat);
    float hz = SampleTerrainHeightMicroMS(wp + float3(0.0, 0.0, eps), splat)
             - SampleTerrainHeightMicroMS(wp - float3(0.0, 0.0, eps), splat);
    return float3(hx, hy * 0.65, hz) * (1.85 * fade);
}

float2 EvaluateRainRippleNormalMS(float2 wpXZ, float t)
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

// 4x4 screen-pixel Bayer matrix for complementary LOD crossfade alpha testing
float BayerDither4x4(uint2 px)
{
    static const float kBayer[16] = {
         0.0 / 16.0,  8.0 / 16.0,  2.0 / 16.0, 10.0 / 16.0,
        12.0 / 16.0,  4.0 / 16.0, 14.0 / 16.0,  6.0 / 16.0,
         3.0 / 16.0, 11.0 / 16.0,  1.0 / 16.0,  9.0 / 16.0,
        15.0 / 16.0,  7.0 / 16.0, 13.0 / 16.0,  5.0 / 16.0
    };
    uint2 idx = px & 3u;
    return kBayer[idx.y * 4u + idx.x];
}

GBufferOut PSMain(MSOut input, bool isFrontFace : SV_IsFrontFace)
{
    // Alpha-dithered LOD crossfade: complementary patterns avoid holes during transitions
    if (input.xfadeAlpha < 0.999)
    {
        float dither = BayerDither4x4(uint2(input.svPos.xy));
        if (input.xfadeAlpha >= 0.0)
        {
            if (dither >= input.xfadeAlpha) discard;
        }
        else
        {
            float a = -input.xfadeAlpha;
            if (dither < (1.0 - a)) discard;
        }
    }

    uint albedoIdx = min(gTextureIndices.x, 255u);
    uint normalIdx = min(gTextureIndices.y, 255u);
    uint mrIdx     = min(gTextureIndices.z, 255u);

    float3 N = normalize(input.normal);
    if (!isFrontFace) N = -N;
    float3 V = normalize(gCameraPosAndTime.xyz - input.worldPos);

    // Hardware Meshlet Cluster & Continuous LOD Visualizers (DebugViewMode 13 / 14)
    if (gMeshletRange.w == 13u || gMeshletRange.w == 14u)
    {
        float3 vizCol;
        if (gMeshletRange.w == 13u)
        {
            float hue = frac(float(input.meshletId) * 0.61803398875 + 0.13);
            float sat = 0.72 + 0.22 * frac(float(input.meshletId) * 0.3719);
            float val = 0.76 + 0.22 * frac(float(input.meshletId) * 0.1931);
            vizCol = MeshletHsvToRgb(hue, sat, val);
        }
        else
        {
            vizCol = (input.lodLevel == 0u) ? float3(0.12, 0.88, 0.44)
                   : (input.lodLevel == 1u) ? float3(0.96, 0.72, 0.14)
                                            : float3(0.95, 0.24, 0.32);
        }

        GBufferOut dbg;
        dbg.albedoMetal = float4(vizCol, 0.0);
        dbg.normalRough = float4(N, 0.55);
        dbg.emissiveAo  = float4(0.0, 0.0, 0.0, 1.0);
        dbg.surfaceMeta = float4(0.0, 0.5, 0.0, 1.0 / 15.0);
        dbg.velocity    = float2(0.0, 0.0);
        return dbg;
    }

    float3 albedo;
    float metallic   = saturate(gPbrParams.x);
    float roughness  = clamp(gPbrParams.y, 0.04, 1.0);
    float ao         = saturate(gPbrParams.z);
    float clearcoat  = saturate(gClearcoatAndUvOffset.x);
    float ccRough    = clamp(gClearcoatAndUvOffset.y, 0.04, 1.0);
    float subsurface = saturate(gSpecialParams.x);

    if ((gTextureIndices.w & MAT_FLAG_TERRAIN_SPLAT) != 0u)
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
        EvaluateCobblestoneMS(wp.xz, cobbleCol, cobbleRough, cobbleGrad);

        float3 cliffCol = lerp(float3(0.19, 0.20, 0.23), float3(0.50, 0.47, 0.42), rockPattern);
        float  mossCrevice = smoothstep(0.32, 0.72, N.y) * smoothstep(0.42, 0.74, nMacro) * splat.b;
        cliffCol = lerp(cliffCol, float3(0.15, 0.29, 0.09), mossCrevice * 0.55);
        ao *= lerp(1.0, 0.72 + 0.28 * strata, splat.b);
        if ((gTextureIndices.w & MAT_FLAG_SHADING_TOON) != 0u)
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
        albedo    *= lerp(1.0, 0.56, saturate(wetness * 0.55 + pudMask * 0.65));
        roughness  = lerp(0.88 * splat.r + cobbleRough * splat.g + 0.90 * splat.b + 0.34 * splat.a, 0.16, shoreWet);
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
        N = normalize(mul(mapN, TBN) - EvaluateTerrainMicroNormalGradMS(wp, splat, input.viewDepth));
        if (pudMask > 0.02)
        {
            float2 rip = EvaluateRainRippleNormalMS(wp.xz, gCameraPosAndTime.w);
            float3 pudN = normalize(float3(rip.x * 0.55, 1.0, rip.y * 0.55));
            N = normalize(lerp(N, pudN, pudMask * 0.92));
        }
    }
    else
    {
        float2 uv = input.uv;
        float3x3 TBN = float3x3(normalize(input.tangent), normalize(input.bitangent), N);

        float effectivePom = (gHeroBrdfParams.w > 0.001) ? gHeroBrdfParams.w : (gWeatherParams.z * 0.028);
        float pomHeight = 1.0;
        if (effectivePom > 0.001 && gPbrParams.w > 0.20 && input.viewDepth < 28.0)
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

        if ((gTextureIndices.w & MAT_FLAG_SHADING_FOLIAGE) != 0u)
        {
            float3 wp = input.worldPos;
            float cluster = ValueNoise3D(wp * 3.8);
            float sprig   = ValueNoise3D(wp * 9.5 + float3(2.3, 5.1, 1.7));
            float petal   = ValueNoise3D(wp * 19.0);
            float dapple  = lerp(0.68, 1.24, saturate(cluster * 0.55 + sprig * 0.45));
            float sparkle = smoothstep(0.66, 0.92, petal) * 0.22;
            albedo = albedo * dapple + float3(sparkle, sparkle * 0.94, sparkle * 0.96) * saturate(N.y * 0.6 + 0.5);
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

        if (gWeatherParams.x > 0.01)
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
