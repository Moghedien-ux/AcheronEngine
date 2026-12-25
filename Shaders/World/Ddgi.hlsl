// =====================================================================================
// DDGI (Dynamic Diffuse Global Illumination) — DXR 1.1 inline RayQuery probe tracing
// and octahedral irradiance / Chebyshev visibility atlas updates with border wrapping.
// =====================================================================================
#include "RtHit.hlsli"

static const float kGoldenRatio = 1.61803399;

float3 SphericalFibonacci(uint i, uint n)
{
    const float phi = 2.0 * kPi * frac(float(i) * (kGoldenRatio - 1.0));
    const float z = 1.0 - (2.0 * float(i) + 1.0) / float(n);
    const float r = sqrt(saturate(1.0 - z * z));
    return float3(cos(phi) * r, sin(phi) * r, z);
}

// Deterministic per-frame 3D rotation matrix (Arvo / Shoemake random rotation).
float3x3 FrameRotation(uint frame)
{
    const float u1 = frac(float(frame) * 0.7548776662);
    const float u2 = frac(float(frame) * 0.5698402910);
    const float u3 = frac(float(frame) * 0.4301597090);
    const float a = 2.0 * kPi * u1;
    const float b = 2.0 * kPi * u2;
    const float c = sqrt(u3);
    const float s = sqrt(1.0 - u3);
    const float4 q = float4(s * sin(a), s * cos(a), c * sin(b), c * cos(b));
    const float x2 = q.x + q.x, y2 = q.y + q.y, z2 = q.z + q.z;
    const float xx = q.x * x2, xy = q.x * y2, xz = q.x * z2;
    const float yy = q.y * y2, yz = q.y * z2, zz = q.z * z2;
    const float wx = q.w * x2, wy = q.w * y2, wz = q.w * z2;
    return float3x3(
        1.0 - (yy + zz), xy - wz,         xz + wy,
        xy + wz,         1.0 - (xx + zz), yz - wx,
        xz - wy,         yz + wx,         1.0 - (xx + yy));
}

// T9.4: with relocation on, rays 0..15 use fixed directions (stable relocation / classification,
// RTXGI-style). They are never blended into irradiance: a fixed set integrates the same
// directions every update, and its error never averages out (it read 4-7% dark on open ground).
// Active probes add 48 rotated rays (16..63), sleeping probes 16 (16..31, their own full
// sphere). Off = all 64 rotated (the previous distribution).
float3 DdgiRayDir(uint r, float3x3 rot, bool relocation, uint state)
{
    if (!relocation) return normalize(mul(SphericalFibonacci(r, kDdgiRaysPerProbe), rot));
    if (r < kDdgiFixedRays) return SphericalFibonacci(r, kDdgiFixedRays);
    const uint n = state == kDdgiProbeSleep ? kDdgiSleepRays - kDdgiFixedRays : kDdgiRaysPerProbe - kDdgiFixedRays;
    return normalize(mul(SphericalFibonacci(r - kDdgiFixedRays, n), rot));
}

// Rays a probe traces in its state (relocation on): active 64, sleeping 32, off 16 (fixed only).
uint DdgiRayCount(uint state)
{
    return state == kDdgiProbeActive ? kDdgiRaysPerProbe : (state == kDdgiProbeSleep ? kDdgiSleepRays : kDdgiFixedRays);
}

// A probe that scrolled into the volume this frame (its world cell was outside the previous
// volume) starts from scratch. delta = origin cell delta (current - previous), push [6..8] in
// every DDGI pass.
// T9.5: the cascade this dispatch works on, push [10] in every DDGI pass (one dispatch per cascade).
uint DdgiPushCascade()
{
    return PushU(10);
}

uint DdgiRayBase(uint c, uint probeIdx)
{
    return (c * DdgiProbeCount() + probeIdx) * kDdgiRaysPerProbe;
}

// Far cascades update every 8-32 frames instead of 4: a shorter history keeps their response time bounded.
float DdgiHysteresis(uint c)
{
    // T9.7: probe rays that hit walls next to one of thousands of lights are noisy: average three times longer.
    if ((g_View.manyLightFlags & 2u) != 0u) return c == 0u ? 0.983 : 0.966;
    return c == 0u ? 0.95 : 0.9;
}

