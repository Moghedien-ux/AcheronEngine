// =====================================================================================
// T9.6 short-range diffuse GI: what the DDGI probes (2.5 m apart at best) cannot resolve.
//   GiPrepareCS  half-res guide (normal, depth), last frame's lit colour reprojected per
//                pixel, and the motion the denoiser uses
//   GiTraceCS    per half-res pixel one view-space slice with a 32-sector visibility bitmask
//                (Therrien et al. 2023, "Screen Space Indirect Lighting with Visibility
//                Bitmask"), then one short ray into a sector the screen left open
// Output (raw): rgb = near-field irradiance / pi (add as albedo * rgb), a = share of the
// hemisphere that stays open within the radius; it sees the far field (DDGI / sky).
// Sectors have equal cosine-weighted solid angle, so energy is a popcount. The estimate is
// 1 - occluded rather than a sum of open sectors: open ground is noise free.
// =====================================================================================
#include "GiCommon.hlsli"
#include "RtHit.hlsli"

static const float kHalfPi = 1.57079633;
#define kGiSteps ((g_View.quality >> 15) & 127u)  // 8 at High

// Previous position of a moving surface point (rigid motion, wind): the same barycentrics on last
// frame's transform. false = static, camera reprojection is exact.
bool GiMovedPosition(uint2 vis, float2 pixel, out float3 prevWorld, out bool rigid)
{
    prevWorld = 0.0;
    rigid = false;
    if (vis.x == 0u || (vis.y >> 31) != 0u) return false;  // sky, T10.6 impostor
    StructuredBuffer<Instance> instances = ResourceDescriptorHeap[g_View.instanceSrv];
    const Instance inst = instances[vis.x - 1u];
    const bool same = all(inst.world[0] == inst.prevWorld[0]) && all(inst.world[1] == inst.prevWorld[1]) && all(inst.world[2] == inst.prevWorld[2]);
    if (same && (inst.flags & 12u) == 0u) return false;  // 4: wind, 8: animated
    rigid = !same && (inst.flags & 8u) == 0u;
    StructuredBuffer<Meshlet> meshlets  = ResourceDescriptorHeap[g_View.meshletSrv];
    const Meshlet m = meshlets[vis.y >> 7];
    const ClusterGeometry geo = OpenCluster(m, inst);
    const uint tri = ClusterTriangle(geo, vis.y & 127u);
    Vertex a = ClusterVertex(geo, tri & 0xFFu);
    Vertex b = ClusterVertex(geo, (tri >> 8) & 0xFFu);
    Vertex c = ClusterVertex(geo, (tri >> 16) & 0xFFu);
    // Barycentrics of the pixel ray against the current triangle (Moeller-Trumbore).
    float3 wa, e1, e2;
    float3x3 parts;
    TransformTriangle(inst, a, b, c, wa, e1, e2, parts);
    e1 -= wa; e2 -= wa; wa -= g_View.cameraPos.xyz;
    const float3 dir = GiRay(pixel);
    const float3 p = cross(dir, e2);
    const float det = dot(e1, p);
    if (abs(det) < 1e-12) return false;
    const float3 q = cross(-wa, e1);
    const float u = dot(-wa, p) / det, v = dot(dir, q) / det;
    ClusterPrevPose(geo, inst, tri, a, b, c);
    prevWorld = TransformPrevTriangle(inst, a, b, c, float3(1.0 - u - v, u, v), parts);
    return true;
}

