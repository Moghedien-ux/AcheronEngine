// =====================================================================================
// Meshlet visibility-buffer pipeline (GPU-driven, mesh shaders):
//   MeshletAS  : one group per 32 meshlets of a visible instance; per-meshlet frustum,
//                normal-cone (backface) and two-phase Hi-Z occlusion culling, survivors
//                compacted into the payload
//   Two-phase occlusion (as in "GPU-Driven Rendering Pipelines", Haar & Aaltonen):
//     phase 1 draws the meshlets that were visible last frame, a Hi-Z pyramid is built
//     from that depth, phase 2 tests every meshlet against it, draws the newly visible ones
//     and records the visibility bits for the next frame.
//   HzbCopyCS / HzbReduceCS : min-depth (reversed-Z: farthest) pyramid
//   MeshletMS  : emits up to 64 vertices / 124 triangles per meshlet
//   MeshletPS  : writes (instance + 1, meshlet << 7 | triangle) into an RG32_UINT target
//   ResolveCS  : per pixel, rebuilds the triangle from the visibility buffer, computes
//                perspective-correct barycentrics with analytic derivatives and shades it
//                with Shading.hlsli (writes HDR colour, entity id and motion vectors)
// The instance list comes from the GPU culling pass (DispatchMesh ExecuteIndirect).
// =====================================================================================
#include "Shading.hlsli"
#include "CoarseShading.hlsli"
#include "Occlusion.hlsli"
#include "Impostor.hlsli"
#include "Grass.hlsli"
#include "Fur.hlsli"
#define FUR_CODE (SHADE_MODEL == 6 || (SHADE_MODEL < 0 && SHADE_RARE))
#define COAT_CODE (FUR_CODE || SHADE_MODEL == 4)    // T13.8: fur over skin
#if COAT_CODE
#include "FurCoat.hlsli"
#include "Hair.hlsli"
#include "FurShading.hlsli"
#endif

struct CullConstants
{
    float4 planes[kMaxViews * 6];
    uint viewCount;
    uint instanceCount;
    uint maxPerView;
    uint pad0;
    uint4 viewFlags[2];
};
ConstantBuffer<CullConstants> g_Cull : register(b1);

struct Payload
{
    uint instance;
    uint meshlets[32];
};

groupshared Payload s_Payload;
groupshared uint s_Count;
groupshared uint s_Tris;  // T10.3: triangles of the surviving meshlets (stats)
groupshared uint s_SwCount, s_SwTris, s_SwBase;  // T10.4: clusters sent to the software rasterizer