bool DdgiProbeIsNew(uint3 coord, int3 delta)
{
    const int3 prev = int3(coord) + delta;
    return any(prev < 0) || any(prev >= int3(g_View.ddgiDims.xyz));
}

int3 DdgiPushDelta()
{
    return int3(asint(PushU(6)), asint(PushU(7)), asint(PushU(8)));
}

// T9.4 probe data as the trace / atlas passes see it: a reset or newly scrolled-in probe is
// active at its start point (DdgiInitialProbeData); the probe update pass then writes its first real state.
float4 DdgiTracedProbeData(uint c, uint3 coord, bool reset)
{
    if (reset || DdgiProbeIsNew(coord, DdgiPushDelta())) return DdgiInitialProbeData(c);
    return DdgiProbeData(c, coord);
}

// ---- Pass 1: Trace 64 rays per probe ---------------------------------------------------
// push: [1] ray output UAV (StructuredBuffer<float4>), [2] probe stride, [3] probe phase,
//       [4] probe-data reset, [5] T9.4 relocation on, [6..8] origin cell delta, [10] cascade
// Probes are updated round-robin: group g handles probe g * stride + phase, so a static
// scene refreshes 1/stride of the volume per frame (stride 1 = every probe).
[numthreads(kDdgiRaysPerProbe, 1, 1)]
void DdgiTraceCS(uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID)
{
    const uint probeIdx = gid.x * max(PushU(2), 1u) + PushU(3);
    const uint rayIdx   = tid.x;
    const uint c        = DdgiPushCascade();
    const uint3 coord   = DdgiProbeCoord(probeIdx);
    const bool relocation = PushU(5) != 0u;
    // T9.4: the probe data is read here only with relocation on (traceCb binds it then, except on a reset).
    const float4 probe  = relocation ? DdgiTracedProbeData(c, coord, PushU(4) != 0u) : float4(0.0, 0.0, 0.0, 0.0);
    if (relocation && rayIdx >= DdgiRayCount(DdgiProbeStateOf(probe))) return;  // sleeping 32 / off 16 rays
    const float3 origin = DdgiProbePos(c, coord) + probe.xyz;

    const float3x3 rot = FrameRotation(g_View.frameIndex);
    const float3 dir   = DdgiRayDir(rayIdx, rot, relocation, DdgiProbeStateOf(probe));

    RaytracingAccelerationStructure tlas = ResourceDescriptorHeap[g_View.tlasSrv];
    RayDesc ray;
    ray.Origin    = origin;
    ray.Direction = dir;
    ray.TMin      = 0.01;
    ray.TMax      = 1000.0;

    RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(tlas, RAY_FLAG_NONE, 0xFF, ray);
    TRACE_RAY(q)

    float4 result;
    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        const float hitT = q.CommittedRayT();
        if (!q.CommittedTriangleFrontFace())
        {
            // Backface hit: negative distance signals probe is inside geometry.
            result = float4(0.0, 0.0, 0.0, -hitT * 0.2);
        }
        else
        {
            const float3 rad = ShadeRayHit(tlas, q.CommittedInstanceID(), q.CommittedPrimitiveIndex(),
                                           q.CommittedTriangleBarycentrics(), true, origin, dir, hitT);
            result = float4(rad, hitT);
        }
    }
    else
    {
        result = float4(SkyColor(dir) * g_View.skyZenith.w, 1000.0);
    }

    RWStructuredBuffer<float4> outRays = ResourceDescriptorHeap[PushU(1)];
    outRays[DdgiRayBase(c, probeIdx) + rayIdx] = result;
}

// Maps an octahedral tile local coordinate (0..tile-1, where 1..interior are interior)
// to the mirrored source interior coordinate for seamless bilinear border filtering.
uint2 OctBorderSource(uint2 local, uint interior)
{
    const bool left   = (local.x == 0);
    const bool right  = (local.x == interior + 1);
    const bool top    = (local.y == 0);
    const bool bottom = (local.y == interior + 1);
    if ((left || right) && (top || bottom))
    {
        return uint2(left ? interior : 1, top ? interior : 1);
    }
    if (left)   return uint2(1, interior + 1 - local.y);
    if (right)  return uint2(interior, interior + 1 - local.y);
    if (top)    return uint2(interior + 1 - local.x, 1);
    if (bottom) return uint2(interior + 1 - local.x, interior);
    return local;
}

