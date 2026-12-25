// =====================================================================================
// T13.4 fur in motion: one strand of every 64 is a guide and is simulated, the others bend like the guides around them.
//
// A guide has the shape of every strand, a curve with three control points. Its root moves with the skin, the other two are
// particles. Each is pulled to where the pose wants it, lags behind when the body moves, gives way to the wind, keeps its
// distance to the point before it, and stays out of the skin and of the capsules around the bones. Droop is part of the pose.
// Position based dynamics: Mueller et al. 2007. Following a goal pose, which also stands in for bending and twisting stiffness:
// Han and Harada, "Real-time Hair Simulation with Efficient Hair Style Preservation" (VRIPHYS 2012). The order root, wind,
// length, collision comes from Acheron v15's HairSim.
// What it leaves per guide is the way of its two points from the pose in strand lengths, now and last frame (FurSway).
// =====================================================================================
#include "Fur.hlsli"

struct FurGuide { float3 p1, v1, p2, v2; };                   // relative to the render origin of the frame that wrote it
struct FurCapsule { float3 a; float radius; float3 b; float pad; };
struct FurSimJob                                              // == GpuFurSim (FurSystem.cpp)
{
    float3 shift;   float dt;                                 // render origin of the last step - this one; s
    float3 wind;    float time;                               // direction x strength
    uint   fur, guides, capsules, capsuleCount;               // index, number, SRV, number
    float  stiffness, damping; uint fresh; float catches;     // 1/s of its swing, share of the critical damping
};

// Gusts that travel with the wind, 0..1.
float FurGust(float3 p, float3 wind, float time)
{
    const float2 dir = normalize(wind.xz + float2(1e-4, 0.0));
    const float along = dot(p.xz, dir), across = dot(p.xz, float2(-dir.y, dir.x));
    return saturate(0.55 + 0.25 * sin(along * 2.1 - time * 3.1) + 0.14 * sin(along * 6.7 + across * 3.0 - time * 7.3) + 0.10 * sin(across * 13.0 + p.y * 9.0 - time * 11.9));
}

float3 OutOfCapsules(FurSimJob job, float3 p, float3 base)
{
    StructuredBuffer<FurCapsule> capsules = ResourceDescriptorHeap[job.capsules];
    [loop] for (uint q = 0u; q < job.capsuleCount; ++q)
    {
        const FurCapsule c = capsules[q];
        const float3 ab = c.b - c.a;
        const float inv = 1.0 / max(dot(ab, ab), 1e-8);
        const float3 d = p - c.a - ab * saturate(dot(p - c.a, ab) * inv);
        const float dist = length(d);
        if (dist >= c.radius) continue;
        // The limb a strand grows on is never thicker than up to its root.
        const float r = min(c.radius, length(base - c.a - ab * saturate(dot(base - c.a, ab) * inv)));
        if (dist < r) p += d * ((r - dist) / max(dist, 1e-5));
    }
    return p;
}

// push: [1] job SRV  [2] state UAV  [3] sway UAV
[numthreads(64, 1, 1)]
void FurSimCS(uint id : SV_DispatchThreadID)
{
    StructuredBuffer<FurSimJob> jobs = ResourceDescriptorHeap[PushU(1)];
    const FurSimJob job = jobs[0];
    if (id >= job.guides) return;
    const FurView f = LoadFur(job.fur);
    StructuredBuffer<Instance> instances = ResourceDescriptorHeap[g_View.instanceSrv];
    StructuredBuffer<FurStrand> strands  = ResourceDescriptorHeap[f.strands];
    RWStructuredBuffer<FurGuide> guides = ResourceDescriptorHeap[PushU(2)];
    RWStructuredBuffer<FurSway> sways   = ResourceDescriptorHeap[PushU(3)];
    const Instance inst = instances[f.instance];
    const FurStrand s = strands[id * kFurChunk];
    const FurRoot root = MakeFurRoot(f, inst, s);
    const float len = max(float(s.shape >> 20) / 4095.0 * kFurMaxLength * f.lengthScale, 1e-4);
    const FurCurve rest = FurRest(f, s, root, len);
    const float l1 = max(distance(rest.p1, rest.p0), 1e-5), l2 = max(distance(rest.p2, rest.p1), 1e-5);
    const float3 n = root.normal;

    FurGuide g = guides[id];
    g.p1 += job.shift;
    g.p2 += job.shift;
    // New, or the body jumped: start from the pose. The negations also catch NaN.
    const bool fresh = job.fresh != 0u || !(distance(g.p1, rest.p1) < 0.5) || !(distance(g.p2, rest.p2) < 0.5) || !(dot(g.v1, g.v1) + dot(g.v2, g.v2) < 1e4);
    if (fresh)
    {
        g.p1 = rest.p1;
        g.p2 = rest.p2;
        g.v1 = g.v2 = 0.0;
    }
    else
    {
        const uint steps = clamp(uint(ceil(job.dt * 120.0)), 1u, 5u);
        const float h = job.dt / float(steps);
        const float3 move = root.position - FurRootBefore(f, inst, s);      // the way of the skin in this frame
        // Long hair swings slower and gives way more.
        const float w = job.stiffness * sqrt(0.03 / clamp(len, 0.008, 0.2)), k = w * w, c = 2.0 * job.damping * w;
        const float3 skin = move / job.dt;
        // Air against the fur: the wind, less the way of the body itself (a strength of 1 is a wind of 12 m/s).
        float3 air = AirOnThing(root.position, job.wind, FurGust(root.position + float3(g_View.worldTile.x, 0.0, g_View.worldTile.z), job.wind, job.time), 0.55, job.catches / 12.0) - skin / 12.0;
        air *= min(1.0, 1.5 / max(length(air), 1e-4));
        const float3 push = air * (0.75 * k * len);
        [loop] for (uint i = 0u; i < steps; ++i)
        {
            const float3 back = move * (float(i + 1u) / float(steps) - 1.0);
            const float3 base = rest.p0 + back, old1 = g.p1, old2 = g.p2;
            // Implicit in spring and drag, so no step is too long. The part near the root is stiffer.
            g.v1 = (g.v1 + h * (2.5 * k * (rest.p1 + back - g.p1) + 0.8 * push + 1.6 * c * skin)) / (1.0 + h * 1.6 * c + h * h * 2.5 * k);
            g.v2 = (g.v2 + h * (k * (rest.p2 + back - g.p2) + push + c * skin)) / (1.0 + h * c + h * h * k);
            g.p1 += g.v1 * h;
            g.p2 += g.v2 * h;
            [unroll] for (uint pass = 0u; pass < 2u; ++pass)
            {
                g.p2 = OutOfCapsules(job, g.p2, base);
                g.p1 += n * max(0.10 * l1 - dot(g.p1 - base, n), 0.0);
                g.p1 = base + normalize(g.p1 - base + n * 1e-6) * l1;
                g.p2 += n * max(0.06 * len - dot(g.p2 - base, n), 0.0);
                g.p2 = g.p1 + normalize(g.p2 - g.p1 + n * 1e-6) * l2;
            }
            g.v1 = (g.p1 - old1) / h;
            g.v2 = (g.p2 - old2) / h;
        }
    }
    guides[id] = g;
    FurSway o;
    o.now1 = (g.p1 - rest.p1) / len;
    o.now2 = (g.p2 - rest.p2) / len;
    o.before1 = fresh ? o.now1 : sways[id].now1;
    o.before2 = fresh ? o.now2 : sways[id].now2;
    sways[id] = o;
}
