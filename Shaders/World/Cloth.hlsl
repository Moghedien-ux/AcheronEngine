// =====================================================================================
// T13.5 / T23.2 cloth. One thread group simulates one cloth: its particles (at most 2048) stay in shared memory for all steps, so the
// links of a colour, the tethers, the body capsules and inner-layer constraints follow each other without a dispatch or barrier on the queue.
//
//   ClothStepCS       : a group per cloth (<= 2048 particles, 2/thread).
//   ClothStep1kCS     : same simulation code (<= 768 particles, 1/thread) to halve register pressure.
//   ClothGatherLayerCS: packs simulated inner-layer particles (pos, radius, normal, gap) for outer cloth layers
//   ClothWriteCS      : back into the skinned vertices (direct or barycentric coarse proxy + smooth LOD blend)
// =====================================================================================
#include "WorldShared.hlsli"

static const uint kClothThreads = 1024u, kClothMaxParticles = 2048u, kNoTether = 0xFFFFFFFFu, kInvalidSrv = 0xFFFFFFFFu;

struct ClothParticle
{
    uint  vertex;
    float freedom;
    uint  tether;
    float tetherLength;
    uint  fanStart, fanCount;
    float stiffness;        // T23.2: 0..1 per-particle stiffness scale (pre-baked into ClothLink at cage build)
    float bodyDistance;     // T23.2: m per-particle body margin (< 0 = component default)
};
struct ClothLink
{
    uint  ends;             // p0 (16b) | (p1 << 16)
    float rest;             // rest < 0: bending link
    float stiffMul;         // T23.2: precomputed compliance multiplier from endpoint stiffness
    float bendExtra;        // T23.2: precomputed extra bending compliance (scaled by 1/h^2)
};
struct ClothState { float3 p, v, goal, n; };                             // relative to the render origin of the frame that wrote it
struct ClothCapsule { float3 a; float radius; float3 b; float pad0; float3 beforeA; float pad1; float3 beforeB; float pad2; };
struct ClothProxyBind
{
    uint  p0p1;             // p0 (16b) | (p1 << 16)
    uint  p2Flags;          // p2 (16b) | (back << 16) | (hasRestOffset << 17)
    float b0, b1;
    float normalOffset;
    float weight;           // 0 = exact skinned pose (cut seam / pinned), 1 = proxy deformed
};
struct InnerLayerPoint
{
    float3 p;
    float  radius;          // max edge length around this inner particle
    float3 n;               // outward normal
    float  gap;             // inner layer half-thickness + safety margin
};
struct ClothJob                                                          // == GpuClothJob (ClothSystem.cpp)
{
    float4x4 world, inverse;
    float3 shift;   float dt;                                            // render origin of the last step - this one; s
    float3 wind;    float time;                                          // m/s
    float3 gravity; float scale;                                         // m/s2; of the entity
    uint   particles, vertices, colors, steps;
    uint   particleSrv, linkSrv, fanSrv, mapSrv;
    uint   stateUav, firstVertex, capsuleSrv, capsuleCount;
    float  stretch, bend, damping, drag;                                 // compliances in m/N per unit mass, 1/s, 1/s
    float  halfThickness, margin, maxDistance, backstop;                 // m
    float  friction; uint fresh; float clothBlend; float layerGap;
    uint   proxyBindSrv, innerUav, innerCount, flags;                    // flags: bit0=noCapsules, bit1=noTethers, bit2=noInner
    uint   innerStart; float catches; uint pad1, pad2;                                 // innerStart: first index in innerUav
    uint4  colorStart[9];                                                // 33 of them
};
uint ColorStart(StructuredBuffer<ClothJob> jobs, uint jobIdx, uint c)
{
    return jobs[jobIdx].colorStart[c >> 2][c & 3u];
}

groupshared float4 g_P[kClothMaxParticles];                              // place, inverse mass (32 KiB)