// ---- Pass 2: Update Irradiance Atlas (10x10 per probe) ---------------------------------
// push: [1] ray buffer SRV  [2] irradiance atlas UAV  [3] resetFlag (1 on first frame)  [4] stride  [5] phase
//       [6..8] origin cell delta  [9] T9.4 probe-data reset  [10] cascade
groupshared float4 s_IrrTile[kDdgiIrrTile][kDdgiIrrTile];

[numthreads(kDdgiIrrTile, kDdgiIrrTile, 1)]
void DdgiUpdateIrrCS(uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID)
{
    const uint probeIdx = gid.x * max(PushU(4), 1u) + PushU(5);  // [4] stride, [5] phase
    const uint c        = DdgiPushCascade();
    const uint3 coord   = DdgiProbeCoord(probeIdx);
    // T9.4: the state the rays were traced with (push [9] = probe-data reset).
    const bool relocation = g_View.ddgiProbeSrv != kInvalidIndex;
    const float4 probe = DdgiTracedProbeData(c, coord, PushU(9) != 0u);
    const uint state = DdgiProbeStateOf(probe);
    const bool fresh = (uint(probe.w) & kDdgiProbeFresh) != 0u;
    // Off probes keep their rgb and get alpha 0: the sampling multiplies the weight by alpha, so the
    // state comes free with the irradiance sample (no branch, and fog needs no probe-data load).
    const bool offProbe = state == kDdgiProbeOff;
    const uint rayCount = relocation ? DdgiRayCount(state) : kDdgiRaysPerProbe;
    const uint2 tileOrigin = DdgiTileOrigin(c, coord, kDdgiIrrTile);
    const bool interior = (tid.x >= 1 && tid.x <= kDdgiIrrInterior && tid.y >= 1 && tid.y <= kDdgiIrrInterior);

    RWTexture2D<float4> irrTex = ResourceDescriptorHeap[PushU(2)];

    if (interior && offProbe)
    {
        s_IrrTile[tid.y][tid.x] = float4(irrTex[tileOrigin + tid.xy].rgb, 0.0);
    }
    else if (interior)
    {
        StructuredBuffer<float4> rays = ResourceDescriptorHeap[PushU(1)];
        const float2 oct = ((float2(tid.xy - 1) + 0.5) / float(kDdgiIrrInterior)) * 2.0 - 1.0;
        const float3 texelDir = OctDecode(oct);
        const float3x3 rot = FrameRotation(g_View.frameIndex);

        // T9.7: with many lights a few rays hit very bright spots beside a light; no ray may exceed 6x the mean.
        float cap = 1e30;
        if ((g_View.manyLightFlags & 2u) != 0u)
        {
            float sum = 0.0, n = 0.0;
            for (uint k = relocation ? kDdgiFixedRays : 0u; k < rayCount; ++k)
            {
                const float4 rayData = rays[DdgiRayBase(c, probeIdx) + k];
                if (rayData.w < 0.0) continue;
                sum += dot(rayData.rgb, float3(0.2126, 0.7152, 0.0722));
                n   += 1.0;
            }
            cap = 6.0 * sum / max(n, 1.0) + 1e-4;
        }
        float3 acc = 0.0;
        float wSum = 0.0;
        for (uint r = relocation ? kDdgiFixedRays : 0u; r < rayCount; ++r)  // T9.4: fixed rays never blend into irradiance
        {
            const float4 rayData = rays[DdgiRayBase(c, probeIdx) + r];
            if (rayData.w < 0.0) continue;  // backface
            const float3 rayDir = DdgiRayDir(r, rot, relocation, state);
            const float w = max(dot(texelDir, rayDir), 0.0);
            acc  += rayData.rgb * (w * min(1.0, cap / max(dot(rayData.rgb, float3(0.2126, 0.7152, 0.0722)), 1e-5)));
            wSum += w;
        }
        const float3 curr = sqrt(max(acc / max(wSum, 1e-4), 0.0));  // gamma 2.0 encoding
        const float hysteresis = (PushU(3) != 0 || DdgiProbeIsNew(coord, DdgiPushDelta()) || fresh) ? 0.0 : DdgiHysteresis(c);
        const float3 prev = irrTex[tileOrigin + tid.xy].rgb;
        s_IrrTile[tid.y][tid.x] = float4(lerp(curr, prev, hysteresis), 1.0);
    }
    GroupMemoryBarrierWithGroupSync();

    const uint2 src = interior ? tid.xy : OctBorderSource(tid.xy, kDdgiIrrInterior);
    irrTex[tileOrigin + tid.xy] = s_IrrTile[src.y][src.x];
}

