// =====================================================================================
// GPU Particle System — compute emission, gravity, drag, 3D tiled divergence-free curl
// noise & vortex forces, previous-frame depth-buffer collisions, GPU event append queues,
// alive compaction, live GPU bounds reduction, GPU top-N particle light selection,
// order-independent froxel fog splatting, and ExecuteIndirect lit/soft-depth billboard,
// flipbook (motion-vector blended), ribbon/trail, and mesh rendering (T14.1 + T14.2).
// =====================================================================================
#include "ParticleLighting.hlsli"

// Set to 1 to benchmark full per-pixel VSM/cluster/DDGI evaluation vs per-vertex + per-pixel puff normal (0).
#ifndef PARTICLE_LIGHTING_PER_PIXEL
#define PARTICLE_LIGHTING_PER_PIXEL 0
#endif

static const uint kPartFlagLit          = 1u;     // emitter receives scene lighting (non-additive)
static const uint kPartFlagAdditive     = 2u;     // additive emissive blend (fire / sparks)
static const uint kPartFlagFogCoupled   = 4u;     // participates in froxel volumetric fog coupling
static const uint kPartFlagLitFeatureOn = 8u;     // RenderSettings::litParticles master switch
static const uint kPartFlagSpray        = 16u;    // T12.3 waterfall spray geometry (streak + mist puff)
static const uint kPartFlagFeaturesOn   = 32u;    // T14.2 RenderSettings::particleFeatures master switch
static const uint kPartFlagCollision    = 64u;    // T14.2 GPU depth-buffer collisions
static const uint kPartFlagVortex       = 128u;   // T14.2 vortex force active
static const uint kPartFlagFlipbook     = 256u;   // T14.2 flipbook atlas active
static const uint kPartFlagRibbonTrail  = 512u;   // T14.2 per-particle trail active
static const uint kPartFlagRibbonFixed  = 1024u;  // T14.2 ribbon sample sideVec is explicit half-blade vector
static const uint kPartFlagMesh         = 2048u;  // T14.2 mesh particle (DrawIndexedIndirect)
static const uint kPartFlagEmitLights   = 4096u;  // T14.2 emitter contributes to GPU particle lights
static const uint kPartFlagEffect       = 8192u;  // T25.5 layer of an effect: its own program moved it and wrote its looks

// Particle froxel accumulation grid (80x45x32 over the same frustum as the fog grid, 32 B / cell = 3.52 MiB).
// Layout per cell (8 uints, fixed-point unsigned atomics -> order-independent sum):
//   [0..2] scatR, scatG, scatB (albedo * extinction * kPartFogDensityScale)
//   [3]    extinction (sigma_t * kPartFogDensityScale)
//   [4..6] emitR, emitG, emitB (volumetric emission * kPartFogEmitScale)
//   [7]    phaseSum ((phaseG * 0.5 + 0.5) * extinction * kPartFogDensityScale)
static const uint3 kPartFogDims         = uint3(80u, 45u, 32u);
static const float kPartFogDensityScale = 4096.0;
static const float kPartFogEmitScale    = 1024.0;
static const uint  kMaxBoundsEmitters   = 64u;
static const uint  kMaxParticleEvents   = 1024u;
static const uint  kTrailSamples        = 16u;
static const uint  kMaxLightCandidates  = 2048u;
static const uint  kMaxParticleLights   = 64u;

struct GpuParticle  // 48 bytes
{
    float3 position;
    float  age;
    float3 velocity;
    float  maxLife;
    float  size0;
    float  size1;
    uint   seed;
    uint   pad;  // ParticleTrail: low 16 = ring head, high 16 = sample count
};

struct ParticleLook  // T25.5: how a particle is drawn now
{
    float3 color;
    float  alpha;
    float  size;     // radius, m
    float  angle;
    float  stretch;  // s: as long as its way in this time
};

struct RibbonSample  // 32 bytes
{
    float3 pos;
    float  age;
    float3 sideVec;  // fixed blade half-vector (kPartFlagRibbonFixed) or smoothed tangent
    float  arcLen;
};

struct ParticleLightCand  // 32 bytes
{
    float3 position;
    float  range;
    float3 color;
    float  score;
};

struct ParticleCB  // 464 bytes (must match ParticleSystem.cpp)
{
    float4   emitterPos;       // w = shapeRadius
    float4   emitterForward;   // w = spreadRad
    float4   gravityDrag;      // xyz = gravity, w = drag
    float4   colorStart;       // rgb = albedo (lit) or color * emissive (unlit/additive), w = sizeStart
    float4   colorEnd;         // rgb = albedo (lit) or color * emissive (unlit/additive), w = sizeEnd
    float4   simParams;        // x = dt, y = curlStrength, z = lifetimeMin, w = lifetimeMax
    float4   speedParams;      // x = speedMin, y = speedMax, z = time, w = sprayFlag
    uint     maxParticles;
    uint     emitBudget;
    uint     shape;            // 0=Point, 1=Sphere, 2=Box, 3=Cone
    uint     frameSeed;
    uint     particlesUav;
    uint     aliveListUav;
    uint     drawArgsUav;
    uint     depthSrv;
    uint     deterministic;
    uint     deadCountUav;
    uint     flags;
    uint     wetMaskSrv;
    float4   originShift;      // xyz = originShift, w = prewarmSeconds
    float4   curlOrigin;       // xyz = renderOrigin, w = emissionRate (prewarm)
    float4   lightParams;      // x = phaseG, y = selfShadow, z = opacity, w = fogDensity
    uint     fogVolumeSrv;
    uint     particleFogUav;
    uint     emitterIndex;
    uint     emitterBoundsUav;
    // T14.2 fields (224 bytes)
    float4   collisionParams;  // x = bounce, y = friction, z = killChance, w = thickness
    float4   vortexAxisStr;    // xyz = normalized axis, w = vortexStrength
    float4   vortexParams;     // x = pull, y = radius, z = falloff, w = curlFrequency
    float4   lightEmitParams;  // x = lightRange, y = lightIntensity, z = ribbonUvScale, w = spinSpeed
    float4   eventParams;      // x = interval, y = inheritVel, z = flipbookFps, w = flipbookMotionScale
    float4   prevDepthSize;    // xy = prevDepth dims, zw = inv dims
    float4x4 prevInvViewProj;  // maps last-frame (ndc.xy, depth, 1) -> current-origin world space
    uint     prevDepthSrv;
    uint     curlTexSrv;
    uint     readEventSrv;
    uint     writeEventUav;
    uint     eventTrigger;     // 0=None, 1=OnDeath, 2=OnCollision, 3=OverLifetime
    uint     eventSpawnCount;
    uint     flipbookDims;     // low 16 = cols, high 16 = rows
    uint     flipbookTexSrv;
    uint     flipbookMvSrv;
    uint     ribbonBufUav;     // trail ring buffer or emitter ribbon sample SRV
    uint     meshInfoPacked;   // low 16 = materialIndex (0xFFFF = none), high 16 = ribbon sampleCount
    uint     meshIndexCount;
    uint     meshFirstIndex;
    uint     meshBaseVertex;
    uint     lightCandUav;
    uint     lightCandCountUav;
    // T25.5
    uint     valuesSrv;        // numbers of an effect layer
    uint     lookBuf;          // UAV in the simulation, SRV when drawing: uint4 per particle
    float    trailSeconds;
    uint     pad0;
};
ConstantBuffer<ParticleCB> g_Part : register(b1);

