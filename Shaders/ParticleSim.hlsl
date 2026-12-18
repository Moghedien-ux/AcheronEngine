// Acheron Engine 22.0 — GPU Compute Particle Simulation w/ 3D Curl Turbulence, Wind Advection & Depth Collisions (cs_6_0)

struct GpuSimParticle
{
    float4 posAndAge;    // xyz: world pos, w: age
    float4 velAndLife;   // xyz: velocity, w: lifetime
    float4 colorStart;   // rgba: linear HDR color & base alpha
    float4 sizeAndFlags; // x: baseSize, y: rotation, z: rotSpeed, w: softness
};

struct GpuParticleInstance
{
    float4 posAndSize;   // xyz: world pos, w: billboard radius
    float4 color;        // rgba: HDR linear color + opacity
    float4 rotAndShape;  // x: rotation rad, y: softness, z: stretch, w: pad
};

cbuffer ParticleSimCB : register(b0)
{
    row_major float4x4 gSimViewProj;
    row_major float4x4 gSimInvViewProj;
    float4 gSimCamPosAndDt;        // xyz: camPos, w: dt
    float4 gSimTimeAndWind;        // x: elapsedTime, y: windStrength, z: resetFlag, w: activeCount
    float4 gSimWindCenterAndScale; // xy: windCenterXZ, z: invWindSpan, w: turbulenceStrength
    float4 gSimSpawnOriginAndRad;  // xyz: spawnOrigin, w: spawnRadius
    float4 gSimBaseColorAndMode;   // rgb: ambientTint, w: gravityY
    float4 gSimScreenSizeAndDepth; // xy: invScreenW/H, z: restitution, w: collisionEnable
};

Texture2D<float>                       gSceneDepth    : register(t0);
Texture2D<float4>                      gWindField     : register(t1);
RWStructuredBuffer<GpuSimParticle>     gSimParticles  : register(u0);
RWStructuredBuffer<GpuParticleInstance> gOutInstances : register(u1);
SamplerState                           gLinearClamp   : register(s0);

float SimHash11(float p)
{
    p = frac(p * 0.1031);
    p *= p + 33.33;
    p *= p + p;
    return frac(p);
}

float SimHash31(float3 p)
{
    p = frac(p * float3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yxz + 33.33);
    return frac((p.x + p.y) * p.z);
}

float SimNoise3D(float3 p)
{
    float3 i = floor(p);
    float3 f = frac(p);
    float3 u = f * f * (3.0 - 2.0 * f);

    float n000 = SimHash31(i + float3(0.0, 0.0, 0.0));
    float n100 = SimHash31(i + float3(1.0, 0.0, 0.0));
    float n010 = SimHash31(i + float3(0.0, 1.0, 0.0));
    float n110 = SimHash31(i + float3(1.0, 1.0, 0.0));
    float n001 = SimHash31(i + float3(0.0, 0.0, 1.0));
    float n101 = SimHash31(i + float3(1.0, 0.0, 1.0));
    float n011 = SimHash31(i + float3(0.0, 1.0, 1.0));
    float n111 = SimHash31(i + float3(1.0, 1.0, 1.0));

    float nx00 = lerp(n000, n100, u.x);
    float nx10 = lerp(n010, n110, u.x);
    float nx01 = lerp(n001, n101, u.x);
    float nx11 = lerp(n011, n111, u.x);
    return lerp(lerp(nx00, nx10, u.y), lerp(nx01, nx11, u.y), u.z);
}

float3 SimPotential3D(float3 p)
{
    return float3(
        SimNoise3D(p + float3( 0.0,  0.0,  0.0)),
        SimNoise3D(p + float3(31.4, 17.2, 53.1)),
        SimNoise3D(p + float3(73.9, 41.7, 11.8))
    );
}