// ---- Pass 3: Update Chebyshev Visibility Atlas (18x18 per probe) -----------------------
// push: [1] ray buffer SRV  [2] visibility atlas UAV  [3] resetFlag  [4] stride  [5] phase  [6..8] delta  [9] probe reset  [10] cascade
groupshared float2 s_VisTile[kDdgiVisTile][kDdgiVisTile];

[numthreads(kDdgiVisTile, kDdgiVisTile, 1)]
void DdgiUpdateVisCS(uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID)
{
    const uint probeIdx = gid.x * max(PushU(4), 1u) + PushU(5);  // [4] stride, [5] phase
    const uint c        = DdgiPushCascade();
    const uint3 coord   = DdgiProbeCoord(probeIdx);
    // T9.4: the state the rays were traced with (push [9] = probe-data reset).
    const bool relocation = g_View.ddgiProbeSrv != kInvalidIndex;
    const float4 probe = DdgiTracedProbeData(c, coord, PushU(9) != 0u);
    const uint state = DdgiProbeStateOf(probe);
    const bool fresh = (uint(probe.w) & kDdgiProbeFresh) != 0u;
    if (state != kDdgiProbeActive) return;  // whole group: sleeping probes keep their last active visibility
    const uint rayCount = relocation ? DdgiRayCount(state) : kDdgiRaysPerProbe;
    const uint2 tileOrigin = DdgiTileOrigin(c, coord, kDdgiVisTile);
    const bool interior = (tid.x >= 1 && tid.x <= kDdgiVisInterior && tid.y >= 1 && tid.y <= kDdgiVisInterior);

    RWTexture2D<float2> visTex = ResourceDescriptorHeap[PushU(2)];

    if (interior)
    {
        StructuredBuffer<float4> rays = ResourceDescriptorHeap[PushU(1)];
        const float2 oct = ((float2(tid.xy - 1) + 0.5) / float(kDdgiVisInterior)) * 2.0 - 1.0;
        const float3 texelDir = OctDecode(oct);
        const float3x3 rot = FrameRotation(g_View.frameIndex);
        const float maxDist = DdgiSpacing(c) * 1.5;

        float2 acc = 0.0;
        float wSum = 0.0;
        for (uint r = 0; r < rayCount; ++r)
        {
            const float4 rayData = rays[DdgiRayBase(c, probeIdx) + r];
            const float3 rayDir = DdgiRayDir(r, rot, relocation, state);
            const float w = pow(max(dot(texelDir, rayDir), 0.0), 32.0);
            const float d = min(abs(rayData.w), maxDist);
            acc  += float2(d, d * d) * w;
            wSum += w;
        }
        const float2 curr = acc / max(wSum, 1e-4);
        const float hysteresis = (PushU(3) != 0 || DdgiProbeIsNew(coord, DdgiPushDelta()) || fresh) ? 0.0 : DdgiHysteresis(c);
        const float2 prev = visTex[tileOrigin + tid.xy];
        s_VisTile[tid.y][tid.x] = lerp(curr, prev, hysteresis);
    }
    GroupMemoryBarrierWithGroupSync();

    const uint2 src = interior ? tid.xy : OctBorderSource(tid.xy, kDdgiVisInterior);
    visTex[tileOrigin + tid.xy] = s_VisTile[src.y][src.x];
}