// Gusts that travel with the wind, 0..1.
float ClothGust(float3 p, float3 wind, float time)
{
    const float2 dir = normalize(wind.xz + float2(1e-4, 0.0));
    const float along = dot(p.xz, dir), across = dot(p.xz, float2(-dir.y, dir.x));
    return saturate(0.62 + 0.22 * sin(along * 1.3 - time * 2.3) + 0.12 * sin(along * 4.1 + across * 2.0 - time * 5.9) + 0.09 * sin(across * 7.0 + p.y * 5.0 - time * 9.7));
}

// Single shared simulation body for both ClothStepCS (1024 threads x 2/thread, <= 2048 particles) and
// ClothStep1kCS (768 threads x 1/thread, <= 768 particles): bit-identical physics with zero code duplication.
// Reads uniform job fields directly from StructuredBuffer<ClothJob> to avoid copying colorStart[9] (36 dwords)
// into per-thread local memory / VGPRs.
// push: [1] jobs SRV  [2] vertices UAV  [3] firstJob
#define DEFINE_CLOTH_STEP(ENTRY_NAME, THREADS, PER_THREAD)                                                             \
[numthreads(THREADS, 1, 1)]                                                                                            \
void ENTRY_NAME(uint t : SV_GroupThreadID, uint group : SV_GroupID)                                                    \
{                                                                                                                      \
    StructuredBuffer<ClothJob> jobs = ResourceDescriptorHeap[PushU(1)];                                                \
    const uint jobIdx = PushU(3) + group;                                                                              \
    const uint jParticles    = jobs[jobIdx].particles;                                                                 \
    const uint jColors       = jobs[jobIdx].colors;                                                                    \
    const uint jSteps        = jobs[jobIdx].steps;                                                                     \
    const uint jCapsuleCount = jobs[jobIdx].capsuleCount;                                                              \
    const uint jFlags        = jobs[jobIdx].flags;                                                                     \
    const uint jInnerUav     = jobs[jobIdx].innerUav;                                                                  \
    const uint jInnerCount   = jobs[jobIdx].innerCount;                                                                \
    const uint jInnerStart   = jobs[jobIdx].innerStart;                                                                \
    const float jDt          = jobs[jobIdx].dt;                                                                        \
    const float jTime        = jobs[jobIdx].time;                                                                      \
    const float jScale       = jobs[jobIdx].scale;                                                                     \
    const float jDamping     = jobs[jobIdx].damping;                                                                   \
    const float jDrag        = jobs[jobIdx].drag;                                                                      \
    const float jMargin      = jobs[jobIdx].margin;                                                                    \
    const float jMaxDist     = jobs[jobIdx].maxDistance;                                                               \
    const float jBackstop    = jobs[jobIdx].backstop;                                                                  \
    const float jFriction    = jobs[jobIdx].friction;                                                                  \
    const float jLayerGap    = jobs[jobIdx].layerGap;                                                                  \
    const float3 jWind       = jobs[jobIdx].wind;                                                                      \
    const float3 jGravity    = jobs[jobIdx].gravity;                                                                   \
    const bool hasWind       = dot(jWind, jWind) > 1e-8;                                                               \
    const float jCatches     = g_View.airCount.x > 0u ? jobs[jobIdx].catches : 0.0;                                    \
    const bool hasBackstop   = jBackstop < 1e5;                                                                        \
                                                                                                                       \
    StructuredBuffer<ClothParticle> particles = ResourceDescriptorHeap[jobs[jobIdx].particleSrv];                      \
    StructuredBuffer<ClothLink> links         = ResourceDescriptorHeap[jobs[jobIdx].linkSrv];                          \
    StructuredBuffer<ClothCapsule> capsules   = ResourceDescriptorHeap[jobs[jobIdx].capsuleSrv];                       \
    RWStructuredBuffer<ClothState> states     = ResourceDescriptorHeap[jobs[jobIdx].stateUav];                         \
    RWStructuredBuffer<Vertex> vertices       = ResourceDescriptorHeap[PushU(2)];                                      \
                                                                                                                       \
    const bool useCapsules = (jFlags & 1u) == 0u && jCapsuleCount > 0u;                                                \
    const bool useTethers  = (jFlags & 2u) == 0u;                                                                      \
    const bool useInner    = (jFlags & 4u) == 0u && jInnerUav != kInvalidSrv && jInnerCount > 0u;                      \
                                                                                                                       \
    uint   mine[PER_THREAD];                                                                                           \
    float  pFree[PER_THREAD], pMargin[PER_THREAD], pTetherLim[PER_THREAD];                                             \
    uint   pTether[PER_THREAD];                                                                                        \
    float3 from[PER_THREAD], to[PER_THREAD], old[PER_THREAD], v[PER_THREAD], n[PER_THREAD], outward[PER_THREAD];       \
    uint2  close[PER_THREAD];                                                                                          \
    uint2  nearInner[PER_THREAD];                                                                                      \
    uint k;                                                                                                            \
    {                                                                                                                  \
        const float4x4 jWorld   = jobs[jobIdx].world;                                                                  \
        const float3   jShift   = jobs[jobIdx].shift;                                                                  \
        const uint     jFirstV  = jobs[jobIdx].firstVertex;                                                            \
        const uint     jFresh   = jobs[jobIdx].fresh;                                                                  \
        [unroll] for (k = 0u; k < PER_THREAD; ++k)                                                                     \
        {                                                                                                              \
            mine[k]       = t + k * THREADS;                                                                           \
            pFree[k]      = pMargin[k] = pTetherLim[k] = 0.0;                                                          \
            pTether[k]    = kNoTether;                                                                                 \
            from[k]       = to[k] = old[k] = v[k] = n[k] = outward[k] = 0.0;                                           \
            close[k]      = 0u;                                                                                        \
            nearInner[k]  = uint2(0xFFFFFFFFu, 0xFFFFFFFFu);                                                           \
            if (mine[k] >= jParticles) continue;                                                                       \
            const ClothParticle qp = particles[mine[k]];                                                               \
            pFree[k]      = qp.freedom;                                                                                \
            pMargin[k]    = (qp.bodyDistance >= 0.0 ? qp.bodyDistance : jMargin) * saturate(qp.freedom * 2.0);         \
            pTether[k]    = qp.tether;                                                                                 \
            pTetherLim[k] = qp.tetherLength * jScale * 1.01;                                                           \
            const Vertex pose = vertices[jFirstV + qp.vertex];                                                         \
            to[k]      = mul(float4(pose.position, 1.0), jWorld).xyz;                                                  \
            outward[k] = normalize(mul(float4(pose.normal, 0.0), jWorld).xyz);                                         \
            ClothState s = states[mine[k]];                                                                            \
            s.p    += jShift;                                                                                          \
            s.goal += jShift;                                                                                          \
            if (jFresh != 0u || !(distance(s.goal, to[k]) < 1.5) || !(distance(s.p, to[k]) < 20.0) || !(dot(s.v, s.v) < 1e4)) \
            {                                                                                                          \
                s.p = s.goal = to[k];                                                                                  \
                s.v = 0.0;                                                                                             \
                s.n = outward[k];                                                                                      \
            }                                                                                                          \
            from[k] = s.goal;                                                                                          \
            v[k]    = s.v;                                                                                             \
            n[k]    = s.n;                                                                                             \
            g_P[mine[k]] = float4(s.p, pFree[k] > 0.0 ? 1.0 : 0.0);                                                    \
            const float travel = 0.16 + length(v[k]) * jDt;                                                            \
            if (useCapsules && pFree[k] > 0.0)                                                                         \
            {                                                                                                          \
                [loop] for (uint m = 0u; m < jCapsuleCount; ++m)                                                       \
                {                                                                                                      \
                    const ClothCapsule o = capsules[m];                                                                \
                    const float3 ab = o.b - o.a;                                                                       \
                    const float d = distance(s.p, o.a + ab * saturate(dot(s.p - o.a, ab) / max(dot(ab, ab), 1e-8)));   \
                    if (d < o.radius + pMargin[k] + travel + max(distance(o.a, o.beforeA), distance(o.b, o.beforeB)))  \
                        close[k][m >> 5] |= 1u << (m & 31u);                                                           \
                }                                                                                                      \
            }                                                                                                          \
            if (useInner && pFree[k] > 0.0)                                                                            \
            {                                                                                                          \
                RWStructuredBuffer<InnerLayerPoint> innerPts = ResourceDescriptorHeap[jInnerUav];                      \
                float4 bestD2 = float4(1e9, 1e9, 1e9, 1e9);                                                            \
                uint4  bestId = uint4(0xFFFFu, 0xFFFFu, 0xFFFFu, 0xFFFFu);                                             \
                const float searchR = 0.25 + travel;                                                                   \
                const float searchR2 = searchR * searchR;                                                              \
                [loop] for (uint m = 0u; m < jInnerCount; ++m)                                                         \
                {                                                                                                      \
                    const float3 dp = s.p - innerPts[jInnerStart + m].p;                                               \
                    const float d2 = dot(dp, dp);                                                                      \
                    if (d2 >= searchR2 || d2 >= bestD2.w) continue;                                                    \
                    if (d2 < bestD2.x)      { bestD2 = float4(d2, bestD2.xyz); bestId = uint4(m, bestId.xyz); }        \
                    else if (d2 < bestD2.y) { bestD2.yzw = float3(d2, bestD2.yz); bestId.yzw = uint3(m, bestId.yz); }  \
                    else if (d2 < bestD2.z) { bestD2.zw = float2(d2, bestD2.z); bestId.zw = uint2(m, bestId.z); }      \
                    else                    { bestD2.w = d2; bestId.w = m; }                                           \
                }                                                                                                      \
                nearInner[k] = uint2((bestId.x & 0xFFFFu) | ((bestId.y & 0xFFFFu) << 16),                              \
                                     (bestId.z & 0xFFFFu) | ((bestId.w & 0xFFFFu) << 16));                             \
            }                                                                                                          \
        }                                                                                                              \
    }                                                                                                                  \
    GroupMemoryBarrierWithGroupSync();                                                                                 \
                                                                                                                       \
    const float h = jDt / float(jSteps);                                                                               \
    const float invH2 = 1.0 / (h * h);                                                                                 \
    const float stretch = jobs[jobIdx].stretch * invH2, bend = jobs[jobIdx].bend * invH2;                              \
    const float invSteps = 1.0 / float(jSteps);                                                                        \
    const float invDamp = 1.0 / (1.0 + h * jDamping);                                                                  \
    const float stepFriction = 1.0 - pow(max(1.0 - jFriction, 1e-4), (jDt * 60.0) * invSteps);                         \
    [loop] for (uint step = 0u; step < jSteps; ++step)                                                                 \
    {                                                                                                                  \
        const float fPrev = float(step) * invSteps;                                                                    \
        const float f     = float(step + 1u) * invSteps;                                                               \
        [unroll] for (k = 0u; k < PER_THREAD; ++k)                                                                     \
        {                                                                                                              \
            if (mine[k] >= jParticles) continue;                                                                       \
            old[k] = g_P[mine[k]].xyz;                                                                                 \
            if (pFree[k] <= 0.0) { g_P[mine[k]].xyz = lerp(from[k], to[k], f); continue; }                             \
            const float3 vPose = (to[k] - from[k]) / jDt;                                                              \
            float3 air = -v[k];                                                                                        \
            if (hasWind || jCatches > 0.0)                                                                             \
                air += AirOnThing(old[k], jWind, hasWind ? ClothGust(old[k] + float3(g_View.worldTile.x, 0.0, g_View.worldTile.z), jWind, jTime) : 0.0, 0.62, jCatches); \
            const float3 push = n[k] * dot(n[k], air) + 0.08 * air;                                                    \
            v[k] = vPose + ((v[k] - vPose) + h * (jGravity + jDrag * push)) * invDamp;                                 \
            float3 p = old[k] + h * v[k];                                                                              \
                                                                                                                       \
            uint2 leftPre = close[k];                                                                                  \
            [loop] while (any(leftPre != 0u))                                                                          \
            {                                                                                                          \
                const uint word = leftPre.x != 0u ? 0u : 1u, bit = firstbitlow(leftPre[word]);                         \
                leftPre[word] &= leftPre[word] - 1u;                                                                   \
                const ClothCapsule s = capsules[word * 32u + bit];                                                     \
                const float3 a = lerp(s.beforeA, s.a, f), ab = lerp(s.beforeB, s.b, f) - a;                            \
                const float along = saturate(dot(p - a, ab) / max(dot(ab, ab), 1e-8));                                 \
                const float3 closest = a + ab * along;                                                                 \
                const float3 d = p - closest;                                                                          \
                const float d2 = dot(d, d), reach = s.radius + pMargin[k];                                             \
                if (d2 >= reach * reach) continue;                                                                     \
                const float dist = sqrt(d2);                                                                           \
                const float3 aPrev = lerp(s.beforeA, s.a, fPrev), abPrev = lerp(s.beforeB, s.b, fPrev) - aPrev;        \
                const float alongPrev = saturate(dot(old[k] - aPrev, abPrev) / max(dot(abPrev, abPrev), 1e-8));        \
                const float3 dPrev = old[k] - (aPrev + abPrev * alongPrev);                                            \
                float3 dir = dist > 1e-5 ? (d / dist) : outward[k];                                                    \
                const float minPrev2 = (s.radius * 0.35) * (s.radius * 0.35);                                          \
                if (dot(d, dPrev) < 0.0 && dot(dPrev, dPrev) > minPrev2) dir = normalize(dPrev);                       \
                p = closest + dir * reach;                                                                             \
                const float3 limb = lerp(s.a - s.beforeA, s.b - s.beforeB, along) * invSteps;                          \
                const float3 slip = p - old[k] - limb;                                                                 \
                const float  outN = dot(slip, dir);                                                                    \
                p -= (slip - dir * outN) * stepFriction;                                                               \
                if (outN > 0.0) old[k] += dir * outN;                                                         \
            }                                                                                                          \
            g_P[mine[k]].xyz = p;                                                                                      \
        }                                                                                                              \
        GroupMemoryBarrierWithGroupSync();                                                                             \
                                                                                                                       \
        const float linkRelax = (step + 1u == jSteps) ? 0.45 : 1.0;                                                    \
        uint cStart = ColorStart(jobs, jobIdx, 0u);                                                                    \
        [loop] for (uint c = 0u; c < jColors; ++c)                                                                     \
        {                                                                                                              \
            const uint cEnd = ColorStart(jobs, jobIdx, c + 1u);                                                        \
            const uint i = cStart + t;                                                                                 \
            if (i < cEnd)                                                                                              \
            {                                                                                                          \
                const ClothLink l = links[i];                                                                          \
                const uint a = l.ends & 0xFFFFu, b = l.ends >> 16;                                                     \
                const float4 pa = g_P[a], pb = g_P[b];                                                                 \
                const float3 d = pb.xyz - pa.xyz;                                                                      \
                const float len = max(length(d), 1e-6), w = pa.w + pb.w;                                               \
                const float comp = (l.rest < 0.0 ? bend : stretch) * l.stiffMul + l.bendExtra * invH2;                 \
                const float3 move = d * ((linkRelax * (len - abs(l.rest) * jScale)) / (len * (w + comp)));             \
                g_P[a].xyz = pa.xyz + pa.w * move;                                                                     \
                g_P[b].xyz = pb.xyz - pb.w * move;                                                                     \
            }                                                                                                          \
            cStart = cEnd;                                                                                             \
            GroupMemoryBarrierWithGroupSync();                                                                         \
        }                                                                                                              \
                                                                                                                       \
        [unroll] for (k = 0u; k < PER_THREAD; ++k)                                                                     \
        {                                                                                                              \
            if (mine[k] >= jParticles || pFree[k] <= 0.0) continue;                                                    \
            float3 p = g_P[mine[k]].xyz;                                                                               \
            if (useTethers && pTether[k] != kNoTether)                                                                 \
            {                                                                                                          \
                const float3 anchor = g_P[pTether[k]].xyz, d = p - anchor;                                             \
                const float len = length(d);                                                                           \
                if (len > pTetherLim[k]) p = anchor + d * (pTetherLim[k] / len);                                       \
            }                                                                                                          \
            if (pFree[k] < 1.0 || hasBackstop)                                                                         \
            {                                                                                                          \
                const float3 goal = lerp(from[k], to[k], f);                                                           \
                if (pFree[k] < 1.0)                                                                                    \
                {                                                                                                      \
                    const float3 d = p - goal;                                                                         \
                    const float limit = pFree[k] * jMaxDist, len = length(d);                                          \
                    if (len > limit) p = goal + d * (limit / len);                                                     \
                }                                                                                                      \
                if (hasBackstop) p += outward[k] * max(-jBackstop - dot(p - goal, outward[k]), 0.0);                   \
            }                                                                                                          \
            if (step + 1u == jSteps)                                                                                   \
            {                                                                                                          \
                const float hardMargin = min(pMargin[k], 0.004);                                                       \
                uint2 left = close[k];                                                                                 \
                [loop] while (any(left != 0u))                                                                         \
                {                                                                                                      \
                    const uint word = left.x != 0u ? 0u : 1u, bit = firstbitlow(left[word]);                           \
                    left[word] &= left[word] - 1u;                                                                     \
                    const ClothCapsule s = capsules[word * 32u + bit];                                                 \
                    const float3 a = s.a, ab = s.b - a;                                                                \
                    const float along = saturate(dot(p - a, ab) / max(dot(ab, ab), 1e-8));                             \
                    const float3 closest = a + ab * along;                                                             \
                    const float3 d = p - closest;                                                                      \
                    const float d2 = dot(d, d), reach = s.radius + hardMargin;                                         \
                    if (d2 >= reach * reach) continue;                                                                 \
                    const float dist = sqrt(d2);                                                                       \
                    const float3 aPrev = lerp(s.beforeA, s.a, fPrev), abPrev = lerp(s.beforeB, s.b, fPrev) - aPrev;    \
                    const float alongPrev = saturate(dot(old[k] - aPrev, abPrev) / max(dot(abPrev, abPrev), 1e-8));    \
                    const float3 dPrev = old[k] - (aPrev + abPrev * alongPrev);                                        \
                    float3 up = dist > 1e-5 ? (d / dist) : outward[k];                                                 \
                    const float minPrev2 = (s.radius * 0.35) * (s.radius * 0.35);                                      \
                    if (dot(d, dPrev) < 0.0 && dot(dPrev, dPrev) > minPrev2) up = normalize(dPrev);                    \
                    old[k] += closest + up * reach - p; \
                    p = closest + up * reach;                                                                          \
                }                                                                                                      \
            }                                                                                                          \
            if (useInner)                                                                                              \
            {                                                                                                          \
                RWStructuredBuffer<InnerLayerPoint> innerPts = ResourceDescriptorHeap[jInnerUav];                      \
                [unroll] for (uint ii = 0u; ii < 4u; ++ii)                                                             \
                {                                                                                                      \
                    const uint packed = nearInner[k][ii >> 1];                                                         \
                    const uint off = (ii & 1u) != 0u ? (packed >> 16) : (packed & 0xFFFFu);                            \
                    if (off == 0xFFFFu) break;                                                                         \
                    const InnerLayerPoint ip = innerPts[jInnerStart + off];                                            \
                    const float3 rel = p - ip.p;                                                                       \
                    const float dN = dot(rel, ip.n);                                                                   \
                    const float3 tang = rel - ip.n * dN;                                                               \
                    const float need = ip.gap + jLayerGap;                                                             \
                    if (dot(tang, tang) < (ip.radius * 1.45 + 0.02) * (ip.radius * 1.45 + 0.02) && dN < need && dN > -0.14) \
                    {                                                                                                  \
                        p += ip.n * (need - dN);                                                                       \
                        const float3 slip = p - old[k];                                                                \
                        p -= (slip - ip.n * dot(slip, ip.n)) * (jFriction * 0.5);                                      \
                    }                                                                                                  \
                }                                                                                                      \
            }                                                                                                          \
            g_P[mine[k]].xyz = p;                                                                                      \
        }                                                                                                              \
        GroupMemoryBarrierWithGroupSync();                                                                             \
        [unroll] for (k = 0u; k < PER_THREAD; ++k)                                                                     \
        {                                                                                                              \
            if (mine[k] >= jParticles) continue;                                                                       \
            v[k] = (g_P[mine[k]].xyz - old[k]) / h;                                                                    \
            v[k] *= min(1.0, 20.0 / max(length(v[k]), 1e-3));                                                          \
        }                                                                                                              \
    }                                                                                                                  \
                                                                                                                       \
    StructuredBuffer<uint> fan = ResourceDescriptorHeap[jobs[jobIdx].fanSrv];                                          \
    [unroll] for (k = 0u; k < PER_THREAD; ++k)                                                                         \
    {                                                                                                                  \
        if (mine[k] >= jParticles) continue;                                                                           \
        const ClothParticle qp = particles[mine[k]];                                                                   \
        const float3 p = g_P[mine[k]].xyz;                                                                             \
        float3 fn = 0.0;                                                                                               \
        [loop] for (uint fi = 0u; fi < qp.fanCount; ++fi)                                                              \
        {                                                                                                              \
            const uint f = fan[qp.fanStart + fi];                                                                      \
            fn += cross(g_P[f & 0xFFFFu].xyz - p, g_P[f >> 16].xyz - p);                                               \
        }                                                                                                              \
        const float flen = length(fn);                                                                                 \
        ClothState s;                                                                                                  \
        s.p    = p;                                                                                                    \
        s.v    = v[k];                                                                                                 \
        s.goal = to[k];                                                                                                \
        s.n    = flen > 1e-12 ? (fn / flen) : n[k];                                                                    \
        states[mine[k]] = s;                                                                                           \
    }                                                                                                                  \
}