float3 ComputeCurl3D(float3 p)
{
    const float eps = 0.08;
    float3 dx = (SimPotential3D(p + float3(eps, 0.0, 0.0)) - SimPotential3D(p - float3(eps, 0.0, 0.0))) / (2.0 * eps);
    float3 dy = (SimPotential3D(p + float3(0.0, eps, 0.0)) - SimPotential3D(p - float3(0.0, eps, 0.0))) / (2.0 * eps);
    float3 dz = (SimPotential3D(p + float3(0.0, 0.0, eps)) - SimPotential3D(p - float3(0.0, 0.0, eps))) / (2.0 * eps);
    // curl(Psi) = (dPz/dy - dPy/dz, dPx/dz - dPz/dx, dPy/dx - dPx/dy)
    return float3(dy.z - dz.y, dz.x - dx.z, dx.y - dy.x);
}

float3 ReconstructDepthWorld(float2 uv, float depth)
{
    float4 ndc = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0);
    float4 wp  = mul(ndc, gSimInvViewProj);
    return wp.xyz / max(abs(wp.w), 1e-5) * (wp.w >= 0.0 ? 1.0 : -1.0);
}

void RespawnParticle(uint idx, out GpuSimParticle p)
{
    float seed = float(idx) * 1.37 + gSimTimeAndWind.x * 13.7;
    float h0 = SimHash11(seed + 0.13);
    float h1 = SimHash11(seed + 1.71);
    float h2 = SimHash11(seed + 3.49);
    float h3 = SimHash11(seed + 7.19);
    float h4 = SimHash11(seed + 11.83);

    float  rad   = max(gSimSpawnOriginAndRad.w, 6.0);
    float  ang   = h0 * 6.28318530718;
    float  rFrac = sqrt(h1);
    float3 offset = float3(
        cos(ang) * rFrac * rad,
        (h2 - 0.15) * (rad * 0.42),
        sin(ang) * rFrac * rad
    );
    float3 pos = gSimSpawnOriginAndRad.xyz + offset;

    float life = lerp(4.0, 8.5, h3);
    float age  = (gSimTimeAndWind.z > 0.5) ? (h4 * life) : 0.0;
    float3 vel = float3((h1 - 0.5) * 0.45, lerp(-0.35, 0.25, h2), (h4 - 0.5) * 0.45);

    float tintMod = lerp(0.85, 1.18, h0);
    p.posAndAge    = float4(pos, age);
    p.velAndLife   = float4(vel, life);
    p.colorStart   = float4(gSimBaseColorAndMode.rgb * tintMod, lerp(0.18, 0.34, h2));
    p.sizeAndFlags = float4(lerp(0.032, 0.068, h3), h0 * 6.2831853, lerp(-1.2, 1.2, h4), 0.78);
}

