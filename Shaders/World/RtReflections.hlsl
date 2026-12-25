// =====================================================================================
// RT Specular Reflections — DXR 1.1 inline RayQuery glossy reflections traced from the
// visibility buffer, followed by an edge-stopping bilateral spatial denoise pass.
// =====================================================================================
#include "RtHit.hlsli"


uint Hash2D(uint2 p, uint frame)
{
    uint h = p.x * 1664525u + p.y * 1013904223u + frame * 747796405u;
    h ^= h >> 16; h *= 0x7FEB352Du;
    h ^= h >> 15; h *= 0x846CA68Bu;
    h ^= h >> 16;
    return h;
}

float2 Rand2(uint2 p, uint frame)
{
    const uint h0 = Hash2D(p, frame);
    const uint h1 = Hash2D(p + uint2(17, 31), frame * 3u + 1u);
    return float2((h0 & 0xFFFFFFu) / 16777215.0, (h1 & 0xFFFFFFu) / 16777215.0);
}

// GGX importance-sampled half-vector in world space (truncated lobe for low variance).
float3 SampleGgxHalf(float3 n, float roughness, float2 xi)
{
    const float a = max(roughness * roughness, 0.002);
    const float phi = 2.0 * kPi * xi.x;
    const float cosT = sqrt((1.0 - xi.y * 0.75) / max(1.0 + (a * a - 1.0) * (xi.y * 0.75), 1e-5));
    const float sinT = sqrt(saturate(1.0 - cosT * cosT));
    const float3 hLocal = float3(cos(phi) * sinT, sin(phi) * sinT, cosT);
    const float3 up = abs(n.y) < 0.999 ? float3(0, 1, 0) : float3(1, 0, 0);
    const float3 t = normalize(cross(up, n));
    const float3 b = cross(n, t);
    return normalize(t * hLocal.x + b * hLocal.y + n * hLocal.z);
}

bool TraceRtShadow(RaytracingAccelerationStructure tlas, float3 origin, float3 dir)
{
    RayDesc ray;
    ray.Origin    = origin;
    ray.Direction = dir;
    ray.TMin      = 0.02;
    ray.TMax      = 1000.0;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(tlas, RAY_FLAG_NONE, 2u, ray);  // kRtMaskShadow
    TRACE_RAY(q)
    return q.CommittedStatus() == COMMITTED_NOTHING;
}

