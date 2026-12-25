// =====================================================================================
// Ground-truth ambient occlusion (Jimenez et al. 2016, structured like Intel XeGTAO).
// Depth-only: view-space positions and normals are rebuilt from the visibility depth, so it
// runs between the visibility pass and the material resolve, which then applies it to the
// indirect lighting only (multi-bounce colour AO + specular occlusion).
//   GtaoCS        2 slices x 2 x 6 horizon steps, 4x4 interleaved slice rotations that also
//                 change every frame (TAA integrates them)
//   GtaoDenoiseCS 4x4 depth-aware box that exactly covers the rotation pattern
// =====================================================================================
#include "WorldShared.hlsli"

static const float kGtaoPi = 3.14159265;
static const float kGtaoHalfPi = 1.57079633;

float LinearViewZ(float d)
{
    return g_View.cameraForward.w / max(d, 1e-7);  // reversed-Z, infinite far: d = near / z
}

float3 ViewPosition(float2 pixel, float d)
{
    const float z = LinearViewZ(d);
    float2 ndc = pixel * g_View.invViewport * float2(2.0, -2.0) + float2(-1.0, 1.0);
    ndc -= g_View.jitter.xy;
    return float3(ndc.x * z / g_View.jitter.z, ndc.y * z / g_View.jitter.w, z);
}

float FastAcos(float x)
{
    const float a = abs(x);
    float r = (-0.156583 * a + kGtaoHalfPi) * sqrt(1.0 - a);
    return x >= 0.0 ? r : kGtaoPi - r;
}

// T20.2: one depth out of 4x4, another one every frame, for the steps that go far. Taken as it is, not averaged: a step is one random
// sample of the horizon either way, but neighbouring pixels now read the same few cache lines.
int2 GtaoFarPixel(int2 q)
{
    const uint f = g_View.frameIndex * 5u;
    return min(q * 4 + int2(f & 3u, (f >> 2) & 3u), int2(g_View.viewport) - 1);
}

// push: [1] depth SRV  [2] result UAV
[numthreads(8, 8, 1)]
void GtaoFarDepthCS(uint3 id : SV_DispatchThreadID)
{
    if (any(int2(id.xy) * 4 >= int2(g_View.viewport))) return;
    Texture2D<float> depth = ResourceDescriptorHeap[PushU(1)];
    RWTexture2D<float> result = ResourceDescriptorHeap[PushU(2)];
    result[id.xy] = depth.Load(int3(GtaoFarPixel(int2(id.xy)), 0));
}

static const float kBayer4[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };

// push: [1] depth SRV  [2] raw AO UAV  [3] 1 = also output the bent normal (T9.3)  [4] thinned out depth SRV
// Output: x = visibility, yzw = view-space bent normal * 0.5 + 0.5 (dropped when the target is R8).
[numthreads(8, 8, 1)]
void GtaoCS(uint3 id : SV_DispatchThreadID)
{
    if (any(float2(id.xy) >= g_View.viewport)) return;
    Texture2D<float> depth = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float> farDepth = ResourceDescriptorHeap[PushU(4)];
    RWTexture2D<float4> outAo = ResourceDescriptorHeap[PushU(2)];
    const bool wantBent = PushU(3) != 0u;
    const int2 px = int2(id.xy);
    const int2 maxPx = int2(g_View.viewport) - 1;
    const float d = depth.Load(int3(px, 0));
    if (d <= 0.0)
    {
        outAo[id.xy] = float4(1.0, 0.5, 0.5, 0.0);
        return;
    }
    const float2 pixel = float2(px) + 0.5;
    const float3 P = ViewPosition(pixel, d);

    // Normal from depth: per axis, use the neighbour with the smaller depth step (avoids edges).
    const float3 Pl = ViewPosition(pixel - float2(1, 0), depth.Load(int3(clamp(px - int2(1, 0), 0, maxPx), 0)));
    const float3 Pr = ViewPosition(pixel + float2(1, 0), depth.Load(int3(clamp(px + int2(1, 0), 0, maxPx), 0)));
    const float3 Pu = ViewPosition(pixel - float2(0, 1), depth.Load(int3(clamp(px - int2(0, 1), 0, maxPx), 0)));
    const float3 Pd = ViewPosition(pixel + float2(0, 1), depth.Load(int3(clamp(px + int2(0, 1), 0, maxPx), 0)));
    const float3 dx = abs(Pr.z - P.z) < abs(P.z - Pl.z) ? Pr - P : P - Pl;
    const float3 dy = abs(Pd.z - P.z) < abs(P.z - Pu.z) ? Pd - P : P - Pu;
    float3 N = normalize(cross(dx, dy));
    const float3 V = normalize(-P);
    if (dot(N, V) < 0.0) N = -N;

    const float radius = g_View.aoParams.x;
    const float screenRadius = radius * g_View.jitter.z * 0.5 * g_View.viewport.x / P.z;  // pixels
    if (screenRadius < 1.0)
    {
        outAo[id.xy] = float4(1.0, N * 0.5 + 0.5);
        return;
    }
    const float falloffRange = 0.615 * radius;
    const float falloffMul = -1.0 / falloffRange;
    const float falloffAdd = (radius - falloffRange) / falloffRange + 1.0;

    const uint b = (id.x & 3u) + (id.y & 3u) * 4u;
    const float frameOffset = float(g_View.frameIndex & 63u);
    const float noiseSlice = frac(kBayer4[b] / 16.0 + frameOffset * 0.61803399);
    const float noiseStep  = frac(kBayer4[15u - b] / 16.0 + frameOffset * 0.75487767);

    const uint sliceCount = g_View.quality & 15u, stepsPerSide = (g_View.quality >> 4) & 15u;  // 2 and 6 at High
    const float pxRadius = min(screenRadius, 192.0);
    float visibility = 0.0;
    float3 bent = 0.0;
    for (uint slice = 0; slice < sliceCount; ++slice)
    {
        const float phi = (float(slice) + noiseSlice) / float(sliceCount) * kGtaoPi;
        const float cosPhi = cos(phi), sinPhi = sin(phi);
        const float2 omega = float2(cosPhi, -sinPhi);  // screen space (y down)
        const float3 directionVec = float3(cosPhi, sinPhi, 0.0);
        const float3 orthoDir = directionVec - dot(directionVec, V) * V;
        const float3 axis = normalize(cross(orthoDir, V));
        const float3 projN = N - axis * dot(N, axis);
        const float projLen = length(projN);
        const float signN = sign(dot(orthoDir, projN));
        const float cosN = saturate(dot(projN, V) / max(projLen, 1e-5));
        const float n = signN * FastAcos(cosN);
        const float lowCos0 = cos(n + kGtaoHalfPi);
        const float lowCos1 = cos(n - kGtaoHalfPi);
        float hc0 = lowCos0, hc1 = lowCos1;
        for (uint s = 0; s < stepsPerSide; ++s)
        {
            float st = (float(s) + noiseStep) / float(stepsPerSide);
            st *= st;
            const float reach = max(st * pxRadius, float(s) + 1.0);
            const float2 off = omega * reach;
            int2 p0 = clamp(int2(pixel + off), 0, maxPx);
            int2 p1 = clamp(int2(pixel - off), 0, maxPx);
            float d0, d1;
            if (reach >= 12.0)
            {
                d0 = farDepth.Load(int3(p0 >> 2, 0));
                d1 = farDepth.Load(int3(p1 >> 2, 0));
                p0 = GtaoFarPixel(p0 >> 2);
                p1 = GtaoFarPixel(p1 >> 2);
            }
            else
            {
                d0 = depth.Load(int3(p0, 0));
                d1 = depth.Load(int3(p1, 0));
            }
            const float3 S0 = ViewPosition(float2(p0) + 0.5, d0);
            const float3 S1 = ViewPosition(float2(p1) + 0.5, d1);
            const float3 v0 = S0 - P, v1 = S1 - P;
            const float l0 = length(v0), l1 = length(v1);
            const float w0 = d0 > 0.0 ? saturate(l0 * falloffMul + falloffAdd) : 0.0;
            const float w1 = d1 > 0.0 ? saturate(l1 * falloffMul + falloffAdd) : 0.0;
            hc0 = max(hc0, lerp(lowCos0, dot(v0, V) / max(l0, 1e-5), w0));
            hc1 = max(hc1, lerp(lowCos1, dot(v1, V) / max(l1, 1e-5), w1));
        }
        float h0 = -FastAcos(hc1);
        float h1 = FastAcos(hc0);
        h0 = n + clamp(h0 - n, -kGtaoHalfPi, kGtaoHalfPi);
        h1 = n + clamp(h1 - n, -kGtaoHalfPi, kGtaoHalfPi);
        const float sinN = sin(n);
        const float arc0 = (cosN + 2.0 * h0 * sinN - cos(2.0 * h0 - n)) * 0.25;
        const float arc1 = (cosN + 2.0 * h1 * sinN - cos(2.0 * h1 - n)) * 0.25;
        visibility += projLen * (arc0 + arc1);
        if (wantBent)
        {
            // Cosine-weighted mean direction of the unoccluded arc [h0, h1] in the slice plane,
            // angles from V towards orthoDir (Jimenez et al. 2016, eq. for the bent normal).
            const float t0 = (6.0 * sin(h0 - n) - sin(3.0 * h0 - n) + 6.0 * sin(h1 - n) - sin(3.0 * h1 - n) +
                              16.0 * sinN - 3.0 * (sin(h0 + n) + sin(h1 + n))) / 12.0;
            const float t1 = (-cos(3.0 * h0 - n) - cos(3.0 * h1 - n) + 8.0 * cos(n) - 3.0 * (cos(h0 + n) + cos(h1 + n))) / 12.0;
            const float3 T = orthoDir * rsqrt(max(dot(orthoDir, orthoDir), 1e-8));
            bent += projLen * (T * t0 + V * t1);
        }
    }
    visibility = saturate(visibility / float(sliceCount));
    const float3 bn = wantBent && dot(bent, bent) > 1e-10 ? normalize(bent) : N;
    outAo[id.xy] = float4(pow(visibility, max(g_View.aoParams.y, 0.01)), bn * 0.5 + 0.5);
}