// push: [1] depth SRV  [2] visibility SRV  [3] previous lit colour SRV (output res)  [4] guide UAV
//       [5] radiance UAV  [6] motion UAV  [7] 1 = previous colour valid
[numthreads(8, 8, 1)]
void GiPrepareCS(uint3 id : SV_DispatchThreadID)
{
    const int2 q = int2(id.xy);
    if (any(q >= (int2(g_View.viewport) + 1) / 2)) return;
    Texture2D<float> depth       = ResourceDescriptorHeap[PushU(1)];
    RWTexture2D<float4> outGuide = ResourceDescriptorHeap[PushU(4)];
    RWTexture2D<float3> outRad   = ResourceDescriptorHeap[PushU(5)];
    RWTexture2D<float4> outMove  = ResourceDescriptorHeap[PushU(6)];
    const int2 px = GiFullPixel(q);
    const int2 maxPx = int2(g_View.viewport) - 1;
    const float d = depth.Load(int3(px, 0));
    if (d <= 0.0)
    {
        outGuide[q] = 0.0;
        outRad[q]   = 0.0;
        outMove[q]  = 0.0;
        return;
    }
    const float2 pixel = float2(px) + 0.5;
    const float z = GiViewZ(d);
    const float3 P = GiRay(pixel) * z;

    // Geometric normal from depth: per axis the neighbour with the smaller step (as GTAO does).
    const int2 l = max(px - int2(1, 0), 0), r = min(px + int2(1, 0), maxPx);
    const int2 u = max(px - int2(0, 1), 0), b = min(px + int2(0, 1), maxPx);
    const float zl = GiViewZ(depth.Load(int3(l, 0))), zr = GiViewZ(depth.Load(int3(r, 0)));
    const float zu = GiViewZ(depth.Load(int3(u, 0))), zb = GiViewZ(depth.Load(int3(b, 0)));
    const float3 dx = (abs(zr - z) < abs(z - zl) && r.x > px.x) || l.x == px.x ? GiRay(float2(r) + 0.5) * zr - P : P - GiRay(float2(l) + 0.5) * zl;
    const float3 dy = (abs(zb - z) < abs(z - zu) && b.y > px.y) || u.y == px.y ? GiRay(float2(b) + 0.5) * zb - P : P - GiRay(float2(u) + 0.5) * zu;
    float3 N = cross(dx, dy);
    N *= rsqrt(max(dot(N, N), 1e-20));
    if (dot(N, P) > 0.0) N = -N;

    Texture2D<uint2> vis = ResourceDescriptorHeap[PushU(2)];
    const uint2 v = vis.Load(int3(px, 0));
    float3 prevWorld;
    bool rigid;
    if (!GiMovedPosition(v, pixel, prevWorld, rigid)) prevWorld = P + g_View.cameraPos.xyz;
    const float4 prevClip = mul(float4(prevWorld, 1.0), g_View.prevViewProj);
    const float2 prevUv = prevClip.xy / max(prevClip.w, 1e-5) * float2(0.5, -0.5) + 0.5;
    // Current uv without the jitter, so a static view has zero motion.
    const float2 uv = pixel * g_View.invViewport - g_View.jitter.xy * float2(0.5, -0.5);

    const bool onScreen = PushU(7) != 0u && prevClip.w > 0.0 && all(prevUv > 0.0) && all(prevUv < 1.0);
    float3 radiance = 0.0;
    if (onScreen)
    {
        Texture2D<float4> prevColor = ResourceDescriptorHeap[PushU(3)];
        radiance = prevColor.SampleLevel(g_LinearClamp, prevUv, 0).rgb;
        radiance = any(isnan(radiance)) || any(isinf(radiance)) ? 0.0 : radiance;
        radiance *= min(1.0, 10.0 / max(GiLuma(radiance), 1e-4));  // fireflies: emissive pixels, specular glints
        if ((g_View.lightGridSrv != kInvalidIndex || (g_View.manyLightFlags & 4u) != 0u) && v.x != 0u && (v.y >> 31) == 0u)  // T9.7: these emitters are sampled as lights
        {
            StructuredBuffer<Instance> instances = ResourceDescriptorHeap[g_View.instanceSrv];
            if (SampledEmitter(instances[v.x - 1u].flags)) radiance = 0.0;
        }
    }
    outGuide[q] = float4(OctEncode(N), z, onScreen ? 1.0 : 0.0);
    outRad[q]   = radiance;
    outMove[q]  = float4(prevUv - uv, prevClip.w, rigid ? 1.0 : 0.0);
}

float GiAcos(float x)
{
    const float a = abs(x);
    const float r = (-0.156583 * a + kHalfPi) * sqrt(saturate(1.0 - a));
    return x >= 0.0 ? r : kPi - r;
}