// Reconstruct worldPos and normal from visibility buffer triangle + depth ray intersection.
bool ReconstructVisSurface(uint2 xy, uint2 visVal, out float3 worldPos, out float3 normal, out uint materialIdx)
{
    worldPos = 0; normal = float3(0, 1, 0); materialIdx = 0;
    if (visVal.x == 0 || (visVal.y >> 31) != 0) return false;  // sky, T10.6 impostor

    StructuredBuffer<Instance> instances = ResourceDescriptorHeap[g_View.instanceSrv];
    StructuredBuffer<Meshlet> meshlets   = ResourceDescriptorHeap[g_View.meshletSrv];

    const Instance inst = instances[visVal.x - 1];
    const Meshlet m = meshlets[visVal.y >> 7];
    const ClusterGeometry geo = OpenCluster(m, inst);
    const uint packed = ClusterTriangle(geo, visVal.y & 127);
    const Vertex a = ClusterVertex(geo, packed & 0xFF);
    const Vertex b = ClusterVertex(geo, (packed >> 8) & 0xFF);
    const Vertex c = ClusterVertex(geo, (packed >> 16) & 0xFF);

    float3 wa, wb, wc;
    TransformTriangle(inst, a, b, c, wa, wb, wc);

    const float2 pixel = float2(xy) + 0.5;
    const float2 ndc = float2(pixel.x / g_View.viewport.x * 2.0 - 1.0, 1.0 - pixel.y / g_View.viewport.y * 2.0);
    const float4 p0 = mul(float4(wa, 1.0), g_View.viewProj);
    const float4 p1 = mul(float4(wb, 1.0), g_View.viewProj);
    const float4 p2 = mul(float4(wc, 1.0), g_View.viewProj);
    const float3 invW = rcp(max(abs(float3(p0.w, p1.w, p2.w)), 1e-5)) * sign(float3(p0.w, p1.w, p2.w));
    const float2 n0 = p0.xy * invW.x, n1 = p1.xy * invW.y, n2 = p2.xy * invW.z;
    const float det = determinant(float2x2(n2 - n1, n0 - n1));
    if (abs(det) < 1e-10) return false;
    const float invDet = rcp(det);
    const float3 ddxv = float3(n1.y - n2.y, n2.y - n0.y, n0.y - n1.y) * invDet * invW;
    const float3 ddyv = float3(n2.x - n1.x, n0.x - n2.x, n1.x - n0.x) * invDet * invW;
    const float2 delta = ndc - n0;
    const float interpInvW = invW.x + delta.x * dot(ddxv, 1.0) + delta.y * dot(ddyv, 1.0);
    const float interpW = rcp(interpInvW);
    const float3 l = float3(
        interpW * (invW.x + delta.x * ddxv.x + delta.y * ddyv.x),
        interpW * (delta.x * ddxv.y + delta.y * ddyv.y),
        interpW * (delta.x * ddxv.z + delta.y * ddyv.z));

    worldPos    = wa * l.x + wb * l.y + wc * l.z;
    normal      = normalize(TransformNormal(inst, a.normal * l.x + b.normal * l.y + c.normal * l.z));
    materialIdx = inst.material;
    return true;
}