DEFINE_CLOTH_STEP(ClothStepCS, 1024u, 2u)
DEFINE_CLOTH_STEP(ClothStep1kCS, 768u, 1u)

// T23.2: Packs simulated inner-layer particles into a compact buffer for outer cloth layers.
// push: [1] jobs SRV  [2] innerOut UAV  [3] job  [4] outOffset
[numthreads(64, 1, 1)]
void ClothGatherLayerCS(uint id : SV_DispatchThreadID)
{
    StructuredBuffer<ClothJob> jobs = ResourceDescriptorHeap[PushU(1)];
    const ClothJob j = jobs[PushU(3)];
    if (id >= j.particles) return;
    StructuredBuffer<ClothParticle> particles = ResourceDescriptorHeap[j.particleSrv];
    StructuredBuffer<uint> fan                = ResourceDescriptorHeap[j.fanSrv];
    RWStructuredBuffer<ClothState> states     = ResourceDescriptorHeap[j.stateUav];
    RWStructuredBuffer<InnerLayerPoint> outBuf = ResourceDescriptorHeap[PushU(2)];

    const ClothParticle q = particles[id];
    const ClothState s = states[id];
    float maxR = 0.025;
    [loop] for (uint i = 0u; i < q.fanCount; ++i)
    {
        const uint f = fan[q.fanStart + i];
        maxR = max(maxR, distance(s.p, states[f & 0xFFFFu].p));
        maxR = max(maxR, distance(s.p, states[f >> 16].p));
    }
    InnerLayerPoint pt;
    pt.p      = s.p;
    pt.radius = clamp(maxR, 0.015, 0.25);
    pt.n      = dot(s.n, s.n) > 1e-8 ? normalize(s.n) : float3(0.0, 0.0, 1.0);
    pt.gap    = max(j.halfThickness, 0.002) + 0.002;
    outBuf[PushU(4) + id] = pt;
}