// push: [1] raw AO SRV  [2] depth SRV  [3] output UAV
[numthreads(8, 8, 1)]
void GtaoDenoiseCS(uint3 id : SV_DispatchThreadID)
{
    if (any(float2(id.xy) >= g_View.viewport)) return;
    Texture2D<float4> ao = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float> depth = ResourceDescriptorHeap[PushU(2)];
    RWTexture2D<float4> outAo = ResourceDescriptorHeap[PushU(3)];
    const int2 px = int2(id.xy);
    const int2 maxPx = int2(g_View.viewport) - 1;
    const float d = depth.Load(int3(px, 0));
    if (d <= 0.0)
    {
        outAo[id.xy] = float4(1.0, 0.5, 0.5, 0.0);
        return;
    }
    const float z = LinearViewZ(d);
    float4 sum = 0.0;
    float wSum = 0.0;
    [unroll]
    for (int y = -2; y <= 1; ++y)
    {
        [unroll]
        for (int x = -2; x <= 1; ++x)
        {
            const int2 q = clamp(px + int2(x, y), 0, maxPx);
            const float dq = depth.Load(int3(q, 0));
            const float zq = dq > 0.0 ? LinearViewZ(dq) : 1e9;
            const float w = saturate(1.0 - abs(zq - z) / (z * 0.04));
            sum += ao.Load(int3(q, 0)) * w;
            wSum += w;
        }
    }
    outAo[id.xy] = wSum > 1e-3 ? sum / wSum : ao.Load(int3(px, 0));
}

// =====================================================================================
// T9.2 screen-space sun contact shadows. Half render resolution: each thread marches the
// centre full-res pixel of its 2x2 block, 16 steps toward the sun in view space (0.2 m near ..
// 1 m far), each step reprojected into the visibility depth; a step that lands behind the
// depth (within a thickness window) is occluded. Interleaved-gradient start offset changes
// every frame (TAA integrates it). The resolve bilinearly upsamples the R8 result and takes
// min() with the VSM term. Sources: Bend Studio "Screen Space Shadows" (Graham Aldridge,
// SIGGRAPH 2023 Advances) for the idea; this is the plain per-pixel march, not Bend's
// shared-memory wave traversal.
// =====================================================================================
#define kContactSteps ((g_View.quality >> 8) & 127u)  // 16 at High

// push: [1] depth SRV  [2] contact shadow UAV (1 = lit)
[numthreads(8, 8, 1)]
void ContactShadowCS(uint3 id : SV_DispatchThreadID)
{
    const float2 hv = (g_View.viewport + 1.0) * 0.5;  // half-res output size
    if (any(float2(id.xy) >= hv)) return;
    Texture2D<float> depth = ResourceDescriptorHeap[PushU(1)];
    RWTexture2D<float> outSh = ResourceDescriptorHeap[PushU(2)];
    const int2 fpx = min(int2(id.xy) * 2 + 1, int2(g_View.viewport) - 1);  // 2x2 block centre, full-res
    const float d = depth.Load(int3(fpx, 0));
    const float3 Lw = g_View.sunDirection.xyz;
    if (d <= 0.0 || g_View.sunDirection.w <= 0.0)
    {
        outSh[id.xy] = 1.0;
        return;
    }
    const float3 P = ViewPosition(float2(fpx) + 0.5, d);
    const float3 L = normalize(mul(float4(Lw, 0.0), g_View.view).xyz);
    const float rayLen = clamp(P.z * 0.02, 0.2, 1.0);  // metres: short near, longer far (fixed-ish screen length)
    const float noise = frac(52.9829189 * frac(dot(float2(id.xy) + float(g_View.frameIndex & 31u) * 5.588238, float2(0.06711056, 0.00583715))));
    const float stepLen = rayLen / float(kContactSteps);
    const float bias = 0.0015 * P.z + 0.01;     // depth-quantisation / self-shadow guard
    const float thickness = 0.05 + 0.01 * P.z;  // a step this far behind the depth is "behind" the object
    float occ = 0.0;
    [loop] for (uint i = 0; i < kContactSteps; ++i)
    {
        const float3 Q = P + L * (stepLen * (float(i) + noise + 0.5));
        if (Q.z <= g_View.cameraForward.w) break;
        float2 ndc = Q.xy * g_View.jitter.zw / Q.z + g_View.jitter.xy;
        const float2 uv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
        if (any(uv <= 0.0) || any(uv >= 1.0)) break;
        const float sz = LinearViewZ(depth.Load(int3(uv * g_View.viewport, 0)));
        const float delta = Q.z - sz;
        if (delta > bias && delta < thickness)
        {
            occ = 1.0 - float(i) / float(kContactSteps);  // fade toward the ray end (soft tail, no hard cut)
            break;
        }
    }
    // fade the whole term with distance: beyond ~60 m the VSM resolves these details itself
    outSh[id.xy] = 1.0 - occ * saturate(2.0 - P.z / 60.0);
}