// ---- Pass 4 (T9.4): probe relocation and classification ---------------------------------
// One thread per probe traced this frame, after the atlas updates (they need the state the rays
// were traced with). Relocation (Majercik et al. 2021, "Scaling Probe-Based Real-Time Dynamic
// Global Illumination for Production", JCGT 10(2)) from the 16 fixed rays:
//  - more than 25% back-face hits: the probe is inside geometry. Step through the nearest back
//    face plus a 0.1-spacing margin if that stays within +-0.45 spacing per axis, and mark it
//    Off (weight 0) until a trace from the new spot is clear. A probe that cannot get out
//    within that limit stays put and Off (and keeps tracing its 16 fixed rays, so it wakes up if the geometry moves).
//  - otherwise, a front face closer than 0.2 spacing pushes the probe away from it.
// Classification: a probe is Active if any traced ray hit a front face inside the box of the
// 8 cells around its grid point (the surfaces it can light), else Sleep. A probe leaving Off is
// Active + Fresh for one update so its atlas tiles restart from a full 64-ray trace.
// push: [1] ray buffer SRV  [2] probe data UAV  [3] stride  [4] phase  [5] probes this frame
//       [6..8] origin cell delta  [9] probe-data reset  [10] cascade
[numthreads(64, 1, 1)]
void DdgiProbeUpdateCS(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= PushU(5)) return;
    const uint probeIdx = dtid.x * max(PushU(3), 1u) + PushU(4);
    const uint c = DdgiPushCascade();
    const uint3 coord = DdgiProbeCoord(probeIdx);
    StructuredBuffer<float4> rays = ResourceDescriptorHeap[PushU(1)];
    RWStructuredBuffer<float4> probes = ResourceDescriptorHeap[PushU(2)];
    const uint slot = DdgiStorageIndex(c, coord);
    const bool reset = PushU(9) != 0u || DdgiProbeIsNew(coord, DdgiPushDelta());
    const float4 probe = reset ? DdgiInitialProbeData(c) : probes[slot];
    const uint state = DdgiProbeStateOf(probe);
    const float spacing = DdgiSpacing(c);
    float3 offset = probe.xyz;

    uint backCount = 0;
    float backDist = 1e30, frontDist = 1e30;
    float3 backDir = 0.0, frontDir = 0.0;
    for (uint r = 0; r < kDdgiFixedRays; ++r)
    {
        const float t = rays[DdgiRayBase(c, probeIdx) + r].w;
        const float3 dir = SphericalFibonacci(r, kDdgiFixedRays);
        if (t < 0.0)
        {
            ++backCount;
            const float d = -t * 5.0;  // the trace stores -0.2 * hitT for back faces
            if (d < backDist) { backDist = d; backDir = dir; }
        }
        else if (t < frontDist) { frontDist = t; frontDir = dir; }
    }

    // Surfaces this probe lights: any front-face hit inside +-1 spacing of its grid point.
    const uint rayCount = DdgiRayCount(state);
    const float3x3 rot = FrameRotation(g_View.frameIndex);
    bool nearSurface = false;
    for (uint k = 0; k < rayCount; ++k)
    {
        const float t = rays[DdgiRayBase(c, probeIdx) + k].w;
        if (t <= 0.0 || t > 2.0 * spacing) continue;  // back face, or too far to be inside the box
        const float3 rel = offset + DdgiRayDir(k, rot, true, state) * t;
        if (all(abs(rel) <= spacing)) { nearSurface = true; break; }
    }

    const bool inside = float(backCount) > 0.25 * float(kDdgiFixedRays);
    const float minFront = 0.2 * spacing, limit = 0.45 * spacing;
    if (inside)
    {
        // Only a step that stays within the limit: a probe too deep to get out stays put (and Off).
        const float3 target = offset + backDir * (backDist + 0.1 * spacing);
        if (all(abs(target) <= limit)) offset = target;
    }
    else if (frontDist < minFront) offset = clamp(offset - frontDir * (minFront - frontDist), -limit, limit);

    uint next = inside ? kDdgiProbeOff : (nearSurface ? kDdgiProbeActive : kDdgiProbeSleep);
    if (state == kDdgiProbeOff && next != kDdgiProbeOff) next = kDdgiProbeActive | kDdgiProbeFresh;
    probes[slot] = float4(offset, float(next));
}