uint PcgHash(uint v)
{
    uint state = v * 747796405u + 2891336453u;
    uint word  = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float Rand01(inout uint state)
{
    state = PcgHash(state);
    return float(state & 0xFFFFFFu) / 16777215.0;
}

uint4 PackLook(ParticleLook l)
{
    return uint4(f32tof16(min(l.color.r, 60000.0)) | (f32tof16(min(l.color.g, 60000.0)) << 16u), f32tof16(min(l.color.b, 60000.0)) | (f32tof16(l.alpha) << 16u), asuint(l.size), f32tof16(l.angle) | (f32tof16(l.stretch) << 16u));
}

ParticleLook LookOf(uint index, GpuParticle p)
{
    const float lifeT = saturate(p.age / max(p.maxLife, 1e-4));
    ParticleLook l;
    if ((g_Part.flags & kPartFlagEffect) != 0u)
    {
        StructuredBuffer<uint4> looks = ResourceDescriptorHeap[g_Part.lookBuf];
        const uint4 u = looks[index];
        l.color   = float3(f16tof32(u.x), f16tof32(u.x >> 16u), f16tof32(u.y));
        l.alpha   = f16tof32(u.y >> 16u);
        l.size    = asfloat(u.z);
        l.angle   = f16tof32(u.w);
        l.stretch = f16tof32(u.w >> 16u);
        return l;
    }
    l.color   = lerp(g_Part.colorStart.rgb, g_Part.colorEnd.rgb, lifeT);
    l.alpha   = sin(lifeT * 3.14159265);
    l.size    = lerp(p.size0, p.size1, lifeT);
    l.angle   = frac(float(p.seed & 4095u) * 0.000244140625) * 6.2831853 + p.age * (frac(float(p.seed >> 12u) * 0.000244140625) - 0.5) * 0.6;
    l.stretch = 0.0;
    return l;
}

// Order-preserving IEEE-754 float <-> uint encoding for GPU atomic AABB reduction.
uint FloatToOrderedUint(float f)
{
    const uint u = asuint(f);
    return (u & 0x80000000u) != 0u ? ~u : (u | 0x80000000u);
}

float OrderedUintToFloat(uint u)
{
    return asfloat((u & 0x80000000u) != 0u ? (u & 0x7FFFFFFFu) : ~u);
}

// Smooth analytic 3D curl noise (legacy fallback when --no-particle-features is active).
float3 CurlNoiseAnalytic(float3 p, float t)
{
    const float3 q = p * 0.55 + float3(t * 0.35, t * 0.2, -t * 0.25);
    const float3 a = sin(q.yzx * 1.7 + cos(q.zxy * 2.3));
    const float3 b = cos(q.zxy * 1.9 - sin(q.yzx * 1.3));
    return float3(a.y - b.z, a.z - b.x, a.x - b.y);
}

// T14.2: divergence-free 3D curl noise from our procedurally generated tiled 32^3 volume.
float3 SampleCurlNoise(float3 worldPos, float t)
{
    if ((g_Part.flags & kPartFlagFeaturesOn) != 0u && g_Part.curlTexSrv != kInvalidIndex)
    {
        Texture3D<float4> curlTex = ResourceDescriptorHeap[g_Part.curlTexSrv];
        const float freq = max(g_Part.vortexParams.w, 0.05) * 0.22;
        const float3 uvw = worldPos * freq + float3(t * 0.06, t * 0.04, -t * 0.05);
        return curlTex.SampleLevel(g_LinearWrap, uvw, 0).xyz;
    }
    return CurlNoiseAnalytic(worldPos, t);
}

// Shared optical-depth / emission partition between volumetric froxel fog and billboards.
float ParticleFogShare(float size, float viewZ, bool additive, bool fogCoupled, bool spray)
{
    if (!fogCoupled || spray) return 0.0;
    const float range = max(g_View.fogAlbedo.w, 1.0);
    const float rangeFade = saturate((AirStart() + range - viewZ) / max(range * 0.15, 2.0));
    if (rangeFade <= 0.0 || viewZ <= 0.05) return 0.0;
    const float froxelH = 2.0 * max(viewZ, 0.25) / max(g_View.jitter.w * g_View.fogGrid.y, 1.0);
    const float ratio = (2.0 * size) / max(froxelH, 1e-4);
    if (additive)
        return lerp(0.55, 0.12, smoothstep(0.8, 5.0, ratio)) * rangeFade;
    return lerp(1.0, 0.25, smoothstep(1.0, 6.0, ratio)) * rangeFade;
}

float EmitterSelfShadowDist(float3 p, float3 dir, float maxDist, uint emitterIdx, float selfStrength)
{
    return ParticleEmitterSelfShadow(p, dir, maxDist, emitterIdx, selfStrength, g_Part.emitterBoundsUav);
}

float4 ParticleForegroundFog(float2 uv, float3 worldPos, float viewZ)
{
    float3 inscatter = 0.0;
    float tr = 1.0;
    const float3 toP = worldPos - g_View.cameraPos.xyz;
    const float dist = length(toP);
    if ((g_View.atmoFlags & kAtmoAerial) != 0u && g_View.aerialSrv != kInvalidIndex)
    {
        Texture3D<float4> ap = ResourceDescriptorHeap[g_View.aerialSrv];
        const float w = sqrt(saturate((dist - AirStart()) * 0.001 / g_View.atmoParams.w));
        const float slice = w * float(kAerialSlices) - 1.0;
        float4 a = ap.SampleLevel(g_LinearClamp, float3(uv, (max(slice, 0.0) + 0.5) / float(kAerialSlices)), 0);
        if (slice < 0.0)
        {
            const float k = saturate(w * float(kAerialSlices));
            a = float4(a.rgb * k, lerp(1.0, a.a, k));
        }
        inscatter = a.rgb;
        tr = a.a;
    }
    if ((g_View.atmoFlags & kAtmoFogVolume) != 0u && g_Part.fogVolumeSrv != kInvalidIndex && viewZ > 0.0)
    {
        const float range = max(g_View.fogAlbedo.w, 1.0);
        Texture3D<float4> fog = ResourceDescriptorHeap[g_Part.fogVolumeSrv];
        const float tz = sqrt(saturate((viewZ - AirStart()) / range));
        const float dimsZ = g_View.fogGrid.z;
        const float slice = tz * dimsZ - 1.0;
        float4 f = fog.SampleLevel(g_LinearClamp, float3(uv, (max(slice, 0.0) + 0.5) / dimsZ), 0);
        if (slice < 0.0)
        {
            const float k = saturate(tz * dimsZ);
            f = float4(f.rgb * k, lerp(1.0, f.a, k));
        }
        inscatter = inscatter * f.a + f.rgb;
        tr *= f.a;
    }
    return float4(inscatter, tr);
}

// Unified particle lighting: reuses SunShadow (VSM/CSM), CloudShadow, TerrainShadow,
// clustered lights with LocalShadow (T9.1 local VSM) + AreaLight, and DiffuseAmbient (DDGI + sky).
void EvaluateParticleLighting(float3 worldPos, float3 n, float3 viewDir, float2 screenPx, float viewZ,
                              out float3 sunIrr, out float3 localAmb)
{
    EvaluateParticleLightingCore(worldPos, n, viewDir, screenPx, viewZ,
                                 g_Part.lightParams.x, g_Part.emitterIndex, g_Part.lightParams.y, g_Part.emitterBoundsUav,
                                 sunIrr, localAmb);
}

// Reconstruct world-space position from previous-frame reversed-Z depth buffer (accounts for camera motion + origin shift).
float3 UnprojectPrevDepth(float2 uv, float depth)
{
    const float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    const float4 h = mul(float4(ndc, depth, 1.0), g_Part.prevInvViewProj);
    return h.xyz / max(h.w, 1e-6);
}

// Append GPU spawn events into a fixed-capacity buffer (drops overflow cleanly, never writes out of bounds).
void AppendParticleEvents(float3 pos, float3 vel, uint rng)
{
    if (g_Part.writeEventUav == kInvalidIndex) return;
    RWByteAddressBuffer evOut = ResourceDescriptorHeap[g_Part.writeEventUav];
    const uint count = clamp(g_Part.eventSpawnCount, 1u, 16u);
    uint baseSlot = 0;
    evOut.InterlockedAdd(0u, count, baseSlot);
    for (uint k = 0u; k < count; ++k)
    {
        const uint slot = baseSlot + k;
        if (slot >= kMaxParticleEvents) break;
        const uint off = 16u + slot * 32u;
        const uint evSeed = PcgHash(rng ^ (k * 2654435761u) ^ g_Part.frameSeed);
        evOut.Store4(off + 0u,  uint4(asuint(pos.x), asuint(pos.y), asuint(pos.z), asuint(g_Part.eventParams.y)));
        evOut.Store4(off + 16u, uint4(asuint(vel.x), asuint(vel.y), asuint(vel.z), evSeed));
    }
}

float3 RandomConeDir(inout uint rng)
{
    const float3 fwd = normalize(g_Part.emitterForward.xyz);
    const float3 up = abs(fwd.y) < 0.99 ? float3(0, 1, 0) : float3(1, 0, 0);
    const float3 right = normalize(cross(up, fwd));
    const float3 bitan = cross(fwd, right);
    const float spread = g_Part.emitterForward.w;
    const float cosTheta = lerp(1.0, cos(spread), Rand01(rng));
    const float sinTheta = sqrt(saturate(1.0 - cosTheta * cosTheta));
    const float phi = Rand01(rng) * 6.2831853;
    return normalize(fwd * cosTheta + (right * cos(phi) + bitan * sin(phi)) * sinTheta);
}

#ifdef ACHERON_EFFECT
// ---- T25.5: what the program of an effect layer is made with ----------------------------
struct FxEntity
{
    float3 at, right, up, forward, speed, moved;
    float  scale, time;
};

float4 FxValue(uint i) { StructuredBuffer<float4> v = ResourceDescriptorHeap[g_Part.valuesSrv]; return v[i]; }
float4 FxCurve(uint i, float t)
{
    const float x = saturate(t) * 31.0;
    const uint  k = min(uint(x), 30u);
    return lerp(FxValue(i + k), FxValue(i + k + 1u), x - k);
}
float  FxRandom(uint seed, uint which) { return float(PcgHash(seed ^ (which * 2654435761u)) & 0xFFFFFFu) / 16777215.0; }
float3 FxRandom3(uint seed, uint which) { return float3(FxRandom(seed, which * 4u + 1u), FxRandom(seed, which * 4u + 2u), FxRandom(seed, which * 4u + 3u)); }
float3 FxDirection(uint seed, uint which)
{
    const float3 r = FxRandom3(seed, which);
    const float z = r.x * 2.0 - 1.0, a = r.y * 6.2831853, s = sqrt(saturate(1.0 - z * z));
    return float3(cos(a) * s, z, sin(a) * s);
}
float3 FxCone(uint seed, uint which, float3 towards, float opening)
{
    const float3 f = dot(towards, towards) > 1e-8 ? normalize(towards) : float3(0, 1, 0);
    const float3 r = normalize(cross(abs(f.y) < 0.99 ? float3(0, 1, 0) : float3(1, 0, 0), f)), b = cross(f, r), u = FxRandom3(seed, which);
    const float c = lerp(1.0, cos(opening), u.x), s = sqrt(saturate(1.0 - c * c)), a = u.y * 6.2831853;
    return f * c + (r * cos(a) + b * sin(a)) * s;
}
float3 FxTurn(FxEntity fx, float3 v) { return fx.right * v.x + fx.up * v.y + fx.forward * v.z; }
float3 FxNoise(float3 at, float detail, float time)
{
    const float3 p = at + g_Part.curlOrigin.xyz;
    if (g_Part.curlTexSrv == kInvalidIndex) return CurlNoiseAnalytic(p * detail, time);
    Texture3D<float4> noise = ResourceDescriptorHeap[g_Part.curlTexSrv];
    return noise.SampleLevel(g_LinearWrap, p * (detail * 0.22) + time * float3(0.06, 0.04, -0.05), 0).xyz;
}
float3 FxVortex(float3 rel, float3 axis, float swirl, float pull, float radius)
{
    axis = normalize(axis);
    const float3 radial = rel - axis * dot(rel, axis);
    const float r = length(radial);
    const float3 d = radial / max(r, 1e-4);
    return (cross(axis, d) * swirl - d * pull) * (saturate(r / 0.25) / (1.0 + pow(r / max(radius, 0.01), 1.5)));
}
FxEntity FxLoad()
{
    const float4 a = FxValue(0u), b = FxValue(1u);
    FxEntity fx;
    fx.at = g_Part.emitterPos.xyz;
    fx.right = a.xyz; fx.scale = a.w;
    fx.up = b.xyz; fx.time = b.w;
    fx.forward = FxValue(2u).xyz;
    fx.speed = FxValue(3u).xyz;
    fx.moved = FxValue(4u).xyz;
    return fx;
}
void FxStart(inout GpuParticle p, FxEntity fx, inout float3 at, inout float3 speed, inout float3 world);
void FxMove(inout GpuParticle p, FxEntity fx, float t, float dt, inout float3 force, inout float drag);
void FxLook(GpuParticle p, FxEntity fx, float t, inout ParticleLook look);

void FxBegin(inout GpuParticle p, FxEntity fx, float3 from, float3 world, uint seed)
{
    p.age = 0.0; p.maxLife = 1.0; p.size0 = 0.1; p.seed = seed; p.pad = 0u;
    p.position = from; p.velocity = 0.0;
    float3 at = 0.0, speed = 0.0;
    FxStart(p, fx, at, speed, world);
    p.size0   *= fx.scale;
    p.size1    = p.size0;
    p.position = from + FxTurn(fx, at) * fx.scale;
    p.velocity = FxTurn(fx, speed) * fx.scale + world;
}
#endif

// ---- Clear Event Queue (push: [1] eventQueue UAV) --------------------------------------
[numthreads(1, 1, 1)]
void ParticleEventClearCS()
{
    RWByteAddressBuffer ev = ResourceDescriptorHeap[PushU(1)];
    ev.Store(0u, 0u);
}

[numthreads(64, 1, 1)]
void ParticleInitCS(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= g_Part.maxParticles) return;
    RWStructuredBuffer<GpuParticle> parts = ResourceDescriptorHeap[g_Part.particlesUav];
    GpuParticle p;
    p.position = 0;
    p.age      = 1e6;
    p.velocity = 0;
    p.maxLife  = 1.0;
    p.size0    = g_Part.colorStart.w;
    p.size1    = g_Part.colorEnd.w;
    p.seed     = PcgHash(id.x ^ 0xA511E9B3u);
    p.pad      = 0;

    if (g_Part.originShift.w > 0.0 && id.x < g_Part.emitBudget)
    {
        uint rng = PcgHash(id.x ^ 0x517CC1B7u ^ (g_Part.frameSeed * 2654435761u));
        float3 offset = 0;
        const float r = g_Part.emitterPos.w;
        if (g_Part.shape == 1u)
        {
            const float z = Rand01(rng) * 2.0 - 1.0;
            const float a = Rand01(rng) * 6.2831853;
            const float rad = pow(Rand01(rng), 0.3333) * r;
            const float xy = sqrt(saturate(1.0 - z * z));
            offset = float3(cos(a) * xy, z, sin(a) * xy) * rad;
        }
        else if (g_Part.shape == 2u)
        {
            offset = (float3(Rand01(rng), Rand01(rng), Rand01(rng)) * 2.0 - 1.0) * r;
        }
        else if (g_Part.shape == 3u)
        {
            const float a = Rand01(rng) * 6.2831853;
            const float rad = sqrt(Rand01(rng)) * r;
            offset = float3(cos(a) * rad, 0.0, sin(a) * rad);
        }
        const float3 dir = RandomConeDir(rng);
        const float speed = lerp(g_Part.speedParams.x, g_Part.speedParams.y, Rand01(rng));

        const float maxLife = max(lerp(g_Part.simParams.z, g_Part.simParams.w, Rand01(rng)), 0.05);
        const float fracAge = (float(id.x) + Rand01(rng)) / float(max(g_Part.emitBudget, 1u));
        const float age = fracAge * min(g_Part.originShift.w, maxLife * 0.96);

        float3 pos = g_Part.emitterPos.xyz + offset;
        float3 vel = dir * speed;
        const uint steps = 8u;
        const float sdt = age / float(steps);
        for (uint s = 0u; s < steps; ++s)
        {
            const float3 curl = SampleCurlNoise(pos + g_Part.curlOrigin.xyz, float(s) * sdt) * g_Part.simParams.y;
            vel += (g_Part.gravityDrag.xyz + curl) * sdt;
            vel *= max(1.0 - g_Part.gravityDrag.w * sdt, 0.0);
            pos += vel * sdt;
        }
        p.position = pos;
        p.velocity = vel;
        p.age      = age;
        p.maxLife  = maxLife;
        p.seed     = rng;
    }
    parts[id.x] = p;
}