// push: [1] phase (0 = no occlusion, 1 = last frame's visible set, 2 = occlusion test)
//       [2] visibility bits UAV  [3] Hi-Z SRV  [4] Hi-Z mip count  [5] stats UAV
//       [6] T10.4 software-raster list UAV (kInvalidIndex = off)  [7] list capacity per phase
//       [8] largest triangle (px, float) sent to it, 0 = feature off  [9] render height
//       The qualifying triangles are counted (stats [10]) even while the list is off: the renderer
//       turns the software passes on only when there are enough of them.
//       [10] T16.7: 1 = the list holds two-sided materials, no normal cones
[numthreads(32, 1, 1)]
void MeshletAS(uint gtid : SV_GroupThreadID, uint gid : SV_GroupID)
{
    StructuredBuffer<Instance> instances = ResourceDescriptorHeap[g_View.instanceSrv];
    StructuredBuffer<MeshInfo> meshes    = ResourceDescriptorHeap[g_View.meshSrv];
    StructuredBuffer<Meshlet> meshlets   = ResourceDescriptorHeap[g_View.meshletSrv];

    // Bit 31 of the draw id: the instance-level phase-2 pass marks instances that phase 1
    // already processed, so their meshlets drawn there are not drawn twice.
    const uint drawWord = DrawId();
    const uint instanceId = drawWord & 0x7FFFFFFFu;
    const bool instanceInPhase1 = (drawWord >> 31) != 0;
    if (gtid == 0)
    {
        s_Count = 0;
        s_Tris = 0;
        s_SwCount = 0;
        s_SwTris = 0;
    }
    GroupMemoryBarrierWithGroupSync();

    const Instance inst = instances[instanceId];
    const MeshInfo mesh = meshes[inst.mesh];
    const uint local = gid * 32 + gtid;
    const MeshletList list = InstanceMeshlets(instanceId, mesh, false);
    const uint phase = PushU(1);
    const bool valid = local < list.count;
    const uint meshletIndex = valid ? ListMeshlet(list, local) : 0u;

    bool visible = valid;
    float3 center = 0.0;
    float radius = 0.0;
    uint triangles = 0;
    if (visible)
    {
        const Meshlet m = meshlets[meshletIndex];
        triangles = m.triangleCount;
        const float4 bounds = MeshletBounds(inst, mesh, m, meshletIndex);
        center = bounds.xyz;
        radius = bounds.w;
        [unroll]
        for (uint p = 0; p < 6; ++p)
        {
            const float4 pl = g_Cull.planes[p];
            if (dot(pl.xyz, center) + pl.w < -radius) visible = false;
        }
        if (visible && (g_View.meshletFlags & 1) != 0 && (inst.flags & 8u) == 0u && m.cone.w <= 1.0 && PushU(10) == 0u)
        {
            // Every triangle faces away from the camera -> skip the meshlet.
            const float3 axis = normalize(TransformNormal(inst, m.cone.xyz));
            const float3 d = center - g_View.cameraPos.xyz;
            if (dot(d, axis) >= m.cone.w * length(d) + radius) visible = false;
        }
    }

    if (phase != 0 && valid)
    {
        // Per (instance, meshlet) visibility bit; the instance's base bit is stored in normal[0].w.
        RWByteAddressBuffer bits = ResourceDescriptorHeap[PushU(2)];
        const uint bit = asuint(inst.normal[0].w) + ListBit(list, mesh, local, meshletIndex);
        const uint address = (bit >> 5) * 4, mask = 1u << (bit & 31);
        if (phase == 1)
        {
            visible = visible && (bits.Load(address) & mask) != 0;
        }
        else
        {
            Texture2D<float> hzb = ResourceDescriptorHeap[PushU(3)];
            const bool now = visible && !SphereOccluded(center, radius, hzb, PushU(4));
            uint old;
            if (now) bits.InterlockedOr(address, mask, old);
            else     bits.InterlockedAnd(address, ~mask, old);
            visible = now && !(instanceInPhase1 && (old & mask) != 0);  // phase 1 already drew it otherwise
        }
    }

    // T10.4: a cluster whose triangles project to about PushU(8) px or less goes to the software
    // rasterizer (SwRaster.hlsl). Estimated edge: projected sphere diameter / sqrt(triangles), with
    // the conservative radius r f / (d - r). Only clusters well in front of the camera (d > 2 r),
    // perspective views, and only while the list has room (else the mesh shader draws it).
    bool sw = false;
    uint swSlot = 0;
    if (visible && PushF(8) > 0.0 && (g_View.meshletFlags & 2u) == 0u)
    {
        const float d = length(center - g_View.cameraPos.xyz);
        if (d > 2.0 * radius)
        {
            const float focal = 0.5 * float(PushU(9)) * g_View.jitter.w;
            const float diameter = 2.0 * radius * focal / (d - radius);
            sw = diameter * rsqrt(float(max(triangles, 1u))) <= PushF(8);
        }
        if (sw)
        {
            InterlockedAdd(s_SwCount, 1, swSlot);
            InterlockedAdd(s_SwTris, triangles);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (gtid == 0 && s_SwCount > 0 && PushU(5) != kInvalidIndex)
    {
        RWByteAddressBuffer stats = ResourceDescriptorHeap[PushU(5)];
        stats.InterlockedAdd(10 * 4, s_SwTris);
        if (PushU(6) != kInvalidIndex)
        {
            uint base;
            stats.InterlockedAdd((phase == 2 ? 9 : 8) * 4, s_SwCount, base);
            s_SwBase = base;
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (sw && PushU(6) != kInvalidIndex)
    {
        const uint slot = s_SwBase + swSlot;
        if (slot < PushU(7))
        {
            RWByteAddressBuffer swList = ResourceDescriptorHeap[PushU(6)];
            swList.Store2(((phase == 2 ? PushU(7) : 0u) + slot) * 8, uint2(instanceId, meshletIndex));
            visible = false;  // drawn by SwRasterCS
        }
    }

    // Compact survivors (groupshared counter: independent of the hardware wave size).
    if (visible)
    {
        uint slot;
        InterlockedAdd(s_Count, 1, slot);
        InterlockedAdd(s_Tris, triangles);
        s_Payload.meshlets[slot] = meshletIndex;
    }
    if (gtid == 0) s_Payload.instance = instanceId;
    GroupMemoryBarrierWithGroupSync();
    if (gtid == 0 && s_Count > 0 && PushU(5) != kInvalidIndex)
    {
        RWByteAddressBuffer stats = ResourceDescriptorHeap[PushU(5)];
        stats.InterlockedAdd(min(phase, 2u) * 4, s_Count);
        stats.InterlockedAdd(16 + min(phase, 2u) * 4, s_Tris);  // T10.3: [4..6] triangles per phase
    }
    DispatchMesh(s_Count, 1, 1, s_Payload);
}

struct MSVertex
{
    float4 position : SV_Position;
};

struct MSPrimitive
{
    nointerpolation uint2 id : VISID;
};

[outputtopology("triangle")]
[numthreads(128, 1, 1)]
void MeshletMS(uint gtid : SV_GroupThreadID, uint gid : SV_GroupID, in payload Payload p,
               out vertices MSVertex verts[64], out indices uint3 tris[124], out primitives MSPrimitive prims[124])
{
    StructuredBuffer<Instance> instances  = ResourceDescriptorHeap[g_View.instanceSrv];
    StructuredBuffer<Meshlet> meshlets    = ResourceDescriptorHeap[g_View.meshletSrv];

    const uint meshletIndex = p.meshlets[gid];
    const Meshlet m = meshlets[meshletIndex];
    const Instance inst = instances[p.instance];
    const ClusterGeometry geo = OpenCluster(m, inst);
    SetMeshOutputCounts(m.vertexCount, m.triangleCount);

    if (gtid < m.vertexCount)
    {
        const Vertex v = ClusterVertex(geo, gtid);
        verts[gtid].position = mul(float4(TransformVertex(inst, v), 1.0), g_View.viewProj);
    }
    if (gtid < m.triangleCount)
    {
        const uint packed = ClusterTriangle(geo, gtid);
        tris[gtid] = uint3(packed & 0xFF, (packed >> 8) & 0xFF, (packed >> 16) & 0xFF);
        prims[gtid].id = uint2(p.instance + 1, (meshletIndex << 7) | gtid);
    }
}

uint2 MeshletPS(MSVertex v, MSPrimitive prim) : SV_Target0
{
    return prim.id;
}

// T10.6: a mesh that cross-fades into its impostor keeps the pixels the impostor leaves out.
uint2 MeshletFadePS(MSVertex v, MSPrimitive prim) : SV_Target0
{
    StructuredBuffer<Instance> instances = ResourceDescriptorHeap[g_View.instanceSrv];
    const float noise = ImpostorNoise(v.position.xy, 0.0);
    const Instance inst = instances[prim.id.x - 1];
    if (noise < InstanceImpostorFade(inst)) discard;
    if (NearFoliageInstance(inst) && noise >= NearFoliage(v.position.w)) discard;  // T16.2
    return prim.id;
}

// T16.7: the same list with cut-out materials in it. No face culling: a leaf shows both sides, everything else its front.
struct CutVertex
{
    float4 position : SV_Position;
    float2 uv       : TEXCOORD0;
};

[outputtopology("triangle")]
[numthreads(128, 1, 1)]
void MeshletCutMS(uint gtid : SV_GroupThreadID, uint gid : SV_GroupID, in payload Payload p,
                  out vertices CutVertex verts[64], out indices uint3 tris[124], out primitives MSPrimitive prims[124])
{
    StructuredBuffer<Instance> instances  = ResourceDescriptorHeap[g_View.instanceSrv];
    StructuredBuffer<Meshlet> meshlets    = ResourceDescriptorHeap[g_View.meshletSrv];

    const uint meshletIndex = p.meshlets[gid];
    const Meshlet m = meshlets[meshletIndex];
    const Instance inst = instances[p.instance];
    const ClusterGeometry geo = OpenCluster(m, inst);
    SetMeshOutputCounts(m.vertexCount, m.triangleCount);
    if (gtid < m.vertexCount)
    {
        const Vertex v = ClusterVertex(geo, gtid);
        verts[gtid].position = mul(float4(TransformVertex(inst, v), 1.0), g_View.viewProj);
        verts[gtid].uv = v.uv;
    }
    if (gtid < m.triangleCount)
    {
        const uint packed = ClusterTriangle(geo, gtid);
        tris[gtid] = uint3(packed & 0xFF, (packed >> 8) & 0xFF, (packed >> 16) & 0xFF);
        prims[gtid].id = uint2(p.instance + 1, (meshletIndex << 7) | gtid);
    }
}

uint2 MeshletCutPS(CutVertex v, bool front : SV_IsFrontFace, MSPrimitive prim) : SV_Target0
{
    const float2 dx = ddx(v.uv), dy = ddy(v.uv);
    StructuredBuffer<Instance> instances = ResourceDescriptorHeap[g_View.instanceSrv];
    StructuredBuffer<Material> materials = ResourceDescriptorHeap[g_View.materialSrv];
    const Instance inst = instances[prim.id.x - 1];
    const Material m = materials[inst.material];
    if ((m.flags & kMaterialCutout) == 0u && !front) discard;
    const float noise = ImpostorNoise(v.position.xy, 0.0);
    if (noise < InstanceImpostorFade(inst)) discard;
    if (NearFoliageInstance(inst) && noise >= NearFoliage(v.position.w)) discard;
    if (!CutoutSolid(m, v.uv, dx, dy)) discard;
    return prim.id;
}

// ---- Shadow cascades (meshlet path) ------------------------------------------------------
// push: [1] cascade index. Per-meshlet frustum culling against the cascade; both faces are
// rendered (no cone culling) to avoid light leaks through open or single-sided geometry.
[numthreads(32, 1, 1)]
void ShadowAS(uint gtid : SV_GroupThreadID, uint gid : SV_GroupID)
{
    StructuredBuffer<Instance> instances = ResourceDescriptorHeap[g_View.instanceSrv];
    StructuredBuffer<MeshInfo> meshes    = ResourceDescriptorHeap[g_View.meshSrv];
    StructuredBuffer<Meshlet> meshlets   = ResourceDescriptorHeap[g_View.meshletSrv];

    const uint instanceId = DrawId();
    if (gtid == 0) s_Count = 0;
    GroupMemoryBarrierWithGroupSync();

    const Instance inst = instances[instanceId];
    const MeshInfo mesh = meshes[inst.mesh];
    const uint local = gid * 32 + gtid;
    const MeshletList list = InstanceMeshlets(instanceId, mesh, true);
    const uint view = 1 + PushU(1);

    bool visible = local < list.count;
    const uint meshletIndex = visible ? ListMeshlet(list, local) : 0u;
    if (visible)
    {
        const Meshlet m = meshlets[meshletIndex];
        const float4 bounds = MeshletBounds(inst, mesh, m, meshletIndex);
        const float3 center = bounds.xyz;
        const float radius = bounds.w;
        [unroll]
        for (uint p = 0; p < 6; ++p)
        {
            const float4 pl = g_Cull.planes[view * 6 + p];
            if (dot(pl.xyz, center) + pl.w < -radius) visible = false;
        }
    }
    if (visible)
    {
        uint slot;
        InterlockedAdd(s_Count, 1, slot);
        s_Payload.meshlets[slot] = meshletIndex;
    }
    if (gtid == 0) s_Payload.instance = instanceId;
    GroupMemoryBarrierWithGroupSync();
    DispatchMesh(s_Count, 1, 1, s_Payload);
}

[outputtopology("triangle")]
[numthreads(128, 1, 1)]
void ShadowMS(uint gtid : SV_GroupThreadID, uint gid : SV_GroupID, in payload Payload p,
              out vertices MSVertex verts[64], out indices uint3 tris[124])
{
    StructuredBuffer<Instance> instances  = ResourceDescriptorHeap[g_View.instanceSrv];
    StructuredBuffer<Meshlet> meshlets    = ResourceDescriptorHeap[g_View.meshletSrv];

    const Meshlet m = meshlets[p.meshlets[gid]];
    const Instance inst = instances[p.instance];
    const ClusterGeometry geo = OpenCluster(m, inst);
    SetMeshOutputCounts(m.vertexCount, m.triangleCount);
    if (gtid < m.vertexCount)
    {
        const Vertex v = ClusterVertex(geo, gtid);
        verts[gtid].position = mul(float4(TransformVertex(inst, v), 1.0), g_View.cascadeViewProj[PushU(1)]);
    }
    if (gtid < m.triangleCount)
    {
        const uint packed = ClusterTriangle(geo, gtid);
        tris[gtid] = uint3(packed & 0xFF, (packed >> 8) & 0xFF, (packed >> 16) & 0xFF);
    }
}

// T16.7: the cascades of a scene with cut-out materials.
struct CutShadowVertex
{
    float4 position : SV_Position;
    float2 uv       : TEXCOORD0;
    nointerpolation uint material : MATERIAL;
};

[outputtopology("triangle")]
[numthreads(128, 1, 1)]
void ShadowCutMS(uint gtid : SV_GroupThreadID, uint gid : SV_GroupID, in payload Payload p,
                 out vertices CutShadowVertex verts[64], out indices uint3 tris[124])
{
    StructuredBuffer<Instance> instances  = ResourceDescriptorHeap[g_View.instanceSrv];
    StructuredBuffer<Meshlet> meshlets    = ResourceDescriptorHeap[g_View.meshletSrv];

    const Meshlet m = meshlets[p.meshlets[gid]];
    const Instance inst = instances[p.instance];
    const ClusterGeometry geo = OpenCluster(m, inst);
    SetMeshOutputCounts(m.vertexCount, m.triangleCount);
    if (gtid < m.vertexCount)
    {
        const Vertex v = ClusterVertex(geo, gtid);
        verts[gtid].position = mul(float4(TransformVertex(inst, v), 1.0), g_View.cascadeViewProj[PushU(1)]);
        verts[gtid].uv = v.uv;
        verts[gtid].material = inst.material;
    }
    if (gtid < m.triangleCount)
    {
        const uint packed = ClusterTriangle(geo, gtid);
        tris[gtid] = uint3(packed & 0xFF, (packed >> 8) & 0xFF, (packed >> 16) & 0xFF);
    }
}

void ShadowCutPS(CutShadowVertex v)
{
    StructuredBuffer<Material> materials = ResourceDescriptorHeap[g_View.materialSrv];
    if (!CutoutSolid(materials[v.material], v.uv, ddx(v.uv), ddy(v.uv))) discard;
}

// ---- Material resolve ------------------------------------------------------------------
struct Barycentrics
{
    float3 lambda;
    float3 ddx;
    float3 ddy;
};

// Perspective-correct barycentrics and their screen-space derivatives for a pixel, from the
// clip-space positions of the triangle (after "Visibility Buffer Rendering", Schied et al.).
Barycentrics ComputeBarycentrics(float4 p0, float4 p1, float4 p2, float2 pixelNdc, float2 size)
{
    Barycentrics b;
    const float3 invW = rcp(float3(p0.w, p1.w, p2.w));
    const float2 n0 = p0.xy * invW.x, n1 = p1.xy * invW.y, n2 = p2.xy * invW.z;
    const float invDet = rcp(determinant(float2x2(n2 - n1, n0 - n1)));
    float3 ddxv = float3(n1.y - n2.y, n2.y - n0.y, n0.y - n1.y) * invDet * invW;
    float3 ddyv = float3(n2.x - n1.x, n0.x - n2.x, n1.x - n0.x) * invDet * invW;
    float ddxSum = dot(ddxv, 1.0), ddySum = dot(ddyv, 1.0);

    const float2 delta = pixelNdc - n0;
    const float interpInvW = invW.x + delta.x * ddxSum + delta.y * ddySum;
    const float interpW = rcp(interpInvW);
    b.lambda.x = interpW * (invW.x + delta.x * ddxv.x + delta.y * ddyv.x);
    b.lambda.y = interpW * (delta.x * ddxv.y + delta.y * ddyv.y);
    b.lambda.z = interpW * (delta.x * ddxv.z + delta.y * ddyv.z);

    // Convert NDC derivatives to per-pixel (y flips between NDC and pixels).
    ddxv *= 2.0 / size.x;
    ddyv *= -2.0 / size.y;
    ddxSum *= 2.0 / size.x;
    ddySum *= -2.0 / size.y;
    const float wx = rcp(interpInvW + ddxSum), wy = rcp(interpInvW + ddySum);
    b.ddx = wx * (b.lambda * interpInvW + ddxv) - b.lambda;
    b.ddy = wy * (b.lambda * interpInvW + ddyv) - b.lambda;
    return b;
}

// Rebuilds the pixel's triangle from the visibility buffer and shades it. With
// `uniformMaterial` (material-binned shading) the material index is wave-uniform, so the
// material and its texture descriptors are fetched once per wave.
#if COAT_CODE
// T13.3: a pixel of hair goes to the targets of the resolve.
void WriteFur(uint2 xy, float3 shown, uint entityId, float2 moved, float3 normal, float w)
{
    RWTexture2D<float4> outColor = ResourceDescriptorHeap[PushU(2)];
    RWTexture2D<uint> outIds     = ResourceDescriptorHeap[PushU(3)];
    RWTexture2D<float2> outVel   = ResourceDescriptorHeap[PushU(4)];
    outColor[xy] = float4(shown, 1.0);
    outIds[xy]   = entityId;
    outVel[xy]   = moved;
    if (g_View.sssMaskUav != kInvalidIndex)
    {
        RWTexture2D<float4> mask = ResourceDescriptorHeap[g_View.sssMaskUav];
        mask[xy] = 0.0;
    }
    // The passes after the resolve have nothing to add: no traced reflection, no light from ReSTIR (black metal).
    if (g_View.reflSurfaceUav != kInvalidIndex)
    {
        RWTexture2D<uint2> outRefl = ResourceDescriptorHeap[g_View.reflSurfaceUav];
        RWTexture2D<float3> outFactor = ResourceDescriptorHeap[g_View.reflFactorUav];
        outRefl[xy]   = RfPackSurface(normal, 1.0, w, false);
        outFactor[xy] = 0.0;
    }
    if (g_View.restirSurfaceUav != kInvalidIndex)
    {
        RWTexture2D<uint2> outSurface = ResourceDescriptorHeap[g_View.restirSurfaceUav];
        RWTexture2D<float4> outAlbedo = ResourceDescriptorHeap[g_View.restirAlbedoUav];
        outSurface[xy] = uint2(RsPackNormal(normal), RsPackFace(normal, 1.0));
        outAlbedo[xy]  = float4(0.0, 0.0, 0.0, 1.0);
    }
}
float3 FurShown(FurView f, FurCurve curve, float t, float3 p, float3 color, float3 lit, float2 moved, uint strand)
{
    uint level;
    switch (g_View.debugMode)     // as in Shading.hlsli
    {
        case 1: return color;
        case 2: return FurTangent(curve, t) * 0.5 + 0.5;
        case 3: return f.roughness;
        case 4: return 0.0;
        case 6: return SunShadow(p + curve.normal * 0.006, curve.normal, level) * exp(-FurOnWay(f, p, g_View.sunDirection.xyz, curve.normal, 0.35, 8u, 0.5));
        case 8: return float3(abs(moved * g_View.viewport * 0.1), 0.0);
        case 9: return HashColor(strand / kFurChunk) * (0.4 + 0.6 * t);
        default: return lit;
    }
}
#endif

void ResolvePixel(uint2 xy, bool uniformMaterial, Texture2D<uint2> vis, RWTexture2D<float4> outColor, RWTexture2D<uint> outIds,
                  RWTexture2D<float2> outVel)
{
    const float2 size = g_View.viewport;
    const uint2 v = vis.Load(int3(xy, 0));
    const float2 pixel = float2(xy) + 0.5;
    const float2 ndc = float2(pixel.x / size.x * 2.0 - 1.0, 1.0 - pixel.y / size.y * 2.0);

    if (v.x == 0)
    {
        // Sky (same as SkyPS in Post.hlsl)
        const float4 p = mul(float4(ndc, 1.0, 1.0), g_View.invViewProj);
        const float3 dir = ((g_View.meshletFlags & 2u) != 0u) ? g_View.cameraForward.xyz : normalize(p.xyz / p.w - g_View.cameraPos.xyz);
        float3 c = SkyColor(dir);
        const float horizonFog = exp(-max(dir.y, 0.0) * 6.0) * saturate(g_View.groundColor.w * 400.0);
        c = lerp(c, g_View.fogColor.rgb * g_View.skyZenith.w, horizonFog * 0.6);
        const float3 far = (((g_View.meshletFlags & 2u) != 0u) ? (p.xyz / p.w) : g_View.cameraPos.xyz) + dir * 10000.0;
        const float4 cur = mul(float4(far, 1.0), g_View.viewProjNoJitter);
        const float4 prev = mul(float4(far, 1.0), g_View.prevViewProj);
        WRITE_PIXEL(outColor, xy, (float4(c, 1.0)));
        WRITE_PIXEL(outIds, xy, (0));
        WRITE_PIXEL(outVel, xy, ((prev.xy / prev.w - cur.xy / cur.w) * float2(0.5, -0.5)));
        if (g_View.sssMaskUav != kInvalidIndex)
        {
            RWTexture2D<float4> outSssMask = ResourceDescriptorHeap[g_View.sssMaskUav];
            WRITE_PIXEL(outSssMask, xy, (float4(0.0, 0.0, 0.0, 0.0)));
        }
        return;
    }

#if FUR_CODE
    [branch]
    if (IsFur(v))
    {
        // T13.3: the strand as the raster drew it, at the place along it that was nearest here.
        const FurView f = LoadFur(FurOfVis(v.y));
        StructuredBuffer<FurDrawn> furDrawn = ResourceDescriptorHeap[g_View.grassSrv.w];
        const FurDrawn fd = furDrawn[DrawnOfVis(v.y)];
        const uint strand = fd.strand;
        FurCurve bent;
        float3 rootMoved;
        const FurCurve curve = UnpackFurDrawn(fd, bent, rootMoved);
        const float t = (float(v.y & 127u) + 0.5) / 128.0;
        const float3 p = FurAt(curve, t);
        // Last frame: moved with its root; the tip also with the wind.
        float3 before = p + rootMoved + (f.prevWind - f.wind) * (0.03 * t * t);
        before += FurAt(bent, t) - p;   // T13.4: and with the guides around it (the same curve without simulation)
        const float4 cur = mul(float4(p, 1.0), g_View.viewProjNoJitter), prev = mul(float4(before, 1.0), g_View.prevViewProj);
        // Darker roots, brighter ends, and no two strands alike.
        const float3 color = min(FurColor(fd.look) * f.tint * lerp(0.62, 1.18, smoothstep(0.05, 0.95, t)), 0.92);
        const float3 lit = ShadeFur(f, curve, t, p, pixel, color, strand);
        const float2 moved = (prev.xy / max(prev.w, 1e-5) - cur.xy / cur.w) * float2(0.5, -0.5);
        WriteFur(xy, FurShown(f, curve, t, p, color, lit, moved, strand), f.entityId, moved, curve.normal, cur.w);
        return;
    }
#endif
    SurfaceInput s;
    s.toRest = 0.0;
    uint entityId;
    s.pixel     = pixel;
    s.frontFace = true;  // back faces are culled by the rasterizer
    s.terrain   = false;
    s.terrainSplat = 0.0;
    s.footprint = 0.0;
    s.terrainDdx = s.terrainDdy = 0.0;
    s.normalDdx = s.normalDdy = 0.0;  // T17.2: geometric specular AA needs the normal's screen derivatives
    float4 curClip;
    [branch]
    if (IsImpostor(v))
    {
        // T10.6: base colour, roughness and normal come from the impostor atlases.
        const ImpostorSurface im = ResolveImpostor(v, ndc);
        s.worldPos  = im.worldPos;
        s.normal    = im.normal;
        s.tangent   = float4(1, 0, 0, 1);
        s.uv = s.uvDdx = s.uvDdy = 0.0;
        curClip     = mul(float4(im.worldPos, 1.0), g_View.viewProjNoJitter);
        const float4 prevClip = mul(float4(im.prevWorldPos, 1.0), g_View.prevViewProj);
        s.velocity  = (prevClip.xy / max(prevClip.w, 1e-5) - curClip.xy / curClip.w) * float2(0.5, -0.5);
        s.material  = im.material;
        s.debugId   = v.x;
        s.lod       = 15u;
        s.faceNormal = dot(im.normal, g_View.cameraPos.xyz - im.worldPos) < 0.0 ? -im.normal : im.normal;
        s.instFlags = 0u;
        s.baked     = true;
        s.bakedColor = float4(im.color, im.roughness);
        s.bakedMetallic = im.metallic;
        entityId    = im.entityId;
    }
    else if (IsGrass(v))
    {
        // T11.4: the blade again from its place in the list.
        const GrassView g = LoadGrass(g_View.grassSrv.x);
        StructuredBuffer<GrassItem> items = ResourceDescriptorHeap[g.listSrv];
        const GrassItem item = items[(v.y >> 12) & 0x7FFFFu];
        GrassBlade blade, before;
        MakeGrassBlade(g, item, (v.y >> 4) & 255u, g.time, blade);
        const uint3 tri = GrassTriangle(v.y & 15u);
        float2 uva, uvb, uvc;
        const float3 wa = GrassVertex(blade, tri.x, uva), wb = GrassVertex(blade, tri.y, uvb), wc = GrassVertex(blade, tri.z, uvc);
        const Barycentrics bc = ComputeBarycentrics(mul(float4(wa, 1.0), g_View.viewProj), mul(float4(wb, 1.0), g_View.viewProj),
                                                    mul(float4(wc, 1.0), g_View.viewProj), ndc, size);
        s.worldPos = wa * bc.lambda.x + wb * bc.lambda.y + wc * bc.lambda.z;
        const float2 along = uva * bc.lambda.x + uvb * bc.lambda.y + uvc * bc.lambda.z;
        const float t = saturate(along.y);
        float3 prevPos = s.worldPos;
        if (MakeGrassBlade(g, item, (v.y >> 4) & 255u, g.prevTime, before)) prevPos += GrassCurve(before, t) - GrassCurve(blade, t);

        // Rounded across, facing the viewer; far blades take the ground's normal, a single one would only flicker.
        const float3 toCam = g_View.cameraPos.xyz - s.worldPos;
        const float dist = length(toCam);
        const float3 tangent = normalize(lerp(blade.control - blade.root, blade.tip - blade.control, t) + float3(0, 1e-4, 0));
        const float3 side = float3(blade.side.x, 0.0, blade.side.y);
        float3 n = normalize(cross(side, tangent));
        if (dot(n, toCam) < 0.0) n = -n;
        const float4 ground = GrassGround(g, blade.root.xz);
        const float2 gn = ground.xy * 2.0 - 1.0;
        const float3 up = float3(gn.x, sqrt(max(1.0 - dot(gn, gn), 1e-3)), gn.y);
        s.faceNormal = n;
        const float upright = lerp(0.35, 0.85, saturate(dist / 40.0));
        s.normal   = normalize(lerp(normalize(n + side * (along.x * 0.55)), up, upright));
        s.tangent  = float4(tangent, 1.0);
        s.uv = s.uvDdx = s.uvDdy = 0.0;
        curClip    = mul(float4(s.worldPos, 1.0), g_View.viewProjNoJitter);
        const float4 prevClip = mul(float4(prevPos, 1.0), g_View.prevViewProj);
        s.velocity = (prevClip.xy / max(prevClip.w, 1e-5) - curClip.xy / curClip.w) * float2(0.5, -0.5);

        // Further away a blade takes the colour of the ground it stands on, so the grass ends without an edge.
        float3 root = g.baseColor, tip = g.tipColor * (0.8 + 0.4 * blade.tint);
        tip = lerp(tip, float3(0.38, 0.33, 0.14), 0.55 * blade.dryness * blade.dryness);
        TerrainVtSample below;
        const float foot = max(dist * g.pixel * 4.0, 0.02);
        if (TerrainVtActive() && SampleTerrainVt(float3(blade.root.x, blade.root.y, blade.root.z), float2(foot, 0.0), float2(0.0, foot), false, below))
        {
            const float far = smoothstep(0.12, 0.8, dist / g.reach);
            root = lerp(root, below.albedo * lerp(0.6, 0.9, far), lerp(0.6, 1.0, far));
            tip  = lerp(tip, below.albedo * lerp(1.25, 1.0, far) * (0.85 + 0.3 * blade.tint), lerp(0.3, 0.95, far));
        }
        // The foliage model sends part of the light through the blade. In a meadow the blades behind it send that light back,
        // which a single blade does not show: without this, grass seen from afar is half as bright as the ground around it.
        StructuredBuffer<Material> grassMaterials = ResourceDescriptorHeap[g_View.materialSrv];
        const float through = 0.5 * saturate(grassMaterials[g.material].subsurfaceRadius);
        const float3 colour = min(lerp(root, tip, smoothstep(0.0, 0.9, t)) * lerp(1.0, 1.15 / (1.0 - through), upright), 0.9);
        s.material  = g.material;
        s.debugId   = v.y >> 12;
        s.lod       = item.info & 15u;
        s.instFlags = 0x80000000u;  // a reflection on a blade is a glint of sky, not worth a ray
        s.baked     = true;
        s.bakedColor = float4(colour, lerp(g.roughness, max(g.roughness, 0.95), smoothstep(5.0, 40.0, dist)));
        s.bakedMetallic = 0.0;
        entityId    = g.entityId;
    }
    else if (IsTerrain(v))
    {
        // T11.1: the triangle again, then normal and layers from the streamed tiles.
        const TerrainView t = LoadTerrain();
        StructuredBuffer<TerrainSlot> slots = ResourceDescriptorHeap[t.slotSrv];
        float3 wa, wb, wc;
        int2 qa, qb, qc;
        uint level = 0u;
        if ((v.y & kDeformVis) != 0u)  // T11.6: a stepped-on quad
        {
            const DeformView dv = LoadDeform(t);
            const int2 g = DeformTile(dv, uint2(v.y & 127u, (v.y >> 7) & 127u));
            const uint slot = TerrainPage(t, 0u, g >> 8);
            DeformTriangle((v.y >> 14) & 511u, qa, qb, qc);
            wa = DeformVertex(t, dv, slot, g, qa);
            wb = DeformVertex(t, dv, slot, g, qb);
            wc = DeformVertex(t, dv, slot, g, qc);
        }
        else
        {
            const uint slot = (v.y >> 17) & 255u;
            const TerrainSlot ts = slots[slot];
            const int2 origin = TerrainPatchOrigin((v.y >> 7) & 1023u);
            TerrainTriangle(v.y & 127u, qa, qb, qc);
            wa = TerrainVertex(t, ts, slot, origin + qa);
            wb = TerrainVertex(t, ts, slot, origin + qb);
            wc = TerrainVertex(t, ts, slot, origin + qc);
            level = ts.level;
        }
        const Barycentrics bc = ComputeBarycentrics(mul(float4(wa, 1.0), g_View.viewProj), mul(float4(wb, 1.0), g_View.viewProj),
                                                    mul(float4(wc, 1.0), g_View.viewProj), ndc, size);
        s.worldPos  = wa * bc.lambda.x + wb * bc.lambda.y + wc * bc.lambda.z;
        const TerrainSurface surface = TerrainSurfaceAt(t, s.worldPos);
        s.normal    = surface.normal;
        s.tangent   = float4(1, 0, 0, 1);
        s.uv = s.uvDdx = s.uvDdy = 0.0;
        curClip     = mul(float4(s.worldPos, 1.0), g_View.viewProjNoJitter);
        const float4 prevClip = mul(float4(s.worldPos, 1.0), g_View.prevViewProj);
        s.velocity  = (prevClip.xy / max(prevClip.w, 1e-5) - curClip.xy / curClip.w) * float2(0.5, -0.5);
        s.material  = t.material;
        s.debugId   = v.y >> 7;
        s.lod       = level;
        s.faceNormal = normalize(cross(wb - wa, wc - wa));
        if (dot(s.faceNormal, g_View.cameraPos.xyz - s.worldPos) < 0.0) s.faceNormal = -s.faceNormal;
        s.instFlags = 0u;
        s.baked     = false;
        s.bakedColor = 0.0;
        s.bakedMetallic = 0.0;
        s.terrain   = true;
        s.terrainSplat = surface.splat;
        const float3 dx = wa * bc.ddx.x + wb * bc.ddx.y + wc * bc.ddx.z, dy = wa * bc.ddy.x + wb * bc.ddy.y + wc * bc.ddy.z;
        s.footprint = sqrt(max(length(dx) * length(dy), 1e-8));
        s.terrainDdx = dx.xz;
        s.terrainDdy = dy.xz;
        entityId    = t.entityId;
    }
    else
    {
    StructuredBuffer<Instance> instances = ResourceDescriptorHeap[g_View.instanceSrv];
    StructuredBuffer<Meshlet> meshlets   = ResourceDescriptorHeap[g_View.meshletSrv];

    const Instance inst = instances[v.x - 1];
    const uint meshletIndex = v.y >> 7;
    const Meshlet m = meshlets[meshletIndex];
    const ClusterGeometry geo = OpenCluster(m, inst);
    const uint packed = ClusterTriangle(geo, v.y & 127);
    const Vertex a = ClusterVertex(geo, packed & 0xFF);
    const Vertex b = ClusterVertex(geo, (packed >> 8) & 0xFF);
    const Vertex c = ClusterVertex(geo, (packed >> 16) & 0xFF);

    float3 wa, wb, wc;
    float3x3 parts;
    TransformTriangle(inst, a, b, c, wa, wb, wc, parts);
    const Barycentrics bc = ComputeBarycentrics(mul(float4(wa, 1.0), g_View.viewProj), mul(float4(wb, 1.0), g_View.viewProj),
                                                mul(float4(wc, 1.0), g_View.viewProj), ndc, size);
    const float3 l = bc.lambda;

    s.worldPos  = wa * l.x + wb * l.y + wc * l.z;
    if ((inst.flags & 4u) != 0u && (g_View.vsmFlags & 1u) != 0u) s.toRest = InstancePoint(inst.world, a.position * l.x + b.position * l.y + c.position * l.z) - s.worldPos;
    s.normal    = TransformNormal(inst, a.normal * l.x + b.normal * l.y + c.normal * l.z);
    // T17.2: the normal's screen-space derivative, analytically from the barycentric ones.
    if ((g_View.meshletFlags & kMeshletFlagSpecularAa) != 0u)
    {
        s.normalDdx = TransformNormal(inst, a.normal * bc.ddx.x + b.normal * bc.ddx.y + c.normal * bc.ddx.z);
        s.normalDdy = TransformNormal(inst, a.normal * bc.ddy.x + b.normal * bc.ddy.y + c.normal * bc.ddy.z);
    }
    s.tangent   = float4(TransformDir(inst, a.tangent.xyz * l.x + b.tangent.xyz * l.y + c.tangent.xyz * l.z), a.tangent.w);
    s.uv        = a.uv * l.x + b.uv * l.y + c.uv * l.z;
    s.uvDdx     = a.uv * bc.ddx.x + b.uv * bc.ddx.y + c.uv * bc.ddx.z;
    s.uvDdy     = a.uv * bc.ddy.x + b.uv * bc.ddy.y + c.uv * bc.ddy.z;
    curClip     = mul(float4(s.worldPos, 1.0), g_View.viewProjNoJitter);
    Vertex a0 = a, b0 = b, c0 = c;
    ClusterPrevPose(geo, inst, packed, a0, b0, c0);
    const float4 prevClip = mul(float4(TransformPrevTriangle(inst, a0, b0, c0, l, parts), 1.0), g_View.prevViewProj);
    s.velocity  = (prevClip.xy / max(prevClip.w, 1e-5) - curClip.xy / curClip.w) * float2(0.5, -0.5);
    s.material  = inst.material;
    s.debugId   = meshletIndex;
    s.lod       = (inst.flags >> 4) & 15u;
    if (SHADE_DEBUG && g_View.debugMode == 11u && g_View.clusterLod.z != kInvalidIndex)
    {
        // T10.3: a cut meshlet shows its hierarchy level
        StructuredBuffer<MeshInfo> meshInfos = ResourceDescriptorHeap[g_View.meshSrv];
        const MeshInfo mi = meshInfos[inst.mesh];
        if (mi.dag.y != 0u && meshletIndex >= mi.dag.w)
        {
            StructuredBuffer<DagCluster> dagClusters = ResourceDescriptorHeap[g_View.clusterLod.z];
            s.lod = dagClusters[mi.dag.z + meshletIndex - mi.dag.w].level;
        }
    }
    s.faceNormal = normalize(cross(wb - wa, wc - wa));
    if (dot(s.faceNormal, g_View.cameraPos.xyz - s.worldPos) < 0.0) s.faceNormal = -s.faceNormal;
    StructuredBuffer<Material> cutMaterials = ResourceDescriptorHeap[g_View.materialSrv];
    if ((cutMaterials[inst.material].flags & kMaterialCutout) != 0u) s.frontFace = dot(s.normal, s.faceNormal) >= 0.0;  // T16.7: the back of a leaf
    s.instFlags = inst.flags;
#if COAT_CODE
    // T13.8: fur without strands.
    const uint coat = CoatOf(inst);
    [branch] if (coat != 0u)
    {
        const FurView f = LoadFur(kFurCoats + coat - 1u);
        StructuredBuffer<uint> list = ResourceDescriptorHeap[g_View.meshletVertexSrv];
        StructuredBuffer<MeshInfo> meshInfos = ResourceDescriptorHeap[g_View.meshSrv];
        const uint3 rest = uint3(list[geo.vertexBase + (packed & 0xFF)], list[geo.vertexBase + ((packed >> 8) & 0xFF)], list[geo.vertexBase + ((packed >> 16) & 0xFF)]);
        float3 lit, color;
        FurCurve curve;
        float along;
        [branch] if (f.density > 0.0 && ShadeCoat(f, rest - meshInfos[inst.mesh].baseVertex, rest, l, s.worldPos, normalize(s.normal), s.tangent.xyz, pixel, v.y, lit, color, curve, along))
        {
            WriteFur(xy, FurShown(f, curve, along, s.worldPos, color, lit, s.velocity, 0u), inst.entityId, s.velocity, curve.normal, curClip.w);
            return;
        }
        s.material = f.material;     // the skin below, where the instance is sorted to the fur
    }
#endif
    [branch]
    if (SHADE_UNDERFUR && (inst.flags & kInstanceFur) != 0u)
    {
        // T13.3: skin under fur gets the light that finds its way through.
        for (uint i = 0u; i < g_View.grassSrv.z; ++i)
        {
            const FurView f = LoadFur(i);
            if (f.instance == v.x - 1u) s_FurCover = exp(-1.3 * FurBetween(f, s.worldPos, normalize(s.normal), 0.10, 4u, 0.5));
        }
    }
    s.baked     = false;
    s.bakedColor = 0.0;
    s.bakedMetallic = 0.0;
    entityId    = inst.entityId;
    }
#if !FUR_CODE     // T13.8: skins of several kinds below coats
    if (uniformMaterial) s.material = WaveReadLaneFirst(s.material);
#endif

    float3 sssDiffIrr, sssAlbedo;
    float4 sssMask;
    const float3 shaded = ShadeSurfaceEx(s, sssDiffIrr, sssMask, sssAlbedo);
    WRITE_PIXEL(outColor, xy, (float4(shaded, 1.0)));
    WRITE_PIXEL(outIds, xy, (entityId));
    WRITE_PIXEL(outVel, xy, (s.velocity));
    if (g_View.sssMaskUav != kInvalidIndex)
    {
        RWTexture2D<float4> outSssMask = ResourceDescriptorHeap[g_View.sssMaskUav];
        WRITE_PIXEL(outSssMask, xy, (sssMask));
        if (sssMask.a > 0.0)
        {
            RWTexture2D<float4> outSssDiff   = ResourceDescriptorHeap[g_View.sssDiffuseUav];
            RWTexture2D<float4> outSssAlbedo = ResourceDescriptorHeap[g_View.sssAlbedoUav];
            WRITE_PIXEL(outSssDiff, xy, (float4(sssDiffIrr, curClip.w)));  // a = linear view depth for the SSS taps
            WRITE_PIXEL(outSssAlbedo, xy, (float4(sssAlbedo, 1.0)));
        }
    }
}

// push: [1] visibility SRV  [2] colour UAV  [3] entity-id UAV  [4] velocity UAV  [5] tile list SRV (T15.4, CoarseShading.hlsl; kInvalidIndex = the whole screen)
//       [6] place of the first quarter-rate tile in it
[numthreads(8, 8, 1)]
void ResolveCS(uint3 id : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID, uint gi : SV_GroupIndex)
{
#if COARSE_SHADING
    // Four tiles share a group, so that its 64 threads all have work: 16 blocks of 2x2 pixels each.
    ByteAddressBuffer list = ResourceDescriptorHeap[PushU(5)];
    const uint at = gid.x * 4u + (gi >> 4);
    if (at >= list.Load(0)) return;
    const uint tile = list.Load((PushU(6) + at) * 4u);
    // Another pixel of the block every frame; the temporal upscaler puts them together.
    const uint turn = g_View.frameIndex & 3u;
    const uint2 pixel = uint2(turn == 1u || turn == 2u, turn == 1u || turn == 3u);
    id.xy = uint2(tile & 0xFFFFu, tile >> 16) * 8u + uint2(gi & 3u, (gi >> 2) & 3u) * 2u + pixel;
#else
    if (PushU(5) != kInvalidIndex)
    {
        ByteAddressBuffer list = ResourceDescriptorHeap[PushU(5)];
        const uint tile = list.Load((4u + gid.x) * 4u);
        id.xy = uint2(tile & 0xFFFFu, tile >> 16) * 8u + tid.xy;
    }
#endif
    if (any(float2(id.xy) >= g_View.viewport)) return;
    Texture2D<uint2> vis         = ResourceDescriptorHeap[PushU(1)];
    RWTexture2D<float4> outColor = ResourceDescriptorHeap[PushU(2)];
    RWTexture2D<uint> outIds     = ResourceDescriptorHeap[PushU(3)];
    RWTexture2D<float2> outVel   = ResourceDescriptorHeap[PushU(4)];
    ResolvePixel(id.xy, false, vis, outColor, outIds, outVel);
}

// =====================================================================================
// Material binning (deferred material shading in coherent per-material batches)
// T8.6: bins are tile-granular. A list entry is one (8x8 tile, bin) pair, so the scatter writes
// one 12-byte entry per distinct material in a tile instead of one dword per pixel, and the shade group reads
// its pixels straight from the tile (2D-coherent, no per-pixel list load).
//   MaterialClassifyCS : sky pixels are shaded directly; every tile appends one entry per
//                        bin it touches (bins of one shader permutation are adjacent)
//   MaterialBinPrefix  : (last classify group) groups per bin = tile count, exclusive prefix
//                        sum, the scatter dispatch and one DispatchIndirect argument per permutation
//   MaterialScatterCS  : reorders the unsorted (tile, 64-bit pixel mask) entries by bin
//   MaterialShadeCS    : one 8x8 group per (tile, bin); pixels outside the mask early-out.
//                        Compiled per permutation (SHADE_TEXTURES=0 skips all texture work)
// =====================================================================================
uint MaterialBinOf(uint2 v)
{
    StructuredBuffer<Instance> instances = ResourceDescriptorHeap[g_View.instanceSrv];
    // T19.1: with the top bit set, bin 0 holds all simple materials and bin 1 those of them that lie under fur.
    const bool grouped = (PushU(6) >> 31) != 0u;
    StructuredBuffer<uint> binOf = ResourceDescriptorHeap[PushU(6) & 0x7FFFFFFFu];
    if (IsTerrain(v)) return binOf[LoadTerrain().material];
    if (IsGrass(v)) return binOf[LoadGrass(g_View.grassSrv.x).material];
    if (IsFur(v)) return binOf[LoadFur(FurOfVis(v.y)).material];
    if (IsImpostor(v)) return binOf[LoadImpostor((v.x & kImpostorDynamic) | ((v.x & ~kImpostorDynamic) - 1u)).group.material];
    const Instance inst = instances[v.x - 1];
    const uint bin = binOf[inst.material];
    return grouped && bin == 0u && (inst.flags & kInstanceFur) != 0u ? 1u : bin;
}

groupshared uint s_First, s_Other;

// T15.4 push: [1] visibility SRV  [2] depth SRV  [3] contrast SRV  [4] dispatch arguments UAV (raw, 2 x 3 dwords)
//       [5] list UAV (raw: 4 dwords header, [0] = quarter-rate tiles; full-rate tiles; quarter-rate tiles; one flag per tile)
//       [6] material -> bin SRV (see MaterialBinOf; kInvalidIndex = no binning: this pass lists the full-rate tiles too)
//       [7] allowed contrast  [8] stats UAV (kInvalidIndex = none)  [9] tiles of the picture  [10] first bin that is always shaded in full
[numthreads(8, 8, 1)]
void ShadingTilesCS(uint3 id : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
    Texture2D<uint2> vis = ResourceDescriptorHeap[PushU(1)];
    const uint2 size = uint2(g_View.viewport);
    const uint2 v = all(id.xy < size) ? vis.Load(int3(id.xy, 0)) : 0u;
    if (gi == 0) { s_First = v.x; s_Other = 0; }
    GroupMemoryBarrierWithGroupSync();
    if (WaveActiveAnyTrue(v.x != s_First) && WaveIsFirstLane()) InterlockedOr(s_Other, 1u);
    GroupMemoryBarrierWithGroupSync();
    if (gi != 0) return;

    bool coarse = false;
    // One object only: ids, motion and depth of a pixel must fit its neighbours too. Grass and strands never do, the sky is cheap.
    if (s_Other == 0u && v.x != 0u && !IsGrass(v) && !IsFur(v) && all((gid.xy + 1u) * 8u <= size))
    {
        Texture2D<float> depth = ResourceDescriptorHeap[PushU(2)];
        Texture2D<float> contrast = ResourceDescriptorHeap[PushU(3)];
        const float2 centre = float2(gid.xy) * 8.0 + 4.0;
        const float2 before = PixelBefore(centre, depth[uint2(centre)], float2(size));
        if (all(before > 0.0) && all(before < float2(size)))
            coarse = ContrastBefore(contrast, before / 8.0, 0) < AllowedContrast(PushF(7), before - centre);
        if (coarse && PushU(6) != kInvalidIndex) coarse = MaterialBinOf(v) < PushU(10);  // materials with shaders of their own
    }
    RWByteAddressBuffer args = ResourceDescriptorHeap[PushU(4)];
    RWByteAddressBuffer list = ResourceDescriptorHeap[PushU(5)];
    const uint tile = gid.x | (gid.y << 16), tiles = PushU(9);
    uint at, unused;
    if (PushU(6) != kInvalidIndex) list.Store((4u + 2u * tiles + gid.y * ((size.x + 7u) / 8u) + gid.x) * 4u, coarse ? 1u : 0u);
    if (!coarse)
    {
        if (PushU(6) != kInvalidIndex) return;
        args.InterlockedAdd(0, 1, at);
        list.Store((4u + at) * 4u, tile);
        return;
    }
    list.InterlockedAdd(0, 1, at);
    list.Store((4u + tiles + at) * 4u, tile);
    if ((at & 3u) == 0u) args.InterlockedAdd(12, 1, unused);  // four tiles per group
    if (PushU(8) != kInvalidIndex)
    {
        RWByteAddressBuffer stats = ResourceDescriptorHeap[PushU(8)];
        stats.InterlockedAdd(72, 1, unused);
    }
}

// Per 8x8 group, pixels are counted per bin in a 64-entry groupshared hash table (a group
// holds at most 64 distinct bins): one compare-exchange probe and one groupshared atomic per
// pixel (one per wave when the wave is single-bin). rank == 0 marks the slot's one leader.
static const uint kNoBin = 0xFFFFFFFFu;
groupshared uint s_Key[64];
groupshared uint s_Cnt[64];
groupshared uint s_MaskLo[64];  // T8.6: which of the tile's 64 pixels fall into the slot's bin
groupshared uint s_MaskHi[64];

void GroupBinInit(uint gi)
{
    s_Key[gi] = kNoBin;
    s_Cnt[gi] = 0;
    s_MaskLo[gi] = 0;
    s_MaskHi[gi] = 0;
    GroupMemoryBarrierWithGroupSync();
}

// Returns the table slot of `bin` and the pixel's rank among the group's pixels of that bin;
// also sets the pixel's bit (group index gi) in the slot's 64-bit pixel mask.
uint GroupBinSlot(uint bin)
{
    uint slot = (bin * 2654435761u) >> 26;  // top 6 bits
    [loop] for (uint probe = 0; probe < 64; ++probe)
    {
        uint prev;
        InterlockedCompareExchange(s_Key[slot], kNoBin, bin, prev);
        if (prev == kNoBin || prev == bin) break;
        slot = (slot + 1) & 63;
    }
    return slot;
}

uint GroupBinInsert(uint bin, uint gi, out uint rank)
{
    // T8.6: a wave whose active lanes share one bin (most of the screen) inserts once. Only
    // rank == 0 (the slot's appending leader) matters since the scatter stopped re-classifying.
    if (WaveActiveAllEqual(bin))
    {
        const uint bit = 1u << (gi & 31);
        const uint lo = WaveActiveBitOr(gi < 32 ? bit : 0u);
        const uint hi = WaveActiveBitOr(gi >= 32 ? bit : 0u);
        const uint n  = WaveActiveCountBits(true);
        uint s = 0, r = 1;
        if (WaveIsFirstLane())
        {
            s = GroupBinSlot(bin);
            InterlockedAdd(s_Cnt[s], n, r);
            if (lo != 0) InterlockedOr(s_MaskLo[s], lo);
            if (hi != 0) InterlockedOr(s_MaskHi[s], hi);
        }
        rank = WaveIsFirstLane() ? r : 1u;
        return WaveReadLaneFirst(s);
    }
    const uint slot = GroupBinSlot(bin);
    InterlockedAdd(s_Cnt[slot], 1, rank);
    if (gi < 32) InterlockedOr(s_MaskLo[slot], 1u << gi);
    else         InterlockedOr(s_MaskHi[slot], 1u << (gi - 32));
    return slot;
}

// T8.6: the prefix runs in the last classify group to finish ("last group done" counter at
// counts[bins + 1]), saving a dispatch and a barrier. 64 threads, each owns a run of bins.
static const uint kShadePermCount = 8u;
groupshared uint s_Last;
void MaterialBinPrefix(uint gi, uint binCount)
{
    globallycoherent RWByteAddressBuffer counts = ResourceDescriptorHeap[PushU(5)];
    RWByteAddressBuffer prefix = ResourceDescriptorHeap[PushU(9)];
    RWByteAddressBuffer args   = ResourceDescriptorHeap[PushU(10)];
    const uint run = (binCount + 64) / 64;  // covers binCount + 1 slots ([binCount] = total)
    const uint b0 = gi * run;
    uint local = 0;
    for (uint b = b0; b < min(b0 + run, binCount); ++b) local += counts.Load(b * 4);  // tiles per bin
    s_Cnt[gi] = local;
    GroupMemoryBarrierWithGroupSync();
    if (gi == 0)
    {
        uint sum = 0;
        for (uint t = 0; t < 64; ++t) { const uint c = s_Cnt[t]; s_Cnt[t] = sum; sum += c; }
    }
    GroupMemoryBarrierWithGroupSync();
    uint base = s_Cnt[gi];
    for (uint c = b0; c < min(b0 + run, binCount + 1); ++c)
    {
        prefix.Store(c * 4, base);
        if (c < binCount) base += counts.Load(c * 4);
    }
    DeviceMemoryBarrierWithGroupSync();
    if (gi != 0) return;
    uint prev = 0;
    [unroll] for (uint p = 0; p < kShadePermCount; ++p)
    {
        const uint endBin = min((PushU(12u + p / 2u) >> ((p & 1u) * 16u)) & 0xFFFFu, binCount);
        const uint gEnd = prefix.Load(endBin * 4);
        args.Store3(p * 12u, uint3(gEnd - prev, 1, 1));
        prev = gEnd;
    }
    const uint customStart = min((PushU(12u + (kShadePermCount - 1u) / 2u) >> (((kShadePermCount - 1u) & 1u) * 16u)) & 0xFFFFu, binCount);
    const uint customCount = min(binCount - customStart, 64u);
    for (uint k = 0; k < customCount; ++k)
    {
        const uint g0 = prefix.Load((customStart + k) * 4);
        const uint g1 = prefix.Load((customStart + k + 1) * 4);
        args.Store3((kShadePermCount + k) * 12u, uint3(g1 - g0, 1, 1));
    }
    // Scatter (entry reorder) dispatch after the 8 + 64 shade arguments.
    args.Store3((kShadePermCount + 64u) * 12u, uint3((counts.Load(binCount * 4) + 63) / 64, 1, 1));
}

// push: [1] visibility SRV  [2] colour UAV  [3] entity-id UAV  [4] velocity UAV  [5] bin counts UAV (raw,
//       bins + 2: [bins] = entry count, [bins + 1] = finished groups)  [6] material -> bin SRV
//       [7] unsorted entry UAV (raw, 16 B)  [8] bin count  [9] group prefix UAV (raw, bins + 1)
//       [10] dispatch args UAV (raw, (8 + 64 + 1) x 3 dwords; last = scatter)  [11] classify group count
//       [12..15] permEnd[0..6] packed 2 x 16 bit (StandardUntex, StandardTex, ClearCoat, Cloth, Aniso, SSS, Foliage = customStart)
// Each (tile, bin) pair appends (tile xy, mask lo, mask hi, bin << 20 | rank in bin).
// T16.5: entries are appended about in the order the groups start, and the shading follows that order. Groups walk through blocks of
// 8x8 tiles, in Z order inside: neighbours on screen are shaded together and share what the caches hold (textures, shadow pages).
uint2 ClassifyTile(uint2 group, uint across)
{
    const uint at = (group.y & 7u) * across + group.x;  // within a row of blocks; across is a multiple of 8
    const uint z = at & 63u;
    const uint2 inBlock = uint2((z & 1u) | ((z >> 1) & 2u) | ((z >> 2) & 4u), ((z >> 1) & 1u) | ((z >> 2) & 2u) | ((z >> 3) & 4u));
    return uint2((at >> 6) * 8u, group.y & ~7u) + inBlock;
}

[numthreads(8, 8, 1)]
void MaterialClassifyCS(uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID, uint gi : SV_GroupIndex)
{
    const uint3 id = uint3(ClassifyTile(gid.xy, ((uint(g_View.viewport.x) + 7u) / 8u + 7u) & ~7u) * 8u + tid.xy,  0u);
    GroupBinInit(gi);
    uint bin = kNoBin;
    if (all(float2(id.xy) < g_View.viewport))
    {
        Texture2D<uint2> vis = ResourceDescriptorHeap[PushU(1)];
        const uint2 v = vis.Load(int3(id.xy, 0));
        if (v.x == 0)
        {
            RWTexture2D<float4> outColor = ResourceDescriptorHeap[PushU(2)];
            RWTexture2D<uint> outIds     = ResourceDescriptorHeap[PushU(3)];
            RWTexture2D<float2> outVel   = ResourceDescriptorHeap[PushU(4)];
            ResolvePixel(id.xy, false, vis, outColor, outIds, outVel);
        }
        else
        {
            bin = MaterialBinOf(v);
            if (g_View.shadingTileSrv != kInvalidIndex)  // T15.4: shaded at quarter rate, not here
            {
                ByteAddressBuffer tiles = ResourceDescriptorHeap[g_View.shadingTileSrv];
                const uint2 grid = (uint2(g_View.viewport) + 7u) / 8u;
                if (tiles.Load((4u + 2u * grid.x * grid.y + (id.y >> 3) * grid.x + (id.x >> 3)) * 4u) != 0u) bin = kNoBin;
            }
        }
    }
    uint slot = 0, rank = 1;
    if (bin != kNoBin) slot = GroupBinInsert(bin, gi, rank);
    GroupMemoryBarrierWithGroupSync();
    globallycoherent RWByteAddressBuffer counts = ResourceDescriptorHeap[PushU(5)];
    const uint binCount = PushU(8);
    if (bin != kNoBin && rank == 0)
    {
        RWByteAddressBuffer entries = ResourceDescriptorHeap[PushU(7)];
        uint inBin = 0, at = 0;
        counts.InterlockedAdd(bin * 4, 1, inBin);
        counts.InterlockedAdd(binCount * 4, 1, at);
        entries.Store4(at * 16, uint4((id.x >> 3) | ((id.y >> 3) << 16), s_MaskLo[slot], s_MaskHi[slot], (bin << 20) | inBin));
    }
    // Count atomics are done (returned values used); fence them before signalling this group finished.
    DeviceMemoryBarrierWithGroupSync();
    if (gi == 0)
    {
        uint done = 0;
        counts.InterlockedAdd((binCount + 1) * 4, 1, done);
        s_Last = (done == PushU(11) - 1) ? 1u : 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    if (s_Last != 0) MaterialBinPrefix(gi, binCount);
}

// One thread per unsorted entry: moves it to its bin's sorted position (prefix[bin] + rank).
// push: [1] unsorted entry SRV (raw)  [2] group prefix SRV (raw)  [3] bin counts SRV (raw)
//       [4] tile list UAV (raw, 12 B)  [5] bin count
[numthreads(64, 1, 1)]
void MaterialScatterCS(uint3 id : SV_DispatchThreadID)
{
    ByteAddressBuffer counts = ResourceDescriptorHeap[PushU(3)];
    if (id.x >= counts.Load(PushU(5) * 4)) return;
    ByteAddressBuffer entries = ResourceDescriptorHeap[PushU(1)];
    ByteAddressBuffer prefix  = ResourceDescriptorHeap[PushU(2)];
    RWByteAddressBuffer list  = ResourceDescriptorHeap[PushU(4)];
    const uint4 e = entries.Load4(id.x * 16);
    list.Store3((prefix.Load((e.w >> 20) * 4) + (e.w & 0xFFFFFu)) * 12, e.xyz);
}

// push: [1] visibility SRV  [2] colour UAV  [3] entity-id UAV  [4] velocity UAV  [5] group prefix SRV (raw)
//       [6] (unused)  [7] tile list SRV (raw, 12 B: tile xy, pixel mask lo/hi)  [8] first bin of this permutation  [9] (unused)
[numthreads(8, 8, 1)]
void MaterialShadeCS(uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID, uint gi : SV_GroupIndex)
{
    ByteAddressBuffer prefix = ResourceDescriptorHeap[PushU(5)];
    ByteAddressBuffer list   = ResourceDescriptorHeap[PushU(7)];
    const uint group = gid.x + prefix.Load(PushU(8) * 4);
    const uint3 e = list.Load3(group * 12);
    // The scatter's pixel mask selects this bin's pixels; no per-pixel material lookup needed.
    if ((((gi < 32) ? e.y : e.z) & (1u << (gi & 31))) == 0) return;
    const uint2 xy = uint2(e.x & 0xFFFF, e.x >> 16) * 8 + tid.xy;
    Texture2D<uint2> vis         = ResourceDescriptorHeap[PushU(1)];
    RWTexture2D<float4> outColor = ResourceDescriptorHeap[PushU(2)];
    RWTexture2D<uint> outIds     = ResourceDescriptorHeap[PushU(3)];
    RWTexture2D<float2> outVel   = ResourceDescriptorHeap[PushU(4)];
#if SHADE_MODEL >= 0 || defined(CUSTOM_MATERIAL_GRAPH)
    ResolvePixel(xy, true, vis, outColor, outIds, outVel);
#else
    ResolvePixel(xy, false, vis, outColor, outIds, outVel);  // T19.1: the bin of all simple materials together
#endif
}

// ---- Hi-Z pyramid & utilities --------------------------------------------------------------
// push: [1] depth SRV  [2] mip 0 UAV  [3] width  [4] height
[numthreads(8, 8, 1)]
void HzbCopyCS(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= PushU(3) || id.y >= PushU(4)) return;
    Texture2D<float> depth = ResourceDescriptorHeap[PushU(1)];
    RWTexture2D<float> dst = ResourceDescriptorHeap[PushU(2)];
    dst[id.xy] = depth.Load(int3(id.xy, 0));
}

// T7.5: share of the screen covered by geometry. A fixed 64x32 grid of depth samples
// (reversed-Z: 0 = sky); the count goes to byte 12 of the meshlet stats buffer.
// push: [1] depth SRV  [2] stats UAV  [3] width  [4] height  [5] 1 = T10.3 exact count: every pixel, to byte 28 (T11.1: holes to byte 64)
[numthreads(8, 8, 1)]
void GeometryCoverageCS(uint3 id : SV_DispatchThreadID)
{
    Texture2D<float> depth = ResourceDescriptorHeap[PushU(1)];
    const bool exact = PushU(5) == 1u;
    const uint2 p = exact ? id.xy : uint2((id.xy * 2 + 1) * uint2(PushU(3), PushU(4)) / uint2(128, 64));
    const bool inside = all(p < uint2(PushU(3), PushU(4)));
    const uint hits = WaveActiveCountBits(inside && depth.Load(int3(p, 0)) > 0.0f);
    if (WaveIsFirstLane() && hits > 0)
    {
        RWByteAddressBuffer stats = ResourceDescriptorHeap[PushU(2)];
        stats.InterlockedAdd(exact ? 28 : 12, hits);
    }
    if (!exact) return;
    // T11.1: sky with geometry close above and below it: a crack (a heightfield never shows that otherwise).
    bool up = false, down = false;
    for (int i = 1; i <= 3; ++i)
    {
        up   = up   || depth.Load(int3(int2(p) - int2(0, i), 0)) > 0.0;
        down = down || depth.Load(int3(int2(p) + int2(0, i), 0)) > 0.0;
    }
    const bool hole = inside && depth.Load(int3(p, 0)) == 0.0 && up && down;
    const uint holes = WaveActiveCountBits(hole), where = WaveActiveMax(hole ? (p.y << 16) | p.x : 0u);
    if (WaveIsFirstLane() && holes > 0)
    {
        RWByteAddressBuffer stats = ResourceDescriptorHeap[PushU(2)];
        stats.InterlockedAdd(64, holes);
        stats.InterlockedMax(68, where);
    }
}

// push: [1] source mip UAV  [2] destination mip UAV  [3] src w  [4] src h  [5] dst w  [6] dst h
// Keeps the farthest depth (minimum, reversed-Z). With odd source sizes the last destination
// texel also folds in the extra row/column, so every source texel is covered (conservative).
[numthreads(8, 8, 1)]
void HzbReduceCS(uint3 id : SV_DispatchThreadID)
{
    const uint2 dstSize = uint2(PushU(5), PushU(6));
    if (any(id.xy >= dstSize)) return;
    RWTexture2D<float> src = ResourceDescriptorHeap[PushU(1)];
    RWTexture2D<float> dst = ResourceDescriptorHeap[PushU(2)];
    const uint2 srcSize = uint2(PushU(3), PushU(4));
    const uint2 base = id.xy * 2;
    const uint2 hi = uint2((id.x == dstSize.x - 1 && (srcSize.x & 1)) ? 2 : 1, (id.y == dstSize.y - 1 && (srcSize.y & 1)) ? 2 : 1);
    float d = 1.0;
    for (uint y = 0; y <= hi.y; ++y)
    {
        for (uint x = 0; x <= hi.x; ++x)
        {
            d = min(d, src[min(base + uint2(x, y), srcSize - 1)]);
        }
    }
    dst[id.xy] = d;
}

// push: [1] raw buffer UAV  [2] dword count; rows of 65535 groups, the most one axis may have
[numthreads(64, 1, 1)]
void ClearBufferCS(uint3 id : SV_DispatchThreadID)
{
    const uint at = id.y * (65535 * 64) + id.x;
    if (at >= PushU(2)) return;
    RWByteAddressBuffer b = ResourceDescriptorHeap[PushU(1)];
    b.Store(at * 4, 0);
}