// push: [1] jobs SRV  [2] vertices UAV  [3] job
[numthreads(64, 1, 1)]
void ClothWriteCS(uint id : SV_DispatchThreadID)
{
    StructuredBuffer<ClothJob> jobs = ResourceDescriptorHeap[PushU(1)];
    const ClothJob j = jobs[PushU(3)];
    if (id >= j.vertices) return;
    RWStructuredBuffer<ClothState> states = ResourceDescriptorHeap[j.stateUav];
    RWStructuredBuffer<Vertex> vertices   = ResourceDescriptorHeap[PushU(2)];
    Vertex o = vertices[j.firstVertex + id];

    float3 simLocalPos;
    float3 simLocalN;
    float  blend = j.clothBlend;

    if (j.proxyBindSrv == kInvalidSrv)
    {
        // Direct T13.5 path
        StructuredBuffer<uint> map = ResourceDescriptorHeap[j.mapSrv];
        const uint m = map[id];
        const ClothState s = states[m & 0x7FFFFFFFu];
        const float3 n = (m >> 31) != 0u ? -s.n : s.n;
        simLocalN   = normalize(mul(float4(n, 0.0), j.inverse).xyz);
        simLocalPos = mul(float4(s.p + n * j.halfThickness, 1.0), j.inverse).xyz;
    }
    else
    {
        // T23.2 barycentric coarse-proxy / thick-shell path
        StructuredBuffer<ClothProxyBind> binds = ResourceDescriptorHeap[j.proxyBindSrv];
        const ClothProxyBind b = binds[id];
        blend *= b.weight;
        if (blend <= 1e-5) return;  // pinned / cut seam: exact skinned pose (0 mm seam)
        const uint p0 = b.p0p1 & 0xFFFFu, p1 = b.p0p1 >> 16, p2 = b.p2Flags & 0xFFFFu;
        const bool back = ((b.p2Flags >> 16) & 1u) != 0u;
        const bool hasRestOff = ((b.p2Flags >> 17) & 1u) != 0u;
        const float b2 = 1.0 - b.b0 - b.b1;
        const ClothState s0 = states[p0], s1 = states[p1], s2 = states[p2];
        const float3 wp = s0.p * b.b0 + s1.p * b.b1 + s2.p * b2;
        const float3 wnRaw = s0.n * b.b0 + s1.n * b.b1 + s2.n * b2;
        const float3 wn = dot(wnRaw, wnRaw) > 1e-10 ? normalize(wnRaw) : s0.n;
        const float off = hasRestOff ? (b.normalOffset * j.scale) : ((back ? -1.0 : 1.0) * j.halfThickness);
        const float3 outN = back ? -wn : wn;
        simLocalPos = mul(float4(wp + wn * off, 1.0), j.inverse).xyz;
        simLocalN   = normalize(mul(float4(outN, 0.0), j.inverse).xyz);
    }

    if (blend < 0.9999)
    {
        o.position = lerp(o.position, simLocalPos, blend);
        const float3 bn = lerp(o.normal, simLocalN, blend);
        simLocalN = dot(bn, bn) > 1e-8 ? normalize(bn) : simLocalN;
    }
    else
    {
        o.position = simLocalPos;
    }
    const float3 along = o.tangent.xyz - simLocalN * dot(o.tangent.xyz, simLocalN);
    o.normal      = simLocalN;
    o.tangent.xyz = dot(along, along) > 1e-6 ? normalize(along) : normalize(cross(simLocalN, float3(0.31, 0.89, 0.33)));
    vertices[j.firstVertex + id] = o;
}