[numthreads(1, 1, 1)]
void ParticleClearArgsCS()
{
    // Both DrawIndirect (20 B) and DrawIndexedIndirect (24 B) put InstanceCount at byte offset 8,
    // and emitCounter lives safely at byte offset 24 (buffer size = 32 B).
    RWByteAddressBuffer args = ResourceDescriptorHeap[g_Part.drawArgsUav];
    if ((g_Part.flags & kPartFlagMesh) != 0u)
    {
        args.Store(0,  0u);                    // drawId
        args.Store(4,  g_Part.meshIndexCount); // IndexCountPerInstance
        args.Store(8,  0u);                    // InstanceCount
        args.Store(12, g_Part.meshFirstIndex); // StartIndexLocation
        args.Store(16, 0u);                    // BaseVertexLocation (added in VS via g_Part.meshBaseVertex)
        args.Store(20, 0u);                    // StartInstanceLocation
        args.Store(24, 0u);                    // emitCounter
    }
    else
    {
        uint vCount = 6u;
        if ((g_Part.flags & kPartFlagRibbonTrail) != 0u) vCount = (kTrailSamples - 1u) * 6u;
        else if (g_Part.speedParams.w > 0.0)             vCount = 12u;
        args.Store(0,  0u);
        args.Store(4,  vCount);
        args.Store(8,  0u);
        args.Store(12, 0u);
        args.Store(16, 0u);
        args.Store(20, 0u);
        args.Store(24, 0u);  // emitCounter
    }

    if (g_Part.emitterBoundsUav != kInvalidIndex && g_Part.emitterIndex != kInvalidIndex)
    {
        RWByteAddressBuffer bounds = ResourceDescriptorHeap[g_Part.emitterBoundsUav];
        const uint base = g_Part.emitterIndex * 32u;
        bounds.Store(base + 0u,  0xFFFFFFFFu);
        bounds.Store(base + 4u,  0xFFFFFFFFu);
        bounds.Store(base + 8u,  0xFFFFFFFFu);
        bounds.Store(base + 12u, 0u);
        bounds.Store(base + 16u, 0u);
        bounds.Store(base + 20u, 0u);
        bounds.Store(base + 24u, asuint(g_Part.lightParams.y * g_Part.lightParams.z));
        bounds.Store(base + 28u, 0u);
    }
}

groupshared uint gs_deadCount;

[numthreads(64, 1, 1)]
void ParticleDeadCountCS(uint3 id : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
    if (gi == 0) gs_deadCount = 0;
    GroupMemoryBarrierWithGroupSync();
    if (id.x < g_Part.maxParticles)
    {
        RWStructuredBuffer<GpuParticle> parts = ResourceDescriptorHeap[g_Part.particlesUav];
        const GpuParticle p = parts[id.x];
        if (p.age >= p.maxLife) InterlockedAdd(gs_deadCount, 1u);
    }
    GroupMemoryBarrierWithGroupSync();
    if (gi == 0)
    {
        RWStructuredBuffer<uint> counts = ResourceDescriptorHeap[g_Part.deadCountUav];
        counts[gid.x] = gs_deadCount;
    }
}

groupshared uint gs_groupOffset;
groupshared uint gs_deadFlags[64];
groupshared uint gs_bMin[3];
groupshared uint gs_bMax[3];
groupshared uint gs_anyAlive;