// Integral of cos(t - n) |sin t| from 0 to angle h in the slice (GTAO's inner integral), signed by side.
float GiSliceIntegral(float h, float n, float sinN, float cosN)
{
    return (h < 0.0 ? -0.25 : 0.25) * (cosN + 2.0 * h * sinN - cos(2.0 * h - n));
}

uint GiBits(uint a, uint b)  // bits [a, b), 0 <= a <= b <= 32
{
    return a >= b ? 0u : (0xFFFFFFFFu >> (32u - (b - a))) << a;
}

// push: [1] guide SRV  [2] radiance SRV  [3] output UAV  [4] radius (m)  [5] surface thickness (m)
//       [6] 1 = ray fallback on  [7] ray range from the camera (m)
[numthreads(8, 8, 1)]
void GiTraceCS(uint3 id : SV_DispatchThreadID)
{
    const int2 q = int2(id.xy);
    const int2 size = (int2(g_View.viewport) + 1) / 2;
    if (any(q >= size)) return;
    Texture2D<float4> guide  = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float3> lit    = ResourceDescriptorHeap[PushU(2)];
    RWTexture2D<float4> outGi = ResourceDescriptorHeap[PushU(3)];
    const float radius = PushF(4);
    const float4 g = guide.Load(int3(q, 0));
    const float z = g.z;
    const float pxRadius = min(radius * g_View.jitter.w * 0.5 * float(size.y) / max(z, 1e-3), float(size.y) * 0.5);
    if (z <= 0.0 || pxRadius < 1.5)
    {
        outGi[q] = float4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    const float3 N = OctDecode(g.xy);
    const float3 V = -normalize(GiPosition(q, z));
    const float3 P = GiPosition(q, z) + N * (0.0015 * z);

    // Interleaved gradient noise for the slice, golden-ratio steps over time; hashes for the rest.
    const uint frame = g_View.frameIndex & 1023u;
    const float ign = frac(52.9829189 * frac(dot(float2(q), float2(0.06711056, 0.00583715))));
    const float phi = frac(ign + float(frame) * 0.61803399) * kPi;
    uint h = uint(q.x) * 1664525u + uint(q.y) * 1013904223u + frame * 747796405u;
    h ^= h >> 16; h *= 0x7FEB352Du; h ^= h >> 15; h *= 0x846CA68Bu; h ^= h >> 16;
    const float xiStep = float(h & 0x3FFu) / 1024.0;
    const float xiBit  = float((h >> 10) & 0x3FFu) / 1024.0;
    const float xiPick = float(h >> 20) / 4096.0;

    // Slice plane through V and the screen direction omega (y down).
    const float cosPhi = cos(phi), sinPhi = sin(phi);
    const float2 omega = float2(cosPhi, -sinPhi);
    const float3 sliceDir = mul((float3x3)g_View.view, float3(cosPhi, sinPhi, 0.0));
    const float3 T = normalize(sliceDir - dot(sliceDir, V) * V);
    const float3 axis = cross(T, V);
    const float3 projN = N - axis * dot(N, axis);
    const float projLen = length(projN);
    const float cosN = clamp(dot(projN, V) / max(projLen, 1e-5), -1.0, 1.0);
    const float n = (dot(T, projN) < 0.0 ? -1.0 : 1.0) * GiAcos(cosN);
    const float sinN = sin(n);
    const float s0 = GiSliceIntegral(n - kHalfPi, n, sinN, cosN);
    const float s1 = GiSliceIntegral(n + kHalfPi, n, sinN, cosN);
    const float invSpan = rcp(max(s1 - s0, 1e-5));
    const float sectorWeight = projLen * (s1 - s0) / 32.0;  // averages to 1/32 over all slices

    uint occupied = 0u;
    float3 bounce = 0.0;
    [loop]
    for (uint i = 0; i < kGiSteps * 2u; ++i)
    {
        const float side = (i & 1u) != 0u ? -1.0 : 1.0;
        float t = (float(i >> 1) + xiStep) / float(kGiSteps);
        t = max(t * t * pxRadius, float(i >> 1) + 1.0);
        const int2 sq = int2(floor(float2(q) + 0.5 + omega * (side * t)));
        if (any(sq < 0) || any(sq >= size)) continue;
        const float4 sg = guide.Load(int3(sq, 0));
        if (sg.z <= 0.0 || sg.w <= 0.0) continue;  // sky, or no lit colour: leave it to the ray
        const float3 S = GiPosition(sq, sg.z);
        const float3 front = S - P;
        const float dist2 = dot(front, front);
        if (dist2 > radius * radius || dist2 < 1e-8) continue;
        const float3 dir = front * rsqrt(dist2);
        const float3 back = front + normalize(S) * PushF(5);
        const float2 ang = side * float2(GiAcos(dot(dir, V)), GiAcos(dot(normalize(back), V)));
        const float2 c = clamp(ang, n - kHalfPi, n + kHalfPi);
        const float2 u = saturate((float2(GiSliceIntegral(c.x, n, sinN, cosN), GiSliceIntegral(c.y, n, sinN, cosN)) - s0) * invSpan);
        // Stochastic rounding keeps the covered share unbiased with 32 sectors.
        const uint2 b = min(uint2(float2(min(u.x, u.y), max(u.x, u.y)) * 32.0 + xiBit), 32u);
        const uint fresh = GiBits(b.x, b.y) & ~occupied;
        if (fresh == 0u) continue;
        occupied |= fresh;
        if (dot(OctDecode(sg.xy), dir) < 0.0) bounce += lit.Load(int3(sq, 0)) * float(countbits(fresh));
    }
    bounce *= sectorWeight;
    float covered = float(countbits(occupied)) * sectorWeight;

    // One ray into a random open sector: finds what is off screen, hidden or behind the assumed thickness.
    const uint open = 32u - countbits(occupied);
    if (open > 0u && PushU(6) != 0u && z < PushF(7))
    {
        uint k = min(uint(xiPick * float(open)), open - 1u);
        uint bits = ~occupied;
        [loop] while (k > 0u) { bits &= bits - 1u; --k; }
        const float target = s0 + (float(firstbitlow(bits)) + frac(xiPick * float(open))) / 32.0 * (s1 - s0);
        float lo = n - kHalfPi, hi = n + kHalfPi;
        [unroll] for (uint it = 0; it < 7u; ++it)  // the integral is monotonic: bisect
        {
            const float mid = 0.5 * (lo + hi);
            if (GiSliceIntegral(mid, n, sinN, cosN) < target) lo = mid; else hi = mid;
        }
        const float theta = 0.5 * (lo + hi);
        RayDesc ray;
        ray.Origin    = P + g_View.cameraPos.xyz + N * 0.01;
        ray.Direction = normalize(V * cos(theta) + T * sin(theta));
        ray.TMin      = 0.0;
        ray.TMax      = radius;
        RaytracingAccelerationStructure tlas = ResourceDescriptorHeap[g_View.tlasSrv];
        RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> rq;
        rq.TraceRayInline(tlas, RAY_FLAG_NONE, 0xFF, ray);
        TRACE_RAY(rq)
        // A back face right at the origin is the surface itself (raster LOD vs. the BLAS): ignore it.
        if (rq.CommittedStatus() == COMMITTED_TRIANGLE_HIT && (rq.CommittedTriangleFrontFace() || rq.CommittedRayT() > 0.05 + 0.01 * z))
        {
            const float3 radiance = ShadeRayHit(tlas, rq.CommittedInstanceID(), rq.CommittedPrimitiveIndex(), rq.CommittedTriangleBarycentrics(),
                                                rq.CommittedTriangleFrontFace(), ray.Origin, ray.Direction, rq.CommittedRayT());
            const float w = float(open) * sectorWeight;
            bounce += radiance * min(1.0, 10.0 / max(GiLuma(radiance), 1e-4)) * w;
            covered += w;
        }
    }
    const float fade = saturate((pxRadius - 1.5) / 6.0);  // the radius shrinks below a few pixels far away
    outGi[q] = float4(bounce * fade, 1.0 - covered * fade);  // may go below 0: tilted slices weigh more than 1
}