[numthreads(64, 1, 1)]
void CSParticleSim(uint3 dtid : SV_DispatchThreadID)
{
    uint idx = dtid.x;
    uint activeCount = (uint)max(gSimTimeAndWind.w, 0.0);
    if (idx >= activeCount)
    {
        if (idx < 4096u)
        {
            GpuParticleInstance zeroInst;
            zeroInst.posAndSize  = float4(0.0, 0.0, 0.0, 0.0);
            zeroInst.color       = float4(0.0, 0.0, 0.0, 0.0);
            zeroInst.rotAndShape = float4(0.0, 0.0, 1.0, 0.0);
            gOutInstances[idx]   = zeroInst;
        }
        return;
    }

    float dt = clamp(gSimCamPosAndDt.w, 0.001, 0.05);
    GpuSimParticle p = gSimParticles[idx];

    if (gSimTimeAndWind.z > 0.5 || p.velAndLife.w <= 0.1 || p.posAndAge.w >= p.velAndLife.w)
    {
        RespawnParticle(idx, p);
    }

    float3 pos  = p.posAndAge.xyz;
    float  age  = p.posAndAge.w + dt;
    float3 vel  = p.velAndLife.xyz;
    float  life = p.velAndLife.w;

    // 1. Sample 2D Advected Wind Field
    float2 windUv   = (pos.xz - gSimWindCenterAndScale.xy) * gSimWindCenterAndScale.z + 0.5;
    float2 windVec  = gWindField.SampleLevel(gLinearClamp, saturate(windUv), 0).xy * gSimTimeAndWind.y;

    // 2. 3D Curl-Noise Divergence-Free Turbulence
    float3 curl = ComputeCurl3D(pos * 0.22 + float3(0.0, gSimTimeAndWind.x * 0.14, 0.0));
    float  turb = gSimWindCenterAndScale.w;

    float3 accel = float3(windVec.x * 0.55, gSimBaseColorAndMode.w, windVec.y * 0.55) + curl * turb;
    vel += accel * dt;
    vel *= exp(-dt * 0.65);

    float speed = length(vel);
    if (speed > 4.5) vel *= (4.5 / speed);

    float3 nextPos = pos + vel * dt;

    // 3. Screen-Space Depth Buffer Collision & Surface Normal Bounce
    if (gSimScreenSizeAndDepth.w > 0.5)
    {
        float4 clip = mul(float4(nextPos, 1.0), gSimViewProj);
        if (clip.w > 0.15)
        {
            float2 ndc = clip.xy / clip.w;
            float2 uv  = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
            if (uv.x > 0.02 && uv.x < 0.98 && uv.y > 0.02 && uv.y < 0.98)
            {
                float dC = gSceneDepth.SampleLevel(gLinearClamp, uv, 0);
                if (dC < 0.9995)
                {
                    float3 surfP = ReconstructDepthWorld(uv, dC);
                    float3 prevCamDir = normalize(pos - gSimCamPosAndDt.xyz);
                    float  surfDist   = length(surfP - gSimCamPosAndDt.xyz);
                    float  partDist   = length(nextPos - gSimCamPosAndDt.xyz);
                    float  prevDist   = length(pos - gSimCamPosAndDt.xyz);

                    if (partDist >= surfDist - 0.04 && prevDist <= surfDist + 0.65 && (partDist - surfDist) < 0.65)
                    {
                        float2 px = gSimScreenSizeAndDepth.xy;
                        float  dR = gSceneDepth.SampleLevel(gLinearClamp, saturate(uv + float2(px.x * 2.0, 0.0)), 0);
                        float  dD = gSceneDepth.SampleLevel(gLinearClamp, saturate(uv + float2(0.0, px.y * 2.0)), 0);
                        float3 pR = ReconstructDepthWorld(saturate(uv + float2(px.x * 2.0, 0.0)), dR);
                        float3 pD = ReconstructDepthWorld(saturate(uv + float2(0.0, px.y * 2.0)), dD);
                        float3 surfN = normalize(cross(pD - surfP, pR - surfP));
                        if (dot(surfN, -prevCamDir) < 0.0) surfN = -surfN;

                        nextPos = surfP + surfN * 0.06;
                        float vn = dot(vel, surfN);
                        if (vn < 0.0)
                        {
                            vel = (vel - (1.0 + gSimScreenSizeAndDepth.z) * vn * surfN) * 0.85;
                        }
                    }
                }
            }
        }
    }

    p.posAndAge.xyz   = nextPos;
    p.posAndAge.w     = age;
    p.velAndLife.xyz  = vel;
    p.sizeAndFlags.y += p.sizeAndFlags.z * dt;
    gSimParticles[idx] = p;

    float tNorm   = saturate(age / max(life, 0.05));
    float fadeIn  = smoothstep(0.0, 0.14, tNorm);
    float fadeOut = smoothstep(1.0, 0.72, tNorm);
    float alpha   = p.colorStart.a * fadeIn * fadeOut;

    GpuParticleInstance inst;
    inst.posAndSize  = float4(nextPos, p.sizeAndFlags.x * lerp(0.85, 1.15, sin(tNorm * 3.14159)));
    inst.color       = float4(p.colorStart.rgb, alpha);
    inst.rotAndShape = float4(p.sizeAndFlags.y, p.sizeAndFlags.w, 1.0, 0.0);
    gOutInstances[idx] = inst;
}