// ---- Pass 1: Trace Glossy Reflection Rays ----------------------------------------------
// push: [1] visibility SRV  [2] raw reflection UAV
[numthreads(8, 8, 1)]
void RtReflectTraceCS(uint3 id : SV_DispatchThreadID)
{
    if (any(float2(id.xy) >= g_View.viewport)) return;

    Texture2D<uint2> vis        = ResourceDescriptorHeap[PushU(1)];
    RWTexture2D<float4> outRefl = ResourceDescriptorHeap[PushU(2)];

    float3 worldPos, n;
    uint matIdx;
    if (!ReconstructVisSurface(id.xy, vis.Load(int3(id.xy, 0)), worldPos, n, matIdx))
    {
        outRefl[id.xy] = float4(0, 0, 0, 0);
        return;
    }

    StructuredBuffer<Material> materials = ResourceDescriptorHeap[g_View.materialSrv];
    const Material m = materials[matIdx];
    float roughness = clamp(m.roughness, 0.03, 1.0);
    if ((g_View.meshletFlags & kMeshletFlagExtendedBrdf) != 0u && ((m.flags >> 8u) & 0xFu) == kShadingClearCoat && m.clearCoat > 0.01)
    {
        roughness = min(roughness, clamp(m.clearCoatRoughness, 0.03, 1.0));
    }
    if (g_View.weatherParams.x > 0.0)
    {
        float3 tmpAlbedo = 1.0, tmpF0 = 0.04;
        float tmpMet = m.metallic;
        ApplyWetness(worldPos, n, (m.flags & 1u) != 0u ? 0.72 : m.porosity, 0.5, false, tmpAlbedo, roughness, tmpMet, tmpF0, n);
    }
    const float weight = (1.0 - smoothstep(0.28, 0.55, roughness)) * g_View.rtReflectionStrength;
    if (weight <= 0.001)
    {
        outRefl[id.xy] = float4(0, 0, 0, 0);
        return;
    }

    const float3 v = normalize(g_View.cameraPos.xyz - worldPos);
    const float3 h = roughness < 0.05 ? n : SampleGgxHalf(n, roughness, Rand2(id.xy, g_View.frameIndex));
    const float3 reflDir = reflect(-v, h);
    if (dot(reflDir, n) <= 0.0)
    {
        outRefl[id.xy] = float4(SkyColor(reflect(-v, n)) * g_View.skyZenith.w, weight);
        return;
    }

    RaytracingAccelerationStructure tlas = ResourceDescriptorHeap[g_View.tlasSrv];
    RayDesc ray;
    ray.Origin    = worldPos + n * 0.03;
    ray.Direction = reflDir;
    ray.TMin      = 0.01;
    ray.TMax      = 500.0;

    RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(tlas, RAY_FLAG_NONE, 0xFF, ray);
    TRACE_RAY(q)

    float3 color;
    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        StructuredBuffer<Instance> instances = ResourceDescriptorHeap[g_View.instanceSrv];
        StructuredBuffer<MeshInfo> meshes    = ResourceDescriptorHeap[g_View.meshSrv];
        StructuredBuffer<Vertex> vertices    = ResourceDescriptorHeap[g_View.vertexSrv];
        ByteAddressBuffer indices            = ResourceDescriptorHeap[g_View.indexSrv];

        const Instance hInst = instances[q.CommittedInstanceID()];
        const MeshInfo hMesh = meshes[RayMesh(hInst)];
        const uint baseIdx = (hMesh.firstIndex + q.CommittedPrimitiveIndex() * 3u) * 4u;
        const uint vBase = uint(int(hMesh.baseVertex) + SkinVertexDelta(hInst));
        const Vertex v0 = vertices[vBase + indices.Load(baseIdx)];
        const Vertex v1 = vertices[vBase + indices.Load(baseIdx + 4u)];
        const Vertex v2 = vertices[vBase + indices.Load(baseIdx + 8u)];
        const float2 bary = q.CommittedTriangleBarycentrics();
        const float w0 = 1.0 - bary.x - bary.y;
        float3 hn = normalize(TransformNormal(hInst, v0.normal * w0 + v1.normal * bary.x + v2.normal * bary.y));
        if (!q.CommittedTriangleFrontFace()) hn = -hn;
        const float2 huv = v0.uv * w0 + v1.uv * bary.x + v2.uv * bary.y;
        const float3 hitPos = ray.Origin + reflDir * q.CommittedRayT();

        const Material hm = materials[hInst.material];
        float3 hAlbedo = hm.baseColor.rgb;
        if ((hm.flags & 1u) != 0u)
        {
            float4 sp = float4(0.6, 0.2, 0.15, 0.05);
            if (hm.baseColorTex != kInvalidIndex)
            {
                Texture2D<float4> tex = ResourceDescriptorHeap[NonUniformResourceIndex(hm.baseColorTex)];
                const float finest = StreamCoarseClamp(hm.baseColorSlot);
                if (finest >= 0.0) sp = tex.SampleLevel(g_LinearWrap, huv, max(2.0, finest));
            }
            const float wSum = max(sp.r + sp.g + sp.b + sp.a, 1e-4);
            hAlbedo = (float3(0.18, 0.42, 0.12) * sp.r + float3(0.38, 0.35, 0.31) * sp.g +
                       float3(0.34, 0.23, 0.14) * sp.b + float3(0.88, 0.92, 0.97) * sp.a) / wSum;
        }
        else if (hm.baseColorTex != kInvalidIndex)
        {
            Texture2D<float4> tex = ResourceDescriptorHeap[NonUniformResourceIndex(hm.baseColorTex)];
            const float finest = StreamCoarseClamp(hm.baseColorSlot);
            if (finest >= 0.0) hAlbedo *= tex.SampleLevel(g_LinearWrap, huv * hm.uvScale, max(2.0, finest)).rgb;
        }
        CoatAtHit(hInst, uint3(indices.Load(baseIdx), indices.Load(baseIdx + 4u), indices.Load(baseIdx + 8u)), float3(w0, bary), hAlbedo);
        if (g_View.weatherParams.x > 0.0)
            ApplyWetnessDarkening(hitPos, hn, (hm.flags & 1u) != 0u ? 0.72 : hm.porosity, hAlbedo);
        color = hm.emissive;
        if ((hInst.flags & kInstanceAreaSource) != 0u) color *= EmitterReflection(roughness).y;  // T9.9: the area light adds the rest (triangles: `weight` fades alike)
        if (g_View.sunDirection.w > 0.0)
        {
            const float nl = saturate(dot(hn, g_View.sunDirection.xyz));
            if (nl > 0.0 && TraceRtShadow(tlas, hitPos + hn * 0.04, g_View.sunDirection.xyz))
            {
                color += hAlbedo * (1.0 - hm.metallic * 0.5) / kPi * g_View.sunColor.rgb * nl * CloudShadow(hitPos);
            }
        }
        if (g_View.lightGridSrv != kInvalidIndex)  // T9.7: reflected surfaces are lit by the local lights too
            color += hAlbedo * (1.0 - hm.metallic * 0.5) / kPi * GridLightAtHit(tlas, hitPos, hn, HitSeed(q.CommittedPrimitiveIndex(), bary, q.CommittedRayT()));
        const float3 amb = DiffuseAmbient(hitPos, hn, -reflDir);
        color += amb * hAlbedo;
        color = min(color, 10.0.xxx);
    }
    else
    {
        color = SkyColor(reflDir) * g_View.skyZenith.w;
    }

    outRefl[id.xy] = float4(color, weight);
}

