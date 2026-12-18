// Acheron Engine 9.0 — Real-Time GPU Strand-Based Hair Physics Simulation (cs_6_0)
// Simulates up to 512 strands x 8 segments (4,096 Verlet particles) entirely on the GPU
// with Head-Bone Pinning, Gravity, Turbulent Wind, Head-Sphere Collision & Length Constraints!

struct HairParticle
{
    float3 pos;
    float  invMass;
    float3 prevPos;
    float  restLen;
};

cbuffer HairSimCB : register(b0)
{
    row_major float4x4 gHeadWorld;
    float4 gSimParams;       // x: dt, y: elapsedTime, z: windStrength, w: resetFlag (>0.5 initializes)
    float4 gHeadSphere;      // xyz: head collision sphere center (world), w: radius
    float4 gStrandConfig;    // x: strandCount, y: segmentsPerStrand, z: strandLength, w: damping
    float4 gWindCenterAndScale; // xy: windFieldCenterXZ, z: windFieldScale, w: unused
};

RWStructuredBuffer<HairParticle> gParticles : register(u0);
Texture2D<float4>                gWindField : register(t0);
SamplerState                     gLinearClamp : register(s0);

float Hash11(float p)
{
    p = frac(p * 0.1031);
    p *= p + 33.33;
    p *= p + p;
    return frac(p);
}

[numthreads(64, 1, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID)
{
    uint strandIdx   = dtid.x;
    uint strandCount = (uint)(gStrandConfig.x + 0.5);
    uint segCount    = min((uint)(gStrandConfig.y + 0.5), 16u);
    if (strandIdx >= strandCount || segCount < 2u) return;

    float h0 = Hash11(float(strandIdx) * 1.17 + 0.31);
    float h1 = Hash11(float(strandIdx) * 3.73 + 7.19);
    float h2 = Hash11(float(strandIdx) * 5.91 + 2.47);

    // Sculpted flowing high ponytail crown anchored cleanly behind the helmet crest with dramatic silhouette sweep!
    float ringAng = h0 * 6.2831853;
    float ringRad = sqrt(h1) * 0.075;
    float3 localRoot = float3(cos(ringAng) * ringRad, 0.12 + sin(ringAng) * ringRad * 0.65, -0.14);
    float3 localOut  = normalize(float3(0.28 + cos(ringAng) * 0.36, 0.24 - h1 * 0.28, -0.90));

    float3 worldRoot = mul(float4(localRoot, 1.0), gHeadWorld).xyz;
    float3 worldDir  = normalize(mul(float4(localOut, 0.0), gHeadWorld).xyz);

    float totalLen = gStrandConfig.z * (0.82 + 0.36 * h2);
    float segLen   = totalLen / float(segCount - 1u);
    uint  baseIdx  = strandIdx * segCount;

    // Reset / Initialize rest pose on frame 0 or teleport
    if (gSimParams.w > 0.5)
    {
        [loop]
        for (uint s = 0; s < segCount; ++s)
        {
            float t = float(s) / float(segCount - 1u);
            float3 p = worldRoot + worldDir * (t * totalLen) + float3(0.0, -0.22 * t * t, 0.0);
            HairParticle hp;
            hp.pos     = p;
            hp.prevPos = p;
            hp.invMass = (s == 0u) ? 0.0 : 1.0;
            hp.restLen = segLen;
            gParticles[baseIdx + s] = hp;
        }
        return;
    }

    float dt = clamp(gSimParams.x, 0.001, 0.033);
    float timeSec = gSimParams.y;
    float windStr = gSimParams.z;
    float damp    = clamp(gStrandConfig.w, 0.80, 0.995);

    // Load strand into fast thread-local registers
    float3 pos[16];
    float3 prevPos[16];
    [loop]
    for (uint s = 0; s < segCount; ++s)
    {
        HairParticle hp = gParticles[baseIdx + s];
        pos[s]     = hp.pos;
        prevPos[s] = hp.prevPos;
    }

    // If the character teleported > 3m in one frame, snap hair smoothly to new head root
    if (length(pos[0] - worldRoot) > 3.0)
    {
        float3 delta = worldRoot - pos[0];
        [loop]
        for (uint s = 0; s < segCount; ++s)
        {
            pos[s]     += delta;
            prevPos[s] += delta;
        }
    }

    // Pin root & integrate Verlet physics + turbulent mountain wind on free segments
    pos[0]     = worldRoot;
    prevPos[0] = worldRoot;

    float2 wUv = (worldRoot.xz - gWindCenterAndScale.xy) / 160.0 + 0.5;
    float4 wf = (wUv.x > 0.01 && wUv.x < 0.99 && wUv.y > 0.01 && wUv.y < 0.99)
        ? gWindField.SampleLevel(gLinearClamp, wUv, 0)
        : float4(0.0, 0.0, 0.0, 0.0);

    float3 windBase = float3(
        wf.x * 1.15 + sin(timeSec * 2.4 + h0 * 6.28) * 1.15 + cos(timeSec * 4.7 + float(strandIdx) * 0.21) * 0.45,
        sin(timeSec * 3.1 + h1 * 6.28) * 0.35 + wf.w * 0.85,
        wf.y * 1.15 + cos(timeSec * 1.9 + h2 * 6.28) * 1.00) * windStr;

    [loop]
    for (uint s = 1; s < segCount; ++s)
    {
        float t = float(s) / float(segCount - 1u);
        float3 vel = (pos[s] - prevPos[s]) * damp;
        prevPos[s] = pos[s];

        float3 gravity = float3(0.0, -9.81, 0.0);
        // Gentle shape-preserving guide pull near root so the ponytail arches gracefully out of the crown
        float3 guideTarget = worldRoot + worldDir * (t * totalLen) + float3(0.0, -0.35 * t * t, 0.0);
        float3 guideForce  = (guideTarget - pos[s]) * (18.0 * (1.0 - t) * (1.0 - t));

        float3 accel = gravity + windBase * (0.45 + 0.85 * t) + guideForce;
        pos[s] += vel + accel * (dt * dt);
    }

    // 4 fast distance-constraint + head-collision iterations in registers (zero VRAM traffic!)
    float3 headCenter = gHeadSphere.xyz;
    float  headRad    = gHeadSphere.w;

    [unroll]
    for (int iter = 0; iter < 4; ++iter)
    {
        pos[0] = worldRoot;
        [loop]
        for (uint s = 1; s < segCount; ++s)
        {
            float3 diff = pos[s] - pos[s - 1];
            float d = max(length(diff), 1e-5);
            float corr = (d - segLen) / d;
            if (s == 1u)
            {
                pos[s] -= diff * corr;
            }
            else
            {
                pos[s - 1] += diff * (corr * 0.35);
                pos[s]     -= diff * (corr * 0.65);
            }

            // Push strand outside character head/collar collision sphere
            float3 toP = pos[s] - headCenter;
            float distH = length(toP);
            if (distH < headRad && distH > 1e-4)
            {
                pos[s] = headCenter + (toP / distH) * headRad;
            }
        }
    }

    // Commit simulated strand back to GPU buffer
    [loop]
    for (uint s = 0; s < segCount; ++s)
    {
        HairParticle hp;
        hp.pos     = pos[s];
        hp.prevPos = prevPos[s];
        hp.invMass = (s == 0u) ? 0.0 : 1.0;
        hp.restLen = segLen;
        gParticles[baseIdx + s] = hp;
    }
}