[numthreads(64, 1, 1)]
void ParticleSimCS(uint3 id : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
    if (gi == 0)
    {
        gs_bMin[0] = 0xFFFFFFFFu; gs_bMin[1] = 0xFFFFFFFFu; gs_bMin[2] = 0xFFFFFFFFu;
        gs_bMax[0] = 0u;          gs_bMax[1] = 0u;          gs_bMax[2] = 0u;
        gs_anyAlive = 0u;
    }

    uint incomingEvents = 0u;
    if ((g_Part.flags & kPartFlagFeaturesOn) != 0u && g_Part.readEventSrv != kInvalidIndex)
    {
        ByteAddressBuffer evIn = ResourceDescriptorHeap[g_Part.readEventSrv];
        incomingEvents = min(evIn.Load(0u), kMaxParticleEvents);
    }
    const uint totalEmitBudget = g_Part.emitBudget + incomingEvents;

    uint deadRank = 0;
    if (g_Part.deterministic != 0 && totalEmitBudget > 0 && g_Part.deadCountUav != kInvalidIndex)
    {
        if (gi == 0) gs_groupOffset = 0;
        bool dead = false;
        if (id.x < g_Part.maxParticles)
        {
            RWStructuredBuffer<GpuParticle> partsR = ResourceDescriptorHeap[g_Part.particlesUav];
            const GpuParticle q = partsR[id.x];
            dead = q.age >= q.maxLife;
        }
        gs_deadFlags[gi] = dead ? 1u : 0u;
        GroupMemoryBarrierWithGroupSync();
        RWStructuredBuffer<uint> counts = ResourceDescriptorHeap[g_Part.deadCountUav];
        uint partial = 0;
        for (uint k = gi; k < gid.x; k += 64u) partial += counts[k];
        if (partial > 0) InterlockedAdd(gs_groupOffset, partial);
        uint local = 0;
        for (uint l = 0; l < gi; ++l) local += gs_deadFlags[l];
        GroupMemoryBarrierWithGroupSync();
        deadRank = gs_groupOffset + local;
    }
    else
    {
        GroupMemoryBarrierWithGroupSync();
    }

    if (id.x < g_Part.maxParticles)
    {
        RWStructuredBuffer<GpuParticle> parts = ResourceDescriptorHeap[g_Part.particlesUav];
        RWStructuredBuffer<uint> aliveList    = ResourceDescriptorHeap[g_Part.aliveListUav];
        RWByteAddressBuffer args              = ResourceDescriptorHeap[g_Part.drawArgsUav];

        GpuParticle p = parts[id.x];
        p.position -= g_Part.originShift.xyz;  // T10.1
        const float dt = g_Part.simParams.x;
        const bool featuresOn = (g_Part.flags & kPartFlagFeaturesOn) != 0u;
        const bool isTrail    = featuresOn && ((g_Part.flags & kPartFlagRibbonTrail) != 0u) && g_Part.ribbonBufUav != kInvalidIndex;

        if (p.age >= p.maxLife)
        {
            if (totalEmitBudget > 0u)
            {
                uint ticket = deadRank;
                if (g_Part.deterministic == 0)
                    args.InterlockedAdd(24u, 1u, ticket);
                if (ticket < totalEmitBudget)
                {
#ifdef ACHERON_EFFECT
                    const FxEntity fx = FxLoad();
                    if (ticket < g_Part.emitBudget)
                    {
                        // Between where the entity was and where it is: no clumps behind a fast one.
                        const uint seed = PcgHash(id.x ^ (g_Part.frameSeed * 1664525u + ticket * 1013904223u));
                        FxBegin(p, fx, fx.at - fx.moved * FxRandom(seed, 977u), 0.0, seed);
                    }
                    else
                    {
                        ByteAddressBuffer evIn = ResourceDescriptorHeap[g_Part.readEventSrv];
                        const uint off = 16u + (ticket - g_Part.emitBudget) * 32u;
                        const uint4 d0 = evIn.Load4(off), d1 = evIn.Load4(off + 16u);
                        FxBegin(p, fx, asfloat(d0.xyz), asfloat(d1.xyz) * asfloat(d0.w), PcgHash(d1.w ^ id.x ^ (g_Part.frameSeed * 1664525u)));
                    }
#else
                    if (ticket < g_Part.emitBudget)
                    {
                        uint rng = PcgHash(id.x ^ (g_Part.frameSeed * 1664525u + ticket * 1013904223u));
                        float3 offset = 0;
                        const float r = g_Part.emitterPos.w;
                        if (g_Part.shape == 1u)
                        {
                            const float z = Rand01(rng) * 2.0 - 1.0;
                            const float a = Rand01(rng) * 6.2831853;
                            const float rad = pow(Rand01(rng), 0.3333) * r;
                            const float xy = sqrt(saturate(1.0 - z * z));
                            offset = float3(cos(a) * xy, z, sin(a) * xy) * rad;
                        }
                        else if (g_Part.shape == 2u)
                        {
                            offset = (float3(Rand01(rng), Rand01(rng), Rand01(rng)) * 2.0 - 1.0) * r;
                        }
                        else if (g_Part.shape == 3u)
                        {
                            const float a = Rand01(rng) * 6.2831853;
                            const float rad = sqrt(Rand01(rng)) * r;
                            offset = float3(cos(a) * rad, 0.0, sin(a) * rad);
                        }
                        const float3 dir = RandomConeDir(rng);
                        const float speed = lerp(g_Part.speedParams.x, g_Part.speedParams.y, Rand01(rng));

                        p.position = g_Part.emitterPos.xyz + offset;
                        p.velocity = dir * speed;
                        p.age      = 0.0;
                        p.maxLife  = max(lerp(g_Part.simParams.z, g_Part.simParams.w, Rand01(rng)), 0.05);
                        p.size0    = g_Part.colorStart.w;
                        p.size1    = g_Part.colorEnd.w;
                        p.seed     = rng;
                    }
                    else
                    {
                        // T14.2: spawn from incoming GPU event append queue!
                        const uint evIdx = ticket - g_Part.emitBudget;
                        ByteAddressBuffer evIn = ResourceDescriptorHeap[g_Part.readEventSrv];
                        const uint off = 16u + evIdx * 32u;
                        const uint4 d0 = evIn.Load4(off + 0u);
                        const uint4 d1 = evIn.Load4(off + 16u);
                        const float3 evPos = asfloat(d0.xyz);
                        const float inheritScale = asfloat(d0.w);
                        const float3 evVel = asfloat(d1.xyz);
                        uint rng = PcgHash(d1.w ^ id.x ^ (g_Part.frameSeed * 1664525u));
                        const float3 dir = RandomConeDir(rng);
                        const float speed = lerp(g_Part.speedParams.x, g_Part.speedParams.y, Rand01(rng));

                        p.position = evPos;
                        p.velocity = evVel * inheritScale + dir * speed;
                        p.age      = 0.0;
                        p.maxLife  = max(lerp(g_Part.simParams.z, g_Part.simParams.w, Rand01(rng)), 0.05);
                        p.size0    = g_Part.colorStart.w;
                        p.size1    = g_Part.colorEnd.w;
                        p.seed     = rng;
                    }
#endif

                    if (isTrail)
                    {
                        RWStructuredBuffer<RibbonSample> trails = ResourceDescriptorHeap[g_Part.ribbonBufUav];
                        RibbonSample s0;
                        s0.pos     = p.position;
                        s0.age     = 0.0;
                        s0.sideVec = length(p.velocity) > 1e-4 ? normalize(p.velocity) : float3(0, 1, 0);
                        s0.arcLen  = 0.0;
                        trails[id.x * kTrailSamples] = s0;
                        p.pad = (1u << 16u) | 0u;
                    }
                }
            }
        }
        else if (dt > 0.0)
        {
            const float prevAge = p.age;
            const float3 prevPos = p.position;
            p.age += dt;
            bool collided = false;

            if (p.age < p.maxLife)
            {
#ifdef ACHERON_EFFECT
                float3 force = 0.0;
                float drag = 0.0;
                FxMove(p, FxLoad(), saturate(p.age / max(p.maxLife, 1e-4)), dt, force, drag);
                p.velocity  = (p.velocity + force * dt) * max(1.0 - drag * dt, 0.0);
                p.position += p.velocity * dt;
#else
                const float3 curl = SampleCurlNoise(p.position + g_Part.curlOrigin.xyz, g_Part.speedParams.z) * g_Part.simParams.y;
                float3 accel = g_Part.gravityDrag.xyz + curl;

                // T14.2: Vortex force (tangential swirl + inward radial pull with smooth falloff)
                if (featuresOn && (g_Part.flags & kPartFlagVortex) != 0u)
                {
                    const float3 rel = p.position - g_Part.emitterPos.xyz;
                    const float3 axis = g_Part.vortexAxisStr.xyz;
                    const float3 radial = rel - axis * dot(rel, axis);
                    const float r = length(radial);
                    const float3 rDir = radial / max(r, 1e-4);
                    const float3 tang = cross(axis, rDir);
                    const float fall = 1.0 / (1.0 + pow(r / max(g_Part.vortexParams.y, 0.1), max(g_Part.vortexParams.z, 0.05)));
                    const float core = saturate(r / 0.25);
                    accel += (tang * g_Part.vortexAxisStr.w - rDir * g_Part.vortexParams.x) * (core * fall);
                }

                p.velocity += accel * dt;
                p.velocity *= max(1.0 - g_Part.gravityDrag.w * dt, 0.0);
                p.position += p.velocity * dt;
#endif

                // T14.2: GPU depth-buffer collisions against previous frame's reversed-Z depth
                if (featuresOn && (g_Part.flags & kPartFlagCollision) != 0u && g_Part.prevDepthSrv != kInvalidIndex)
                {
                    const float4 clip = mul(float4(p.position, 1.0), g_View.prevViewProj);
                    if (clip.w > 0.05)
                    {
                        const float2 uv = clip.xy / clip.w * float2(0.5, -0.5) + 0.5;
                        if (all(uv > 0.002) && all(uv < 0.998))
                        {
                            const int2 dims = int2(g_Part.prevDepthSize.xy);
                            const int2 pix  = clamp(int2(uv * g_Part.prevDepthSize.xy), int2(0, 0), dims - 1);
                            Texture2D<float> prevD = ResourceDescriptorHeap[g_Part.prevDepthSrv];
                            const float sceneD = prevD.Load(int3(pix, 0));
                            if (sceneD > 1e-6)
                            {
                                const float nearP  = g_View.cameraForward.w;
                                const float sceneZ = nearP / sceneD;
                                const float partD  = max(clip.z / clip.w, 1e-7);
                                const float partZ  = nearP / partD;
                                const float lifeT  = saturate(p.age / max(p.maxLife, 1e-4));
                                const float radius = lerp(p.size0, p.size1, lifeT) * 0.5;
                                const float stepDist = length(p.position - prevPos);
                                const float thickness = max(g_Part.collisionParams.w, radius * 2.0 + stepDist * 1.5);
                                const float pen = partZ - sceneZ;

                                float prevPen = -1e4;
                                const float4 prevClip = mul(float4(prevPos, 1.0), g_View.prevViewProj);
                                if (prevClip.w > 0.05)
                                {
                                    const float prevZ = nearP / max(prevClip.z / prevClip.w, 1e-7);
                                    prevPen = prevZ - sceneZ;
                                }

                                // Thickness test: reject particles already behind thin geometry
                                if (pen >= -radius && pen <= thickness && prevPen <= thickness * 0.85)
                                {
                                    // Silhouette-safe surface normal from neighboring reversed-Z depth samples
                                    const float2 invSz = g_Part.prevDepthSize.zw;
                                    const float2 uv0 = (float2(pix) + 0.5) * invSz;
                                    const float3 P0  = UnprojectPrevDepth(uv0, sceneD);

                                    const int2 pxR = min(pix + int2(1, 0), dims - 1);
                                    const int2 pxL = max(pix - int2(1, 0), int2(0, 0));
                                    const float dR = prevD.Load(int3(pxR, 0));
                                    const float dL = prevD.Load(int3(pxL, 0));
                                    const bool useR = (dR > 1e-6) && (dL <= 1e-6 || abs(dR - sceneD) <= abs(dL - sceneD));
                                    const float3 Px = UnprojectPrevDepth((float2(useR ? pxR : pxL) + 0.5) * invSz, useR ? dR : dL);
                                    const float3 dPdx = useR ? (Px - P0) : (P0 - Px);

                                    const int2 pyD = min(pix + int2(0, 1), dims - 1);
                                    const int2 pyU = max(pix - int2(0, 1), int2(0, 0));
                                    const float dD = prevD.Load(int3(pyD, 0));
                                    const float dU = prevD.Load(int3(pyU, 0));
                                    const bool useD = (dD > 1e-6) && (dU <= 1e-6 || abs(dD - sceneD) <= abs(dU - sceneD));
                                    const float3 Py = UnprojectPrevDepth((float2(useD ? pyD : pyU) + 0.5) * invSz, useD ? dD : dU);
                                    const float3 dPdy = useD ? (Py - P0) : (P0 - Py);

                                    float3 N = cross(dPdy, dPdx);
                                    const float nLen2 = dot(N, N);
                                    N = (nLen2 > 1e-12) ? (N * rsqrt(nLen2)) : float3(0, 1, 0);
                                    // Orient normal toward last frame's camera ray origin
                                    const float3 Pnear = UnprojectPrevDepth(uv0, 1.0);
                                    if (dot(N, Pnear - P0) < 0.0) N = -N;

                                    const float vDotN = dot(p.velocity, N);
                                    if (vDotN < 0.0)
                                    {
                                        const float3 vn = vDotN * N;
                                        const float3 vt = p.velocity - vn;
                                        p.velocity = vt * saturate(1.0 - g_Part.collisionParams.y) - vn * saturate(g_Part.collisionParams.x);
                                        p.position = P0 + N * max(radius, 0.03);
                                        collided = true;
                                        if (g_Part.collisionParams.z > 0.0)
                                        {
                                            uint killRng = PcgHash(p.seed ^ g_Part.frameSeed ^ id.x);
                                            if (Rand01(killRng) < g_Part.collisionParams.z) p.age = p.maxLife;
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                // T14.2: update per-particle trail ring buffer
                if (isTrail && p.age < p.maxLife)
                {
                    RWStructuredBuffer<RibbonSample> trails = ResourceDescriptorHeap[g_Part.ribbonBufUav];
                    const uint baseIdx = id.x * kTrailSamples;
                    uint head  = p.pad & 0xFFFFu;
                    uint count = p.pad >> 16u;
                    if (count == 0u)
                    {
                        RibbonSample s0;
                        s0.pos     = p.position;
                        s0.age     = 0.0;
                        s0.sideVec = length(p.velocity) > 1e-4 ? normalize(p.velocity) : float3(0, 1, 0);
                        s0.arcLen  = 0.0;
                        trails[baseIdx] = s0;
                        head = 0u; count = 1u;
                    }
                    else
                    {
                        for (uint k = 0u; k < count; ++k)
                        {
                            const uint ri = (head + kTrailSamples - k) % kTrailSamples;
                            RibbonSample sk = trails[baseIdx + ri];
                            sk.pos -= g_Part.originShift.xyz;
                            sk.age += dt;
                            trails[baseIdx + ri] = sk;
                        }
                        const RibbonSample prevS = trails[baseIdx + head];
                        const float3 delta = p.position - prevS.pos;
                        const float dist = length(delta);
                        const float3 tangent = dist > 1e-4 ? (delta / dist) : (length(p.velocity) > 1e-4 ? normalize(p.velocity) : prevS.sideVec);
                        // T25.5: a trail of an effect lasts for a time, however slow it is: its samples are spread over it.
                        const bool effect = (g_Part.flags & kPartFlagEffect) != 0u;
                        const bool another = effect ? count < 2u || trails[baseIdx + (head + kTrailSamples - 1u) % kTrailSamples].age >= g_Part.trailSeconds / float(kTrailSamples - 2u) : dist >= 0.045;
                        if (another)
                        {
                            head = (head + 1u) % kTrailSamples;
                            count = min(count + 1u, kTrailSamples);
                            RibbonSample sn;
                            sn.pos     = p.position;
                            sn.age     = 0.0;
                            sn.sideVec = tangent;
                            sn.arcLen  = prevS.arcLen + dist;
                            trails[baseIdx + head] = sn;
                        }
                        else
                        {
                            RibbonSample sh = prevS;
                            sh.pos     = p.position;
                            sh.age     = 0.0;
                            sh.sideVec = tangent;
                            if (effect) sh.arcLen = prevS.arcLen + dist;
                            trails[baseIdx + head] = sh;
                        }
                    }
                    p.pad = (count << 16u) | head;
                }
            }

            // T14.2: GPU event emission (1=OnDeath, 2=OnCollision, 3=OverLifetime)
            if (featuresOn && g_Part.writeEventUav != kInvalidIndex && g_Part.eventTrigger != 0u)
            {
                bool trigger = false;
                if (g_Part.eventTrigger == 1u)      trigger = (prevAge < p.maxLife && p.age >= p.maxLife);
                else if (g_Part.eventTrigger == 2u) trigger = collided;
                else if (g_Part.eventTrigger == 3u)
                {
                    const float iv = max(g_Part.eventParams.x, 0.02);
                    trigger = (p.age < p.maxLife) && (floor(prevAge / iv) < floor(p.age / iv));
                }
                if (trigger) AppendParticleEvents(p.position, p.velocity, p.seed ^ id.x);
            }
        }

        parts[id.x] = p;
        if (p.age < p.maxLife)
        {
            uint slot = 0;
            args.InterlockedAdd(8u, 1u, slot);  // InstanceCount
            aliveList[slot] = id.x;
            const float lifeNow = saturate(p.age / max(p.maxLife, 1e-4));
            float rad = lerp(p.size0, p.size1, lifeNow);
#ifdef ACHERON_EFFECT
            ParticleLook look;
            look.color = 1.0; look.alpha = 1.0; look.size = p.size0; look.angle = 0.0; look.stretch = 0.0;
            FxLook(p, FxLoad(), lifeNow, look);
            look.color = max(look.color, 0.0);
            look.size  = max(look.size, 0.0);
            look.angle = fmod(look.angle, 6.2831853);
            RWStructuredBuffer<uint4> looks = ResourceDescriptorHeap[g_Part.lookBuf];
            looks[id.x] = PackLook(look);
            rad = look.size + 0.5 * look.stretch * length(p.velocity);
#endif

            if (g_Part.emitterBoundsUav != kInvalidIndex && g_Part.emitterIndex != kInvalidIndex)
            {
                const float3 lo = p.position - rad;
                const float3 hi = p.position + rad;
                InterlockedMin(gs_bMin[0], FloatToOrderedUint(lo.x));
                InterlockedMin(gs_bMin[1], FloatToOrderedUint(lo.y));
                InterlockedMin(gs_bMin[2], FloatToOrderedUint(lo.z));
                InterlockedMax(gs_bMax[0], FloatToOrderedUint(hi.x));
                InterlockedMax(gs_bMax[1], FloatToOrderedUint(hi.y));
                InterlockedMax(gs_bMax[2], FloatToOrderedUint(hi.z));
                gs_anyAlive = 1u;
            }
        }
    }

    GroupMemoryBarrierWithGroupSync();
    if (gi == 0 && gs_anyAlive != 0u && g_Part.emitterBoundsUav != kInvalidIndex && g_Part.emitterIndex != kInvalidIndex)
    {
        RWByteAddressBuffer bounds = ResourceDescriptorHeap[g_Part.emitterBoundsUav];
        const uint base = g_Part.emitterIndex * 32u;
        uint dummy;
        bounds.InterlockedMin(base + 0u,  gs_bMin[0], dummy);
        bounds.InterlockedMin(base + 4u,  gs_bMin[1], dummy);
        bounds.InterlockedMin(base + 8u,  gs_bMin[2], dummy);
        bounds.InterlockedMax(base + 12u, gs_bMax[0], dummy);
        bounds.InterlockedMax(base + 16u, gs_bMax[1], dummy);
        bounds.InterlockedMax(base + 20u, gs_bMax[2], dummy);
        bounds.Store(base + 28u, 1u);
    }
}

// ---- T14.2: GPU Particle Lights (Gather + Copy + Top-N Bitonic Select with Rank Fade) --
// push: [1] candCount UAV
[numthreads(1, 1, 1)]
void ParticleLightClearCS()
{
    RWByteAddressBuffer cnt = ResourceDescriptorHeap[PushU(1)];
    cnt.Store(0u, 0u);
}

[numthreads(64, 1, 1)]
void ParticleLightGatherCS(uint3 id : SV_DispatchThreadID)
{
    ByteAddressBuffer args = ResourceDescriptorHeap[g_Part.drawArgsUav];
    const uint aliveCount = args.Load(8u);
    if (id.x >= aliveCount) return;

    StructuredBuffer<GpuParticle> parts = ResourceDescriptorHeap[g_Part.particlesUav];
    StructuredBuffer<uint> aliveList    = ResourceDescriptorHeap[g_Part.aliveListUav];
    const GpuParticle p = parts[aliveList[id.x]];

    const ParticleLook look = LookOf(aliveList[id.x], p);
    const float fade  = look.alpha;
    const float intensity = g_Part.lightEmitParams.y;
    const float range     = g_Part.lightEmitParams.x;
    if (fade <= 0.02 || intensity <= 1e-4 || range <= 0.05) return;

    const float3 col = look.color * (fade * intensity);
    const float luma = dot(col, float3(0.2126, 0.7152, 0.0722));
    if (luma <= 1e-4) return;

    const float3 toCam = p.position - g_View.cameraPos.xyz;
    const float dist2 = dot(toCam, toCam);
    const float score = luma * (range * range) / (dist2 + 1.5);

    RWByteAddressBuffer cnt = ResourceDescriptorHeap[g_Part.lightCandCountUav];
    uint slot = 0;
    cnt.InterlockedAdd(0u, 1u, slot);
    if (slot < kMaxLightCandidates)
    {
        RWStructuredBuffer<ParticleLightCand> cands = ResourceDescriptorHeap[g_Part.lightCandUav];
        ParticleLightCand c;
        c.position = p.position;
        c.range    = range;
        c.color    = col;
        c.score    = score;
        cands[slot] = c;
    }
}

// Copies CPU scene lights + emissive triangles into the combined RWStructuredBuffer<Light>.
// push: [1] srcLight SRV  [2] dstLights UAV  [3] totalLightCount
[numthreads(64, 1, 1)]
void ParticleLightCopyCS(uint3 id : SV_DispatchThreadID)
{
    const uint total = PushU(3);
    if (id.x >= total) return;
    StructuredBuffer<Light> src   = ResourceDescriptorHeap[PushU(1)];
    RWStructuredBuffer<Light> dst = ResourceDescriptorHeap[PushU(2)];
    dst[id.x] = src[id.x];
}

// Single-group streaming top-64 bitonic selection in LDS: O(candCount / 64 * 28) with zero readback.
// push: [1] cands UAV  [2] candCount UAV (written earlier in the same pass, so they are still in the UAV state)  [3] dstLights UAV  [4] sceneLocalCount  [5] particleSlots (<= 64)
groupshared ParticleLightCand gs_top[128];

[numthreads(64, 1, 1)]
void ParticleLightSelectCS(uint gi : SV_GroupIndex)
{
    RWStructuredBuffer<ParticleLightCand> cands = ResourceDescriptorHeap[PushU(1)];
    RWByteAddressBuffer cntBuf                  = ResourceDescriptorHeap[PushU(2)];
    RWStructuredBuffer<Light> dstLights         = ResourceDescriptorHeap[PushU(3)];
    const uint sceneLocalCount = PushU(4);
    const uint slots = min(PushU(5), kMaxParticleLights);
    const uint candCount = min(cntBuf.Load(0u), kMaxLightCandidates);

    ParticleLightCand emptyC;
    emptyC.position = float3(-1e7, -1e7, -1e7);
    emptyC.range    = 0.0;
    emptyC.color    = 0.0;
    emptyC.score    = -1.0;

    gs_top[gi] = emptyC;
    GroupMemoryBarrierWithGroupSync();

    for (uint base = 0u; base < candCount; base += 64u)
    {
        if (base + gi < candCount) gs_top[64u + gi] = cands[base + gi];
        else gs_top[64u + gi] = emptyC;
        GroupMemoryBarrierWithGroupSync();

        // 128-element descending bitonic sort in groupshared memory (top 64 stay in [0..63])
        for (uint size = 2u; size <= 128u; size <<= 1u)
        {
            for (uint stride = size >> 1u; stride > 0u; stride >>= 1u)
            {
                const uint halfS = stride;
                const uint block = gi / halfS;
                const uint idx0  = block * (halfS * 2u) + (gi % halfS);
                const uint idx1  = idx0 + halfS;
                const bool desc  = ((idx0 & size) == 0u);  // bitonic direction (final pass size=128 is all descending)
                const ParticleLightCand a = gs_top[idx0];
                const ParticleLightCand b = gs_top[idx1];
                if (desc ? (a.score < b.score) : (a.score > b.score))
                {
                    gs_top[idx0] = b;
                    gs_top[idx1] = a;
                }
                GroupMemoryBarrierWithGroupSync();
            }
        }
    }

    if (gi < slots)
    {
        const ParticleLightCand w = gs_top[gi];
        // Smooth rank fade across the bottom 35% of slots eliminates pop/flicker when selection shifts.
        const float rankFade = smoothstep(float(slots), float(slots) * 0.65, float(gi));
        Light L;
        L.direction  = float3(0.0, -1.0, 0.0);
        L.spotScale  = 0.0;
        L.spotOffset = 1.0;
        L.shadowSlot = kInvalidIndex;  // particle lights never cast shadows
        L.pad        = 0.0;
        L.type       = 1u;             // Point light
        if (w.score > 0.0 && rankFade > 1e-4)
        {
            L.position = w.position;
            L.range    = w.range;
            L.color    = w.color * rankFade;
        }
        else
        {
            L.position = float3(-1e7, -1e7, -1e7);
            L.range    = 0.0;
            L.color    = 0.0;
        }
        dstLights[sceneLocalCount + gi] = L;
    }
}

// ---- T14.1: Order-independent particle froxel fog accumulation -------------------------
[numthreads(64, 1, 1)]
void ParticleFogClearCS(uint3 id : SV_DispatchThreadID)
{
    const uint cellCount = PushU(2);
    if (id.x >= cellCount) return;
    RWByteAddressBuffer buf = ResourceDescriptorHeap[PushU(1)];
    const uint off = id.x * 32u;
    buf.Store4(off, uint4(0, 0, 0, 0));
    buf.Store4(off + 16u, uint4(0, 0, 0, 0));
}

void SplatParticleToFog(float3 pos, float size, float fade, float3 col, bool additive)
{
    if (fade <= 1e-4 || size <= 1e-4) return;
    const float viewZ = mul(float4(pos, 1.0), g_View.view).z;
    const float range = max(g_View.fogAlbedo.w, 1.0);
    if (viewZ + size <= 0.1 || viewZ - size >= AirStart() + range) return;

    const float wFog = ParticleFogShare(size, max(viewZ, 0.1), additive, true, false);
    if (wFog <= 1e-4) return;

    const float4 clip = mul(float4(pos, 1.0), g_View.viewProjNoJitter);
    if (clip.w <= 0.05) return;
    const float2 uv = clip.xy / clip.w * float2(0.5, -0.5) + 0.5;
    if (uv.x < -0.15 || uv.x > 1.15 || uv.y < -0.15 || uv.y > 1.15) return;

    const float3 dims = float3(kPartFogDims);
    const float fx = uv.x * dims.x - 0.5;
    const float fy = uv.y * dims.y - 0.5;
    const float tz = sqrt(saturate(max(viewZ - AirStart(), 0.05) / range));
    const float fz = tz * dims.z - 0.5;

    const float radX = clamp(size * g_View.jitter.z / max(viewZ, 0.25) * 0.5 * dims.x, 0.45, 2.0);
    const float radY = clamp(size * g_View.jitter.w / max(viewZ, 0.25) * 0.5 * dims.y, 0.45, 2.0);
    const float zLo  = sqrt(saturate(max(viewZ - AirStart() - size, 0.01) / range)) * dims.z;
    const float zHi  = sqrt(saturate(min(viewZ - AirStart() + size, range) / range)) * dims.z;
    const float radZ = clamp(0.5 * (zHi - zLo), 0.45, 1.25);

    const int rx = (radX > 1.25) ? 2 : 1;
    const int ry = (radY > 1.25) ? 2 : 1;
    const int rz = 1;
    const int cx = int(round(fx));
    const int cy = int(round(fy));
    const int cz = int(round(fz));

    const int x0 = max(cx - rx, 0), x1 = min(cx + rx, int(kPartFogDims.x) - 1);
    const int y0 = max(cy - ry, 0), y1 = min(cy + ry, int(kPartFogDims.y) - 1);
    const int z0 = max(cz - rz, 0), z1 = min(cz + rz, int(kPartFogDims.z) - 1);
    if (x0 > x1 || y0 > y1 || z0 > z1) return;

    float wSum = 0.0;
    const float invRx2 = 1.0 / (radX * radX + 0.25);
    const float invRy2 = 1.0 / (radY * radY + 0.25);
    const float invRz2 = 1.0 / (radZ * radZ + 0.25);
    for (int z = z0; z <= z1; ++z)
    {
        const float dz2 = (float(z) - fz) * (float(z) - fz) * invRz2;
        if (dz2 >= 2.25) continue;
        for (int y = y0; y <= y1; ++y)
        {
            const float dy2 = (float(y) - fy) * (float(y) - fy) * invRy2;
            if (dz2 + dy2 >= 2.25) continue;
            for (int x = x0; x <= x1; ++x)
            {
                const float dx2 = (float(x) - fx) * (float(x) - fx) * invRx2;
                const float r2 = dx2 + dy2 + dz2;
                if (r2 < 2.25) wSum += exp(-2.2 * r2);
            }
        }
    }
    if (wSum <= 1e-5) return;

    const float t0 = float(max(cz, 0)) / dims.z;
    const float t1 = float(min(cz + 1, int(kPartFogDims.z))) / dims.z;
    const float sliceDepth = max(range * (t1 * t1 - t0 * t0), 0.20);
    const float cellW = 2.0 * max(viewZ, 0.25) / max(g_View.jitter.z * dims.x, 1.0);
    const float cellH = 2.0 * max(viewZ, 0.25) / max(g_View.jitter.w * dims.y, 1.0);
    const float areaFill = saturate((kPi * size * size) / max(cellW * cellH * 2.5, 1e-4));

    const float fogScale = max(g_Part.lightParams.w, 0.0);
    if (fogScale <= 1e-5) return;

    RWByteAddressBuffer buf = ResourceDescriptorHeap[g_Part.particleFogUav];
    const float invWSum = 1.0 / wSum;

    if (additive)
    {
        const float3 totalEmit = col * (fade * wFog * fogScale * areaFill * 0.32 / sliceDepth);
        for (int z = z0; z <= z1; ++z)
        {
            const float dz2 = (float(z) - fz) * (float(z) - fz) * invRz2;
            if (dz2 >= 2.25) continue;
            for (int y = y0; y <= y1; ++y)
            {
                const float dy2 = (float(y) - fy) * (float(y) - fy) * invRy2;
                if (dz2 + dy2 >= 2.25) continue;
                for (int x = x0; x <= x1; ++x)
                {
                    const float dx2 = (float(x) - fx) * (float(x) - fx) * invRx2;
                    const float r2 = dx2 + dy2 + dz2;
                    if (r2 >= 2.25) continue;
                    const float kw = exp(-2.2 * r2) * invWSum;
                    const uint3 eQ = uint3(min(totalEmit * (kw * kPartFogEmitScale) + 0.5, 65535.0));
                    if (any(eQ > 0u))
                    {
                        const uint off = ((uint(z) * kPartFogDims.y + uint(y)) * kPartFogDims.x + uint(x)) * 32u;
                        uint dummy;
                        if (eQ.r > 0u) buf.InterlockedAdd(off + 16u, eQ.r, dummy);
                        if (eQ.g > 0u) buf.InterlockedAdd(off + 20u, eQ.g, dummy);
                        if (eQ.b > 0u) buf.InterlockedAdd(off + 24u, eQ.b, dummy);
                    }
                }
            }
        }
    }
    else
    {
        const float opacity = saturate(g_Part.lightParams.z);
        const float alphaTarget = clamp(fade * opacity * wFog * 0.58, 0.0, 0.92);
        const float totalExt = (-log(max(1.0 - alphaTarget, 0.05)) * fogScale * (0.35 + 0.65 * areaFill)) / sliceDepth;
        const float3 albedo = saturate(col);
        const float phase01 = saturate(g_Part.lightParams.x * 0.5 + 0.5);
        for (int z = z0; z <= z1; ++z)
        {
            const float dz2 = (float(z) - fz) * (float(z) - fz) * invRz2;
            if (dz2 >= 2.25) continue;
            for (int y = y0; y <= y1; ++y)
            {
                const float dy2 = (float(y) - fy) * (float(y) - fy) * invRy2;
                if (dz2 + dy2 >= 2.25) continue;
                for (int x = x0; x <= x1; ++x)
                {
                    const float dx2 = (float(x) - fx) * (float(x) - fx) * invRx2;
                    const float r2 = dx2 + dy2 + dz2;
                    if (r2 >= 2.25) continue;
                    const float kw = exp(-2.2 * r2) * invWSum;
                    const float ext = totalExt * kw;
                    const uint extQ = uint(min(ext * kPartFogDensityScale + 0.5, 65535.0));
                    if (extQ > 0u)
                    {
                        const uint3 scatQ = uint3(min(albedo * (ext * kPartFogDensityScale) + 0.5, 65535.0));
                        const uint phQ    = uint(min(phase01 * (ext * kPartFogDensityScale) + 0.5, 65535.0));
                        const uint off = ((uint(z) * kPartFogDims.y + uint(y)) * kPartFogDims.x + uint(x)) * 32u;
                        uint dummy;
                        if (scatQ.r > 0u) buf.InterlockedAdd(off + 0u,  scatQ.r, dummy);
                        if (scatQ.g > 0u) buf.InterlockedAdd(off + 4u,  scatQ.g, dummy);
                        if (scatQ.b > 0u) buf.InterlockedAdd(off + 8u,  scatQ.b, dummy);
                        buf.InterlockedAdd(off + 12u, extQ, dummy);
                        if (phQ > 0u)     buf.InterlockedAdd(off + 28u, phQ, dummy);
                    }
                }
            }
        }
    }
}

[numthreads(64, 1, 1)]
void ParticleFogSplatCS(uint3 id : SV_DispatchThreadID)
{
    ByteAddressBuffer args = ResourceDescriptorHeap[g_Part.drawArgsUav];
    const uint aliveCount = args.Load(8u);
    if (id.x >= aliveCount) return;

    const bool fogCoupled = (g_Part.flags & kPartFlagFogCoupled) != 0u;
    const bool spray      = (g_Part.flags & kPartFlagSpray) != 0u;
    if (!fogCoupled || spray || g_Part.particleFogUav == kInvalidIndex) return;

    StructuredBuffer<GpuParticle> parts = ResourceDescriptorHeap[g_Part.particlesUav];
    StructuredBuffer<uint> aliveList    = ResourceDescriptorHeap[g_Part.aliveListUav];
    const GpuParticle p = parts[aliveList[id.x]];

    const ParticleLook look = LookOf(aliveList[id.x], p);
    SplatParticleToFog(p.position, look.size, look.alpha, look.color, (g_Part.flags & kPartFlagAdditive) != 0u);
}

// T14.2: splat ribbon samples into the unified T14.1 froxel fog buffer.
[numthreads(64, 1, 1)]
void RibbonFogSplatCS(uint3 id : SV_DispatchThreadID)
{
    const uint sampleCount = g_Part.meshInfoPacked >> 16u;
    if (id.x >= sampleCount || g_Part.ribbonBufUav == kInvalidIndex || g_Part.particleFogUav == kInvalidIndex) return;
    StructuredBuffer<RibbonSample> samples = ResourceDescriptorHeap[g_Part.ribbonBufUav];
    const RibbonSample s = samples[id.x];
    const float maxLife = max(g_Part.simParams.w, 0.05);
    const float ageFrac = saturate(s.age / maxLife);
    if (ageFrac >= 1.0) return;
    const float size = ((g_Part.flags & kPartFlagRibbonFixed) != 0u)
        ? max(length(s.sideVec) * 0.65, 0.15)
        : max(lerp(g_Part.colorStart.w, g_Part.colorEnd.w, ageFrac), 0.12);
    const float fade = smoothstep(0.0, 0.15, 1.0 - ageFrac) * 0.45;
    const float3 col = lerp(g_Part.colorStart.rgb, g_Part.colorEnd.rgb, ageFrac);
    const bool additive = (g_Part.flags & kPartFlagAdditive) != 0u;
    SplatParticleToFog(s.pos, size, fade, col, additive);
}

// ---- Billboard & Flipbook Rendering ----------------------------------------------------
struct ParticleVSOut
{
    float4 position     : SV_Position;
    float2 uv           : TEXCOORD0;
    float4 color        : COLOR0;          // rgb = albedo (lit) or emissive (unlit), a = alpha * fade * share
    float  viewZ        : VIEWZ;
    float3 sunLight     : TEXCOORD1;       // T14.1: shadowed sun irradiance (per-vertex)
    float3 localAmb     : TEXCOORD2;       // T14.1: clustered local lights + DDGI/sky ambient (per-vertex)
    float4 fogData      : TEXCOORD3;       // T14.1: rgb = foreground fog inscatter, a = transmittance
    float3 worldPos     : TEXCOORD4;
    float4 animData     : TEXCOORD5;       // x = rotAngle, y = lifeT, z = age, w = ribbonEdgeFade
};

static const float2 kQuadPos[6] = {
    float2(-1, -1), float2(-1,  1), float2( 1,  1),
    float2(-1, -1), float2( 1,  1), float2( 1, -1)
};

ParticleVSOut ParticleVS(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    StructuredBuffer<GpuParticle> parts = ResourceDescriptorHeap[g_Part.particlesUav];
    StructuredBuffer<uint> aliveList    = ResourceDescriptorHeap[g_Part.aliveListUav];
    const GpuParticle p = parts[aliveList[instanceId]];

    const float lifeT = saturate(p.age / max(p.maxLife, 1e-4));
    const ParticleLook look = LookOf(aliveList[instanceId], p);
    const float size  = look.size;
    const float2 corner = kQuadPos[vertexId % 6u];

    const float3 camRight = float3(g_View.view[0][0], g_View.view[1][0], g_View.view[2][0]);
    const float3 camUp    = float3(g_View.view[0][1], g_View.view[1][1], g_View.view[2][1]);
    const float3 camFwd   = g_View.cameraForward.xyz;
    // T25.5: a sprite of an effect turns as a whole
    float3 quadX = camRight, quadY = camUp;
    const bool turned = (g_Part.flags & kPartFlagEffect) != 0u && look.stretch <= 0.0;
    if (turned)
    {
        float s, c;
        sincos(look.angle, s, c);
        quadX = camRight * c + camUp * s;
        quadY = camUp * c - camRight * s;
    }
    float3 worldPos = p.position + (quadX * corner.x + quadY * corner.y) * size;
    const bool spray = (g_Part.flags & kPartFlagSpray) != 0u || g_Part.speedParams.w > 0.0;
    const bool puff  = vertexId >= 6u;
    float share = 1.0;
    if (look.stretch > 0.0)
    {
        const float3 eye = normalize(p.position - g_View.cameraPos.xyz);
        const float3 fly = p.velocity - eye * dot(p.velocity, eye);
        const float speed = length(fly);
        const float3 axis = speed > 0.01 ? fly / speed : camUp;
        // Never thinner than a pixel: it gets fainter instead.
        const float wide = max(size, length(p.position - g_View.cameraPos.xyz) * 1.2 * g_View.invViewport.y / g_View.jitter.w);
        worldPos = p.position + normalize(cross(axis, eye)) * (corner.x * wide) + axis * (corner.y * (wide + 0.5 * look.stretch * speed));
        share = size / wide;
    }
    else if (spray)
    {
        const float rnd = frac(float(p.seed & 1023u) * 0.618034);
        if (puff)
        {
            const float grow = (0.10 + 0.32 * lifeT) * (0.6 + 0.8 * rnd);
            worldPos = p.position + (camRight * corner.x + camUp * corner.y) * grow;
            share = 0.055;
        }
        else
        {
            const float3 look = normalize(p.position - g_View.cameraPos.xyz);
            const float3 fly = p.velocity - look * dot(p.velocity, look);
            const float speed = length(fly);
            const float3 axis = speed > 0.05 ? fly / speed : camUp, side = cross(axis, look);
            const float dist = length(p.position - g_View.cameraPos.xyz);
            const float thin = size * (0.35 + 0.9 * rnd * rnd), wide = max(thin, dist * 1.4 * g_View.invViewport.y / g_View.jitter.w);
            worldPos = p.position + side * (corner.x * wide) + axis * (corner.y * (wide + 0.011 * speed));
            share = 0.75 * thin / wide;
        }
    }

    const bool litOn       = (g_Part.flags & kPartFlagLitFeatureOn) != 0u;
    const bool isLit       = litOn && ((g_Part.flags & kPartFlagLit) != 0u);
    const bool additive    = (g_Part.flags & kPartFlagAdditive) != 0u;
    const bool fogCoupled  = (g_Part.flags & kPartFlagFogCoupled) != 0u;

    const float viewZ = mul(float4(worldPos, 1.0), g_View.view).z;
    const float centerZ = mul(float4(p.position, 1.0), g_View.view).z;
    const float wFog = ParticleFogShare(size, centerZ, additive, fogCoupled, spray);

    const float billShare = saturate(1.0 - wFog);
    const float opacityMul = litOn ? saturate(g_Part.lightParams.z) : 1.0;

    ParticleVSOut o;
    o.position = (billShare <= 1e-4) ? float4(0, 0, -2, 1) : mul(float4(worldPos, 1.0), g_View.viewProj);
    o.uv       = corner * 0.5 + 0.5;
    o.color    = float4(look.color, look.alpha * share * opacityMul * billShare);
    o.viewZ    = viewZ;
    o.worldPos = worldPos;
    o.animData = float4(look.stretch > 0.0 ? 0.0 : look.angle, lifeT, p.age, 1.0);
    o.sunLight = 0.0;
    o.localAmb = 0.0;
    o.fogData  = float4(0.0, 0.0, 0.0, 1.0);

    if (isLit)
    {
        const float3 viewDir = normalize(worldPos - g_View.cameraPos.xyz);
        const float3 vertNormal = normalize(quadX * corner.x + quadY * corner.y - camFwd * 0.65);
        const float2 ndc = o.position.xy / max(o.position.w, 1e-4);
        const float2 screenUv = clamp(ndc * float2(0.5, -0.5) + 0.5, 0.0, 0.9999);
        const float2 screenPx = screenUv * g_View.viewport;
#if !PARTICLE_LIGHTING_PER_PIXEL
        EvaluateParticleLighting(worldPos, vertNormal, viewDir, screenPx, viewZ, o.sunLight, o.localAmb);
#endif
        o.fogData = ParticleForegroundFog(screenUv, worldPos, max(centerZ - 0.5 * size, 0.0));
    }
    else if (spray)
    {
        const float3 sun = g_View.sunDirection.xyz;
        const float cosine = dot(normalize(p.position - g_View.cameraPos.xyz), sun);
        const float glow = 0.75 + 1.1 * pow(saturate(0.5 + 0.5 * cosine), 6.0);
        const float3 direct = g_View.sunDirection.w > 0 ? g_View.sunColor.rgb * CloudShadow(p.position) * smoothstep(0, 0.05, sun.y) : 0;
        o.color.rgb *= SkyIrradiance(float3(0, 1, 0)) + direct * (0.28 * glow);
    }
    return o;
}

struct ParticleOut
{
    float4 color    : SV_Target0;
    float  reactive : SV_Target1;
};

float SmokePuffDensity(float2 d, float rotAngle, out float2 normalPerturb)
{
    float sa, ca;
    sincos(rotAngle, sa, ca);
    const float2 rd = float2(d.x * ca - d.y * sa, d.x * sa + d.y * ca);
    const float w1 = sin(rd.x * 3.1 + 0.7) * cos(rd.y * 2.9 - 0.4);
    const float w2 = sin((rd.x + rd.y) * 5.2 - 1.1) * cos((rd.x - rd.y) * 4.7 + 0.8);
    const float billow = 0.72 + 0.20 * w1 + 0.08 * w2;
    const float r2 = dot(d, d);
    const float radial = pow(saturate(1.0 - r2), 1.45);
    normalPerturb = float2(cos(rd.x * 3.1 + 0.7) * cos(rd.y * 2.9 - 0.4),
                          -sin(rd.x * 3.1 + 0.7) * sin(rd.y * 2.9 - 0.4)) * 0.38;
    return saturate(radial * billow);
}

// T14.2: Flipbook atlas sampling with motion-vector frame blending (zero tile bleeding).
float4 SampleFlipbookMotionBlended(float2 localUv, float lifeT, float age, out float2 normalPerturb)
{
    const uint cols  = max(g_Part.flipbookDims & 0xFFFFu, 1u);
    const uint rows  = max(g_Part.flipbookDims >> 16u, 1u);
    const uint total = cols * rows;
    const float fps  = g_Part.eventParams.z;
    const float frameF = (fps > 0.0)
        ? fmod(max(age, 0.0) * fps, float(total))
        : saturate(lifeT) * float(max(total - 1u, 1u));
    const uint f0 = min(uint(floor(frameF)), total - 1u);
    const uint f1 = (fps > 0.0) ? ((f0 + 1u) % total) : min(f0 + 1u, total - 1u);
    const float fracF = frac(frameF);

    const float2 cellSize = float2(1.0 / float(cols), 1.0 / float(rows));
    const float2 cell0 = float2(float(f0 % cols), float(f0 / cols)) * cellSize;
    const float2 cell1 = float2(float(f1 % cols), float(f1 / cols)) * cellSize;
    const float2 pad = cellSize * 0.015;  // half-texel tile guard

    float2 uv0 = cell0 + clamp(localUv, 0.015, 0.985) * cellSize;
    float2 uv1 = cell1 + clamp(localUv, 0.015, 0.985) * cellSize;

    const float mvScale = g_Part.eventParams.w;
    if (g_Part.flipbookMvSrv != kInvalidIndex && mvScale > 1e-4)
    {
        Texture2D<float4> mvTex = ResourceDescriptorHeap[g_Part.flipbookMvSrv];
        const float2 mv0 = (mvTex.SampleLevel(g_LinearClamp, uv0, 0).rg * 2.0 - 1.0) * mvScale * cellSize * 0.18;
        const float2 mv1 = (mvTex.SampleLevel(g_LinearClamp, uv1, 0).rg * 2.0 - 1.0) * mvScale * cellSize * 0.18;
        uv0 = clamp(uv0 - mv0 * fracF, cell0 + pad, cell0 + cellSize - pad);
        uv1 = clamp(uv1 + mv1 * (1.0 - fracF), cell1 + pad, cell1 + cellSize - pad);
    }

    Texture2D<float4> atlas = ResourceDescriptorHeap[g_Part.flipbookTexSrv];
    const float4 c0 = atlas.Sample(g_LinearClamp, uv0);
    const float4 c1 = atlas.Sample(g_LinearClamp, uv1);
    const float4 c  = lerp(c0, c1, fracF);
    // Derive subtle billowing puff micro-normal from screen-space alpha gradient
    normalPerturb = clamp(float2(ddx(c.a), -ddy(c.a)) * 18.0, -0.55, 0.55);
    return c;
}

float4 EvalParticleColor(ParticleVSOut i)
{
    if (g_Part.wetMaskSrv != kInvalidIndex)
    {
        Texture2D<float> wet = ResourceDescriptorHeap[g_Part.wetMaskSrv];
        if (wet.Load(int3(int2(i.position.xy), 0)) > 0.5) discard;
    }

    const bool litOn      = (g_Part.flags & kPartFlagLitFeatureOn) != 0u;
    const bool isLit      = litOn && ((g_Part.flags & kPartFlagLit) != 0u);
    const bool spray      = (g_Part.flags & kPartFlagSpray) != 0u || g_Part.speedParams.w > 0.0;
    const bool useFlip    = ((g_Part.flags & (kPartFlagFeaturesOn | kPartFlagFlipbook)) == (kPartFlagFeaturesOn | kPartFlagFlipbook))
                            && g_Part.flipbookTexSrv != kInvalidIndex && !spray;

    const float2 d = i.uv * 2.0 - 1.0;
    const float r2 = dot(d, d);
    if (!useFlip && r2 > 1.0) discard;

    float2 normalPerturb = 0.0;
    float3 texRgb = 1.0;
    float  maskAlpha = 1.0;
    if (useFlip)
    {
        const float4 fb = SampleFlipbookMotionBlended(i.uv, i.animData.y, i.animData.z, normalPerturb);
        texRgb    = fb.rgb;
        maskAlpha = fb.a;
    }
    else
    {
        maskAlpha = (isLit && !spray) ? SmokePuffDensity(d, (g_Part.flags & kPartFlagEffect) != 0u ? 0.0 : i.animData.x, normalPerturb)
                                      : pow(saturate(1.0 - r2), 1.8);
    }

    float softFade = 1.0;
    if (g_Part.depthSrv != kInvalidIndex)
    {
        Texture2D<float> depthTex = ResourceDescriptorHeap[g_Part.depthSrv];
        const float sceneD = depthTex.Load(int3(int2(i.position.xy), 0));
        if (sceneD > 1e-6)
        {
            const float sceneZ = g_View.cameraForward.w / sceneD;
            softFade = saturate((sceneZ - i.viewZ) * 2.5);
        }
    }

    const float alpha = maskAlpha * i.color.a * softFade;
    if (alpha <= 1e-5) discard;

    float3 rgb = i.color.rgb * texRgb;
    if (isLit)
    {
        const float3 camRight = float3(g_View.view[0][0], g_View.view[1][0], g_View.view[2][0]);
        const float3 camUp    = float3(g_View.view[0][1], g_View.view[1][1], g_View.view[2][1]);
        const float3 camFwd   = g_View.cameraForward.xyz;
        const float  nz       = sqrt(saturate(1.0 - min(r2, 0.99)));
        float2 dn = d + normalPerturb;
        if ((g_Part.flags & kPartFlagEffect) != 0u)  // the quad is turned; the bumps of a picture were found on the screen
        {
            float s, c;
            sincos(i.animData.x, s, c);
            const float2 q = useFlip ? d : dn;
            dn = float2(q.x * c - q.y * s, q.x * s + q.y * c) + (useFlip ? normalPerturb : 0.0);
        }
        const float3 nPix     = normalize(camRight * dn.x + camUp * dn.y - camFwd * max(nz, 0.15));
        const float3 viewDir  = normalize(i.worldPos - g_View.cameraPos.xyz);

        float3 sunIrr   = i.sunLight;
        float3 localAmb = i.localAmb;
#if PARTICLE_LIGHTING_PER_PIXEL
        EvaluateParticleLighting(i.worldPos, nPix, viewDir, i.position.xy, i.viewZ, sunIrr, localAmb);
#endif
        float3 sunScat = 0.0;
        if (g_View.sunDirection.w > 0.0)
        {
            const float3 sunDir = g_View.sunDirection.xyz;
            const float wrapNl = saturate((dot(nPix, sunDir) + 0.55) / 1.55);
            const float phase  = DualLobeHG(dot(viewDir, sunDir), g_Part.lightParams.x);
            sunScat = sunIrr * (0.50 * wrapNl / kPi + 0.50 * phase);
        }
        rgb = (i.color.rgb * texRgb) * (sunScat + localAmb);
        rgb = rgb * i.fogData.a + i.fogData.rgb;
    }

    return float4(rgb * alpha, alpha);
}

ParticleOut ParticlePS(ParticleVSOut i)
{
    const float4 c = EvalParticleColor(i);
    const float luma = dot(c.rgb, float3(0.2126, 0.7152, 0.0722));
    const bool isLit = ((g_Part.flags & (kPartFlagLit | kPartFlagLitFeatureOn)) == (kPartFlagLit | kPartFlagLitFeatureOn));
    ParticleOut o;
    o.color    = c;
    o.reactive = isLit ? saturate(c.a * 2.2 + (luma / (1.0 + luma)) * 0.85)
                       : saturate(c.a * 1.4 + (luma / (1.0 + luma)) * 0.85);
    return o;
}

// ---- T14.2: Ribbon & Particle Trail Rendering ------------------------------------------
static const uint  kRibbonEnd[6]  = { 0, 0, 1, 0, 1, 1 };
static const float kRibbonSide[6] = { -1, 1, 1, -1, 1, -1 };

RibbonSample LoadRibbonSample(uint idx, uint instId, out uint sampleCount, out float maxLife, out float width0, out float width1, out float4 color)
{
    color = -1.0;  // over the life of the band
    StructuredBuffer<RibbonSample> samples = ResourceDescriptorHeap[g_Part.ribbonBufUav];
    if ((g_Part.flags & kPartFlagRibbonTrail) != 0u)
    {
        StructuredBuffer<GpuParticle> parts = ResourceDescriptorHeap[g_Part.particlesUav];
        StructuredBuffer<uint> aliveList    = ResourceDescriptorHeap[g_Part.aliveListUav];
        const uint pIdx = aliveList[instId];
        const GpuParticle p = parts[pIdx];
        const uint head = p.pad & 0xFFFFu;
        sampleCount = min(p.pad >> 16u, kTrailSamples);
        maxLife = max(p.maxLife * 0.45, 0.08);
        width0  = p.size0;
        width1  = p.size1;
        if ((g_Part.flags & kPartFlagEffect) != 0u)
        {
            const ParticleLook look = LookOf(pIdx, p);
            maxLife = g_Part.trailSeconds;
            width0  = width1 = 2.0 * look.size;
            color   = float4(look.color, look.alpha);
        }
        // Chronological order: idx = 0 is oldest sample, idx = sampleCount - 1 is newest head!
        const uint ageOrder = (sampleCount > 1u) ? (sampleCount - 1u - min(idx, sampleCount - 1u)) : 0u;
        const uint ri = (head + kTrailSamples - ageOrder) % kTrailSamples;
        return samples[pIdx * kTrailSamples + ri];
    }
    else
    {
        sampleCount = g_Part.meshInfoPacked >> 16u;
        maxLife = max(g_Part.simParams.w, 0.05);
        width0  = g_Part.colorStart.w;
        width1  = g_Part.colorEnd.w;
        return samples[min(idx, max(sampleCount, 1u) - 1u)];
    }
}

ParticleVSOut RibbonVS(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    ParticleVSOut o;
    o.position = float4(0, 0, -2, 1);
    o.uv       = 0;
    o.color    = 0;
    o.viewZ    = 1.0;
    o.sunLight = 0;
    o.localAmb = 0;
    o.fogData  = float4(0, 0, 0, 1);
    o.worldPos = 0;
    o.animData = 0;

    const uint quadIdx = vertexId / 6u;
    const uint corner  = vertexId % 6u;
    uint sampleCount = 0u;
    float maxLife = 1.0, width0 = 0.2, width1 = 0.02;
    float4 color = -1.0;
    const RibbonSample s0 = LoadRibbonSample(quadIdx, instanceId, sampleCount, maxLife, width0, width1, color);
    if (sampleCount < 2u || quadIdx + 1u >= sampleCount) return o;
    const RibbonSample s1 = LoadRibbonSample(quadIdx + 1u, instanceId, sampleCount, maxLife, width0, width1, color);

    const uint endFlag = kRibbonEnd[corner];
    const float vSide  = kRibbonSide[corner];
    RibbonSample sCur = s0;
    if (endFlag != 0u) sCur = s1;
    const float ageFrac = saturate(sCur.age / maxLife);
    if (ageFrac >= 1.0) return o;

    float3 worldPos;
    float3 surfNormal;
    if ((g_Part.flags & kPartFlagRibbonFixed) != 0u)
    {
        // Sword-edge two-point strip: sideVec IS the half-blade vector (zero twisting/folding)
        worldPos = sCur.pos + sCur.sideVec * vSide;
        const float3 segDir = s1.pos - s0.pos;
        const float3 n = cross(segDir, sCur.sideVec);
        surfNormal = dot(n, n) > 1e-8 ? normalize(n) : float3(0, 1, 0);
        if (dot(surfNormal, g_View.cameraPos.xyz - worldPos) < 0.0) surfNormal = -surfNormal;
    }
    else
    {
        // Camera-facing strip with fold-free consistent orientation between s0 and s1
        const float3 camRight = float3(g_View.view[0][0], g_View.view[1][0], g_View.view[2][0]);
        const float3 toCam0 = normalize(g_View.cameraPos.xyz - s0.pos);
        const float3 toCam1 = normalize(g_View.cameraPos.xyz - s1.pos);
        float3 side0 = cross(s0.sideVec, toCam0);
        side0 = dot(side0, side0) > 1e-6 ? normalize(side0) : camRight;
        float3 side1 = cross(s1.sideVec, toCam1);
        side1 = dot(side1, side1) > 1e-6 ? normalize(side1) : side0;
        if (dot(side1, side0) < 0.0) side1 = -side1;  // prevent twist/fold at sharp turns
        const float3 side = (endFlag == 0u) ? side0 : side1;
        const float halfW = lerp(width0, width1, ageFrac) * 0.5 * (0.25 + 0.75 * (1.0 - ageFrac));
        worldPos   = sCur.pos + side * (vSide * halfW);
        surfNormal = normalize(g_View.cameraPos.xyz - worldPos);
    }

    const float viewZ = mul(float4(worldPos, 1.0), g_View.view).z;
    const bool litOn  = (g_Part.flags & kPartFlagLitFeatureOn) != 0u;
    const bool isLit  = litOn && ((g_Part.flags & kPartFlagLit) != 0u);
    const float opacityMul = litOn ? saturate(g_Part.lightParams.z) : 1.0;

    // Smooth fade at oldest tail and newest head tip (no hard quad cut)
    const float tailFade = smoothstep(0.0, 0.25, 1.0 - ageFrac);
    const float headFade = (quadIdx + 2u == sampleCount && endFlag == 1u) ? 0.85 : 1.0;
    const float alpha    = tailFade * headFade * opacityMul;

    o.position = mul(float4(worldPos, 1.0), g_View.viewProj);
    o.uv       = float2(sCur.arcLen * g_Part.lightEmitParams.z, vSide * 0.5 + 0.5);
    o.color    = color.a >= 0.0 ? float4(color.rgb, color.a * alpha) : float4(lerp(g_Part.colorStart.rgb, g_Part.colorEnd.rgb, ageFrac), alpha);
    o.viewZ    = viewZ;
    o.worldPos = worldPos;
    o.animData = float4(0.0, ageFrac, sCur.age, 1.0 - ageFrac);

    if (isLit)
    {
        const float3 viewDir = normalize(worldPos - g_View.cameraPos.xyz);
        const float2 ndc = o.position.xy / max(o.position.w, 1e-4);
        const float2 screenUv = clamp(ndc * float2(0.5, -0.5) + 0.5, 0.0, 0.9999);
        EvaluateParticleLighting(worldPos, surfNormal, viewDir, screenUv * g_View.viewport, viewZ, o.sunLight, o.localAmb);
        o.fogData = ParticleForegroundFog(screenUv, worldPos, max(viewZ, 0.0));
    }
    return o;
}

ParticleOut RibbonPS(ParticleVSOut i)
{
    if (g_Part.wetMaskSrv != kInvalidIndex)
    {
        Texture2D<float> wet = ResourceDescriptorHeap[g_Part.wetMaskSrv];
        if (wet.Load(int3(int2(i.position.xy), 0)) > 0.5) discard;
    }

    const bool isFixed = (g_Part.flags & kPartFlagRibbonFixed) != 0u;
    const bool isLit   = ((g_Part.flags & (kPartFlagLit | kPartFlagLitFeatureOn)) == (kPartFlagLit | kPartFlagLitFeatureOn));

    // Across-width profile: sword-edge ribbon puts a razor-hot outer cutting edge (v -> 1) fading cleanly toward hilt (v -> 0);
    // camera-facing trail puts a crisp core fading smoothly to hairline edges.
    const float v = i.uv.y;
    const float edgeProfile = isFixed
        ? (smoothstep(0.0, 0.35, v) * smoothstep(1.0, 0.90, v) * (0.22 + 0.85 * pow(v, 2.6)))
        : pow(saturate(1.0 - abs(v * 2.0 - 1.0)), 2.2);

    // Non-stretching arc-length energy pattern (driven strictly by cumulative world arc-length i.uv.x)
    const float u = i.uv.x;
    const float streaks = 0.55 + 0.45 * sin(u * 9.424778 + v * 14.0 - g_Part.speedParams.z * 7.0);
    const float wisps   = 0.68 + 0.32 * cos(u * 21.99115 - v * 22.0 + sin(u * 6.283185) * 2.0);
    const float coreHot = isFixed
        ? pow(saturate(v), 7.0) * smoothstep(1.0, 0.93, v)
        : pow(saturate(1.0 - abs(v * 2.0 - 1.0)), 5.0);

    float softFade = 1.0;
    if (g_Part.depthSrv != kInvalidIndex)
    {
        Texture2D<float> depthTex = ResourceDescriptorHeap[g_Part.depthSrv];
        const float sceneD = depthTex.Load(int3(int2(i.position.xy), 0));
        if (sceneD > 1e-6)
        {
            const float sceneZ = g_View.cameraForward.w / sceneD;
            softFade = saturate((sceneZ - i.viewZ) * 4.0);
        }
    }

    const float pattern = isFixed ? (0.42 + 0.58 * streaks * wisps) : (0.75 + 0.25 * wisps);
    const float alpha = saturate(edgeProfile * pattern * i.color.a * softFade);
    if (alpha <= 1e-4) discard;

    float3 rgb = lerp(i.color.rgb, float3(0.85, 0.96, 1.0), coreHot * 0.65) * (1.0 + coreHot * 1.15);
    if (isLit)
    {
        const float3 sunDir = g_View.sunDirection.xyz;
        const float3 viewDir = normalize(i.worldPos - g_View.cameraPos.xyz);
        const float phase = DualLobeHG(dot(viewDir, sunDir), g_Part.lightParams.x);
        rgb = rgb * (i.sunLight * (0.35 / kPi + 0.65 * phase) + i.localAmb);
        rgb = rgb * i.fogData.a + i.fogData.rgb;
    }

    const float4 premul = float4(rgb * alpha, alpha);
    const float luma = dot(premul.rgb, float3(0.2126, 0.7152, 0.0722));
    ParticleOut o;
    o.color    = premul;
    o.reactive = saturate(alpha * 1.8 + (luma / (1.0 + luma)) * 0.9);
    return o;
}

// ---- T14.2: GPU-Indirect Mesh Particles (3D Spin + Unified T14.1 Lighting & Fog) -------
struct MeshParticleVSOut
{
    float4 position : SV_Position;
    float3 worldPos : TEXCOORD0;
    float3 normal   : TEXCOORD1;
    float2 uv       : TEXCOORD2;
    float4 color    : COLOR0;
    float  viewZ    : VIEWZ;
    float4 fogData  : TEXCOORD3;
};

float3 RotateByAxisAngle(float3 v, float3 axis, float angle)
{
    float s, c;
    sincos(angle, s, c);
    return v * c + cross(axis, v) * s + axis * dot(axis, v) * (1.0 - c);
}

MeshParticleVSOut MeshParticleVS(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    StructuredBuffer<GpuParticle> parts = ResourceDescriptorHeap[g_Part.particlesUav];
    StructuredBuffer<uint> aliveList    = ResourceDescriptorHeap[g_Part.aliveListUav];
    StructuredBuffer<Vertex> vertices   = ResourceDescriptorHeap[g_View.vertexSrv];

    const GpuParticle p = parts[aliveList[instanceId]];
    const Vertex v = vertices[g_Part.meshBaseVertex + vertexId];

    const float lifeT = saturate(p.age / max(p.maxLife, 1e-4));
    const ParticleLook look = LookOf(aliveList[instanceId], p);
    const float scale = max(look.size, 1e-4);

    // Deterministic per-particle random 3D rotation axis + continuous spin
    uint rng = p.seed;
    float3 axis = float3(Rand01(rng) * 2.0 - 1.0, Rand01(rng) * 2.0 - 1.0, Rand01(rng) * 2.0 - 1.0);
    axis = dot(axis, axis) > 1e-4 ? normalize(axis) : float3(0, 1, 0);
    const float initAngle = Rand01(rng) * 6.2831853;
    const float spinMul   = 0.5 + Rand01(rng);
    const float angle     = initAngle + p.age * g_Part.lightEmitParams.w * spinMul;

    const float3 localPos = RotateByAxisAngle(v.position * scale, axis, angle);
    const float3 worldPos = p.position + localPos;
    const float3 worldNrm = normalize(RotateByAxisAngle(v.normal, axis, angle));
    const float  viewZ    = mul(float4(worldPos, 1.0), g_View.view).z;
    const float4 clip     = mul(float4(worldPos, 1.0), g_View.viewProj);
    const float2 ndc      = clip.xy / max(clip.w, 1e-4);
    const float2 screenUv = clamp(ndc * float2(0.5, -0.5) + 0.5, 0.0, 0.9999);

    const float fade = (g_Part.flags & kPartFlagEffect) != 0u ? look.alpha : smoothstep(0.0, 0.08, lifeT) * smoothstep(1.0, 0.82, lifeT);
    const float opacityMul = saturate(g_Part.lightParams.z);

    MeshParticleVSOut o;
    o.position = clip;
    o.worldPos = worldPos;
    o.normal   = worldNrm;
    o.uv       = v.uv;
    o.color    = float4(look.color, fade * opacityMul);
    o.viewZ    = viewZ;
    o.fogData  = ParticleForegroundFog(screenUv, worldPos, max(viewZ, 0.0));
    return o;
}

ParticleOut MeshParticlePS(MeshParticleVSOut i)
{
    if (g_Part.wetMaskSrv != kInvalidIndex)
    {
        Texture2D<float> wet = ResourceDescriptorHeap[g_Part.wetMaskSrv];
        if (wet.Load(int3(int2(i.position.xy), 0)) > 0.5) discard;
    }

    const float3 n = normalize(i.normal);
    const float3 viewDir = normalize(i.worldPos - g_View.cameraPos.xyz);
    const float3 V = -viewDir;

    float3 albedo    = i.color.rgb;
    float  metallic  = 0.15;
    float  roughness = 0.35;
    float3 emissive  = 0.0;

    const uint matIdx = g_Part.meshInfoPacked & 0xFFFFu;
    if (matIdx != 0xFFFFu && g_View.materialSrv != kInvalidIndex)
    {
        StructuredBuffer<Material> mats = ResourceDescriptorHeap[g_View.materialSrv];
        const Material m = mats[matIdx];
        albedo    *= m.baseColor.rgb;
        metallic   = m.metallic;
        roughness  = clamp(m.roughness, 0.08, 1.0);
        emissive   = m.emissive;
    }

    const bool additive = (g_Part.flags & kPartFlagAdditive) != 0u;
    const bool litOn    = (g_Part.flags & kPartFlagLitFeatureOn) != 0u;
    const bool isLit    = !additive && litOn && ((g_Part.flags & kPartFlagLit) != 0u);

    float3 rgb = albedo + emissive;
    if (isLit)
    {
        float3 sunIrr, localAmb;
        EvaluateParticleLighting(i.worldPos, n, viewDir, i.position.xy, i.viewZ, sunIrr, localAmb);
        const float3 sunDir = g_View.sunDirection.xyz;
        const float ndl = saturate(dot(n, sunDir));
        const float3 H  = normalize(sunDir + V);
        const float ndh = saturate(dot(n, H));
        const float specPow = lerp(128.0, 8.0, roughness);
        const float3 F0 = lerp(float3(0.04, 0.04, 0.04), albedo, metallic);
        const float3 spec = F0 * (pow(ndh, specPow) * (specPow + 2.0) / (8.0 * kPi));
        const float3 diff = albedo * (1.0 - metallic) / kPi;
        const float3 envRefl = F0 * SkyIrradiance(reflect(-V, n)) * (1.0 - roughness * 0.65);
        rgb = (diff * ndl + spec * ndl) * sunIrr + albedo * (1.0 - metallic * 0.6) * localAmb + envRefl + emissive;
        rgb = rgb * i.fogData.a + i.fogData.rgb;
    }
    else if (additive)
    {
        const float fresnel = 0.35 + 0.65 * pow(1.0 - saturate(dot(n, V)), 2.5);
        rgb = i.color.rgb * fresnel;
    }

    const float alpha = i.color.a;
    const float4 outCol = additive ? float4(rgb * alpha, alpha) : float4(rgb, 1.0);
    const float luma = dot(outCol.rgb, float3(0.2126, 0.7152, 0.0722));
    ParticleOut o;
    o.color    = outCol;
    o.reactive = saturate(0.75 + (luma / (1.0 + luma)) * 0.25);
    return o;
}

// ---- Weighted blended OIT (T8.3 option) ------------------------------------------------
struct OitOut
{
    float4 accum  : SV_Target0;
    float  reveal : SV_Target1;
};

OitOut ParticleOitPS(ParticleVSOut i)
{
    const float4 c = EvalParticleColor(i);
    const float z = abs(i.viewZ);
    const float w = c.a * clamp(0.03 / (1e-5 + pow(z / 200.0, 4.0)), 1e-2, 3e3);
    OitOut o;
    o.accum  = float4(c.rgb, c.a) * w;
    o.reveal = c.a;
    return o;
}

[numthreads(8, 8, 1)]
void ParticleOitResolveCS(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= PushU(4) || id.y >= PushU(5)) return;
    RWTexture2D<float4> color = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float4> accumTex = ResourceDescriptorHeap[PushU(2)];
    Texture2D<float> revealTex = ResourceDescriptorHeap[PushU(3)];
    const float reveal = revealTex.Load(int3(id.xy, 0));
    if (reveal >= 1.0) return;
    const float4 accum = accumTex.Load(int3(id.xy, 0));
    const float3 avg = accum.rgb / max(accum.a, 1e-5);
    const float4 dst = color[id.xy];
    color[id.xy] = float4(avg * (1.0 - reveal) + dst.rgb * reveal, dst.a);
    if (PushU(6) != kInvalidIndex)
    {
        RWTexture2D<float> react = ResourceDescriptorHeap[PushU(6)];
        react[id.xy] = max(react[id.xy], saturate((1.0 - reveal) * 1.8));
    }
}