// ---- Pass 2: Edge-Stopping Bilateral Spatial Denoise -----------------------------------
// push: [1] raw reflection SRV  [2] depth SRV  [3] denoised UAV  [4] 1 = suppress fireflies (T9.7: hits lit by one resampled light)
[numthreads(8, 8, 1)]
void RtReflectDenoiseCS(uint3 id : SV_DispatchThreadID)
{
    if (any(float2(id.xy) >= g_View.viewport)) return;

    Texture2D<float4> rawRefl = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float> depthTex = ResourceDescriptorHeap[PushU(2)];
    RWTexture2D<float4> dst   = ResourceDescriptorHeap[PushU(3)];

    const float4 center = rawRefl.Load(int3(id.xy, 0));
    if (center.a <= 0.001)
    {
        dst[id.xy] = center;
        return;
    }
    const float centerDepth = depthTex.Load(int3(id.xy, 0));
    const int2 maxCoord = int2(g_View.viewport) - 1;

    // Fireflies: nothing in the 3x3 window may outshine its second brightest texel.
    float cap = 1e30;
    if (PushU(4) != 0u)
    {
        float2 top = 0.0;
        for (int i = 0; i < 9; ++i)
        {
            const float l = MlLuma(rawRefl.Load(int3(clamp(int2(id.xy) + int2(i % 3, i / 3) - 1, int2(0, 0), maxCoord), 0)).rgb);
            top = l > top.x ? float2(l, top.x) : float2(top.x, max(top.y, l));
        }
        cap = top.y + 1e-5;
    }
    float3 sumColor = center.rgb * min(1.0, cap / max(MlLuma(center.rgb), 1e-5)) * 4.0;
    float sumWeight = 4.0;
    [unroll]
    for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx)
        {
            if (dx == 0 && dy == 0) continue;
            const int2 c = clamp(int2(id.xy) + int2(dx, dy), int2(0, 0), maxCoord);
            const float4 s = rawRefl.Load(int3(c, 0));
            if (s.a <= 0.001) continue;
            const float d = depthTex.Load(int3(c, 0));
            const float depthW = exp(-abs(d - centerDepth) * 200.0);
            const float kernelW = (dx == 0 || dy == 0) ? 2.0 : 1.0;
            const float w = kernelW * depthW;
            sumColor  += s.rgb * min(1.0, cap / max(MlLuma(s.rgb), 1e-5)) * w;
            sumWeight += w;
        }
    }
    dst[id.xy] = float4(sumColor / sumWeight, center.a);
}
