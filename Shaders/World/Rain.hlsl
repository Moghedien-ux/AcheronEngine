// =====================================================================================
// T7.7 — GPU Weather Rain, Splashes, Distant Rain Veil & Optional Camera Lens Drops
//
// Passes:
//   RainClearArgsCS   resets indirect DrawInstanced args for drops & splashes
//   RainSimCS         simulates camera-local wrapping rain box, tests 512^2 rain occlusion
//                     depth map, spawns surface splashes where drops hit coverY, frustum
//                     culls & evaluates EvaluateParticleLighting once per visible drop
//   RainSplashSimCS   ages splashes, frustum culls & lights visible splashes
//   RainDistantVS/PS  cheap fullscreen distant rain sheet beyond the 18 m particle box
//   RainStreakVS/PS   motion-blurred rain streaks (relative drop/camera velocity * shutter),
//                     soft depth & near-camera fade, writes reactive mask for clean TAA
//   RainSplashVS/PS   procedural 4x4 splash crown/droplet flipbook billboards + reactive mask
//   RainLensCS        optional (off by default) refracting camera-lens beads & sliding trails
// =====================================================================================
#include "ParticleLighting.hlsli"
#include "Weather.hlsli"

struct RainConstants  // b1 (pass constants, 128 bytes)
{
    float4 boxCenter;       // xyz: camera-centered box center (rel renderOrigin), w: dt
    float4 boxHalf;         // xyz: half extents (18, 11, 18), w: exposureTime (s)
    float4 camVel;          // xyz: clamped translational camera velocity (m/s), w: rainIntensity
    float4 originDelta;     // xyz: renderOrigin - prevRenderOrigin, w: weatherClock
    uint   activeDrops;
    uint   maxSplashes;
    uint   flags;           // bit0: initDrops, bit1: splashesOn, bit2: resetSplashes
    uint   frameSeed;
    uint   dropsUav;
    uint   visDropsUav;
    uint   dropArgsUav;
    uint   splashesUav;
    uint   visSplashesUav;
    uint   splashArgsUav;
    uint   splashCursorUav;
    uint   sceneDepthSrv;
    uint   visDropsSrv;
    uint   visSplashesSrv;
    float  windLateral;     // lateral rain velocity scale from treeWind.z
    uint   pad0;
};
ConstantBuffer<RainConstants> g_Rain : register(b1);

struct RainDrop         // 32 bytes
{
    float3 pos;
    float  speed;
    float3 prevPos;
    uint   seed;
};

struct VisibleRainDrop  // 32 bytes
{
    float3 pos;
    float  alpha;
    float3 light;
    float  speed;
};

struct RainSplash       // 32 bytes
{
    float3 pos;
    float  age;
    float  maxAge;
    float  size;
    uint   seed;
    uint   pad;
};

struct VisibleSplash    // 32 bytes
{
    float3 pos;
    float  phase;
    float3 light;
    uint   sizeAndSeed;  // low 16 bits: f16 size, high 16 bits: seed
};

uint RainPcg(uint v)
{
    uint s = v * 747796405u + 2891336453u;
    uint w = ((s >> ((s >> 28u) + 4u)) ^ s) * 277803737u;
    return (w >> 22u) ^ w;
}

float RainRand01(inout uint s)
{
    s = RainPcg(s);
    return float(s & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

// ---- Pass 0: Clear indirect draw arguments -------------------------------------------
[numthreads(1, 1, 1)]
void RainClearArgsCS()
{
    RWByteAddressBuffer dropArgs   = ResourceDescriptorHeap[g_Rain.dropArgsUav];
    RWByteAddressBuffer splashArgs = ResourceDescriptorHeap[g_Rain.splashArgsUav];
    // drawIndirectSignature layout (20 bytes): [0]=drawId, [4]=VertexCount(6), [8]=InstanceCount(0), [12]=StartVertex(0), [16]=StartInstance(0)
    dropArgs.Store4(0, uint4(0u, 6u, 0u, 0u));
    dropArgs.Store(16u, 0u);
    splashArgs.Store4(0, uint4(0u, 6u, 0u, 0u));
    splashArgs.Store(16u, 0u);
    if ((g_Rain.flags & 4u) != 0u && g_Rain.splashCursorUav != kInvalidIndex)
    {
        RWByteAddressBuffer cursor = ResourceDescriptorHeap[g_Rain.splashCursorUav];
        cursor.Store(0, 0u);
    }
}

// ---- Pass 1: Simulate camera-local wrapping rain box + occlusion + splash spawn ------
[numthreads(64, 1, 1)]
void RainSimCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;
    // The first frame places every drop there can be: stronger rain later only needs to use more of them.
    if (idx >= g_Rain.activeDrops && (g_Rain.flags & 1u) == 0u) return;

    RWStructuredBuffer<RainDrop> drops = ResourceDescriptorHeap[g_Rain.dropsUav];
    const float3 boxMin  = g_Rain.boxCenter.xyz - g_Rain.boxHalf.xyz;
    const float3 boxSize = g_Rain.boxHalf.xyz * 2.0;

    RainDrop d;
    if ((g_Rain.flags & 1u) != 0u)
    {
        uint rng = RainPcg(idx ^ (g_Rain.frameSeed * 1664525u + 1013904223u));
        d.pos   = boxMin + float3(RainRand01(rng), RainRand01(rng), RainRand01(rng)) * boxSize;
        d.speed = lerp(11.5, 16.5, RainRand01(rng));
        d.prevPos = d.pos;
        d.seed  = rng;
        if (idx >= g_Rain.activeDrops)
        {
            drops[idx] = d;
            return;
        }
    }
    else
    {
        d = drops[idx];
        d.pos -= g_Rain.originDelta.xyz;
    }

    const float2 windXZ = g_View.treeWind.xy * g_Rain.windLateral;
    const float3 vel    = float3(windXZ.x, -d.speed, windXZ.y);
    const float  dt     = g_Rain.boxCenter.w;
    const float3 oldPos = d.pos;
    d.pos += vel * dt;

    // Wrap into camera-local box so drops stay anchored in world space as the camera moves.
    const float3 rel     = d.pos - boxMin;
    const float3 wrapped = rel - boxSize * floor(rel / boxSize);
    const bool   didWrap = any(abs(wrapped - rel) > 0.05);
    d.pos     = boxMin + wrapped;
    d.prevPos = didWrap ? d.pos : oldPos;
    drops[idx] = d;

    // Top-down rain occlusion test: drops below a roof/overhang are hidden.
    const float coverY = RainCoverHeight(d.pos);

    // Spawn a splash where a falling drop just crossed the top-down occlusion surface.
    if (!didWrap && (g_Rain.flags & 2u) != 0u && coverY > -1e8 && oldPos.y >= coverY - 0.02 && d.pos.y < coverY)
    {
        const float3 hitPos = float3(d.pos.x, coverY + 0.015, d.pos.z);
        const float distSq  = dot(hitPos - g_View.cameraPos.xyz, hitPos - g_View.cameraPos.xyz);
        if (distSq > 0.64 && distSq < 484.0)  // 0.8 m .. 22 m from camera
        {
            uint rng = RainPcg(d.seed ^ g_Rain.frameSeed);
            if (RainRand01(rng) < 0.28)
            {
                RWByteAddressBuffer cursor = ResourceDescriptorHeap[g_Rain.splashCursorUav];
                uint rawSlot;
                cursor.InterlockedAdd(0, 1u, rawSlot);
                const uint slot = rawSlot % g_Rain.maxSplashes;
                RWStructuredBuffer<RainSplash> splashes = ResourceDescriptorHeap[g_Rain.splashesUav];
                RainSplash sp;
                sp.pos    = hitPos;
                sp.age    = 0.0;
                sp.maxAge = lerp(0.18, 0.30, RainRand01(rng));
                sp.size   = lerp(0.08, 0.15, RainRand01(rng));
                sp.seed   = rng;
                sp.pad    = 0u;
                splashes[slot] = sp;
            }
        }
    }

    // Check visibility: above cover, inside camera frustum, within near/far bounds.
    bool visible = (d.pos.y >= coverY - 0.05);
    float3 toCam = g_View.cameraPos.xyz - d.pos;
    float  dist  = length(toCam);
    float  alpha = 0.0;
    float2 screenPx = 0.0;
    float  viewZ = 0.0;

    if (visible && dist > 0.35 && dist < 25.0)
    {
        const float4 clip = mul(float4(d.pos, 1.0), g_View.viewProjNoJitter);
        viewZ = clip.w;
        if (viewZ > 0.35 && viewZ < 24.0)
        {
            const float2 ndc = clip.xy / viewZ;
            if (all(abs(ndc) <= 1.15))
            {
                screenPx = (ndc * float2(0.5, -0.5) + 0.5) * g_View.viewport;
                const float3 normOff = abs(d.pos - g_Rain.boxCenter.xyz) / g_Rain.boxHalf.xyz;
                const float edgeFade = saturate(1.0 - max(max(normOff.x, normOff.y), normOff.z));
                const float nearFade = smoothstep(0.35, 1.45, dist);
                const float farFade  = 1.0 - smoothstep(14.0, 23.0, dist);
                alpha = smoothstep(0.0, 0.22, edgeFade) * nearFade * farFade * (0.54 + 0.40 * g_Rain.camVel.w);
            }
            else visible = false;
        }
        else visible = false;
    }
    else visible = false;

    if (alpha <= 0.004) visible = false;

    // Evaluate lighting once per visible drop via EvaluateParticleLightingCore.
    float3 dropLight = 0.0;
    if (visible)
    {
        const float3 viewDir = -toCam / max(dist, 1e-4);
        const float3 nDrop   = normalize(float3(-viewDir.x, 0.45, -viewDir.z));
        float3 sunIrr, localAmb;
        EvaluateParticleLightingCore(d.pos, nDrop, viewDir, screenPx, viewZ,
                                     0.65, kInvalidIndex, 0.0, kInvalidIndex, sunIrr, localAmb);
        const float  sunPhase = (g_View.sunDirection.w > 0.0) ? DualLobeHG(dot(viewDir, g_View.sunDirection.xyz), 0.72) : 0.0;
        const float3 skySpec  = SkyColor(normalize(float3(viewDir.x, 0.30, viewDir.z))) * g_View.skyZenith.w;
        dropLight = min(sunIrr * (0.28 + 0.85 * sunPhase) + localAmb * 0.75 + skySpec * 0.30, 10.0.xxx);
    }

    // Wave-compacted append to visible drop list & indirect draw instance count.
    const uint lane  = WavePrefixCountBits(visible);
    const uint total = WaveActiveCountBits(visible);
    uint base = 0u;
    if (WaveIsFirstLane() && total > 0u)
    {
        RWByteAddressBuffer args = ResourceDescriptorHeap[g_Rain.dropArgsUav];
        args.InterlockedAdd(8u, total, base);
    }
    base = WaveReadLaneFirst(base);
    if (visible)
    {
        RWStructuredBuffer<VisibleRainDrop> visOut = ResourceDescriptorHeap[g_Rain.visDropsUav];
        VisibleRainDrop vd;
        vd.pos   = d.pos;
        vd.alpha = alpha;
        vd.light = dropLight;
        vd.speed = d.speed;
        visOut[base + lane] = vd;
    }
}

// ---- Pass 2: Age & cull splashes -----------------------------------------------------
[numthreads(64, 1, 1)]
void RainSplashSimCS(uint3 tid : SV_DispatchThreadID)
{
    const uint idx = tid.x;
    if (idx >= g_Rain.maxSplashes) return;

    RWStructuredBuffer<RainSplash> splashes = ResourceDescriptorHeap[g_Rain.splashesUav];
    RainSplash sp = splashes[idx];

    if ((g_Rain.flags & 4u) != 0u)
    {
        sp.age    = 1.0;
        sp.maxAge = 0.0;
        splashes[idx] = sp;
        return;
    }

    bool visible = false;
    float phase = 0.0;
    float3 splashLight = 0.0;

    if (sp.maxAge > 0.0 && sp.age < sp.maxAge)
    {
        sp.pos -= g_Rain.originDelta.xyz;
        sp.age += g_Rain.boxCenter.w;
        splashes[idx] = sp;

        if (sp.age < sp.maxAge)
        {
            phase = saturate(sp.age / sp.maxAge);
            const float3 toCam = g_View.cameraPos.xyz - sp.pos;
            const float  dist  = length(toCam);
            if (dist > 0.4 && dist < 24.0)
            {
                const float4 clip = mul(float4(sp.pos, 1.0), g_View.viewProjNoJitter);
                if (clip.w > 0.4 && clip.w < 24.0)
                {
                    const float2 ndc = clip.xy / clip.w;
                    if (all(abs(ndc) <= 1.08))
                    {
                        visible = true;
                        const float2 screenPx = (ndc * float2(0.5, -0.5) + 0.5) * g_View.viewport;
                        const float3 viewDir  = -toCam / max(dist, 1e-4);
                        float3 sunIrr, localAmb;
                        EvaluateParticleLightingCore(sp.pos, float3(0.0, 1.0, 0.0), viewDir, screenPx, clip.w,
                                                     0.55, kInvalidIndex, 0.0, kInvalidIndex, sunIrr, localAmb);
                        const float3 skySpec = SkyColor(float3(0.0, 1.0, 0.0)) * g_View.skyZenith.w;
                        splashLight = min(sunIrr * 0.45 + localAmb * 0.75 + skySpec * 0.35, 8.0.xxx);
                    }
                }
            }
        }
    }

    const uint lane  = WavePrefixCountBits(visible);
    const uint total = WaveActiveCountBits(visible);
    uint base = 0u;
    if (WaveIsFirstLane() && total > 0u)
    {
        RWByteAddressBuffer args = ResourceDescriptorHeap[g_Rain.splashArgsUav];
        args.InterlockedAdd(8u, total, base);
    }
    base = WaveReadLaneFirst(base);
    if (visible)
    {
        RWStructuredBuffer<VisibleSplash> visOut = ResourceDescriptorHeap[g_Rain.visSplashesUav];
        VisibleSplash vs;
        vs.pos         = sp.pos;
        vs.phase       = phase;
        vs.light       = splashLight;
        vs.sizeAndSeed = (f32tof16(sp.size) & 0xFFFFu) | ((sp.seed & 0xFFFFu) << 16u);
        visOut[base + lane] = vs;
    }
}

// ---- Pass 3a: Cheap distant rain veil beyond the 18 m particle box -------------------
struct DistantVSOut
{
    float4 position : SV_Position;
    float2 uv       : TEXCOORD0;
};

struct RainPSOut
{
    float4 color    : SV_Target0;
    float  reactive : SV_Target1;
};

DistantVSOut RainDistantVS(uint vid : SV_VertexID)
{
    DistantVSOut o;
    const float2 p = float2((vid == 2u) ? 3.0 : -1.0, (vid == 1u) ? -3.0 : 1.0);
    o.position = float4(p, 0.0, 1.0);
    o.uv       = p * float2(0.5, -0.5) + 0.5;
    return o;
}

RainPSOut RainDistantPS(DistantVSOut i)
{
    RainPSOut o;
    o.color    = 0.0;
    o.reactive = 0.0;

    const float rain = g_Rain.camVel.w;
    if (rain <= 0.01) discard;

    Texture2D<float> depthTex = ResourceDescriptorHeap[g_Rain.sceneDepthSrv];
    const float d = depthTex.Load(int3(int2(i.position.xy), 0));
    const float nearZ = max(g_View.cameraForward.w, 1e-4);
    const float sceneLinZ = (d > 1e-6) ? (nearZ / d) : 200.0;
    // Only visible beyond the near particle box (~15..65 m).
    const float farMask = smoothstep(14.0, 42.0, sceneLinZ);
    if (farMask <= 0.005) discard;

    // World ray direction for camera-rotation-locked sheet pattern (no screen-swimming on camera turns).
    const float2 ndc = i.uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
    const float4 fp  = mul(float4(ndc, 0.5, 1.0), g_View.invViewProj);
    const float3 dir = normalize(fp.xyz / max(fp.w, 1e-5) - g_View.cameraPos.xyz);

    // Fade gently when looking straight up or straight down.
    const float horizMask = saturate(1.0 - abs(dir.y) * 1.15);
    const float azim = atan2(dir.z, dir.x);
    const float slant = dot(float2(-dir.z, dir.x), g_View.treeWind.xy) * g_Rain.windLateral * 0.04;
    const float u1 = azim * 26.0 + dir.y * slant * 22.0;
    const float v1 = dir.y * 12.0 + g_Rain.originDelta.w * 7.5;
    const float u2 = azim * 48.0 + dir.y * slant * 38.0 + 13.7;
    const float v2 = dir.y * 18.0 + g_Rain.originDelta.w * 11.0;

    const float s1 = WetNoise(float2(u1, v1 * 0.35));
    const float s2 = WetNoise(float2(u2, v2 * 0.35));
    const float sheet = saturate((s1 * 0.6 + s2 * 0.4 - 0.38) * 1.9);

    const float alpha = sheet * farMask * horizMask * rain * 0.14;
    if (alpha <= 0.002) discard;

    const float3 veilCol = SkyColor(normalize(float3(dir.x, 0.25, dir.z))) * g_View.skyZenith.w * 0.65 +
                           g_View.sunColor.rgb * 0.08;
    o.color    = float4(veilCol * alpha, alpha);
    o.reactive = saturate(alpha * 1.2);
    return o;
}

// ---- Pass 3b: Motion-blurred rain streaks (instanced quads) --------------------------
struct StreakVSOut
{
    float4 position : SV_Position;
    float2 uv       : TEXCOORD0;
    float3 light    : TEXCOORD1;
    float  alpha    : TEXCOORD2;
    float  dropLinZ : TEXCOORD3;
};

static const float2 kQuadCorners[6] = {
    float2(-1.0, 0.0), float2( 1.0, 0.0), float2(-1.0, 1.0),
    float2( 1.0, 0.0), float2( 1.0, 1.0), float2(-1.0, 1.0)
};

StreakVSOut RainStreakVS(uint vid : SV_VertexID, uint iid : SV_InstanceID)
{
    StreakVSOut o = (StreakVSOut)0;
    StructuredBuffer<VisibleRainDrop> drops = ResourceDescriptorHeap[g_Rain.visDropsSrv];
    const VisibleRainDrop d = drops[iid];

    const float2 windXZ  = g_View.treeWind.xy * g_Rain.windLateral;
    const float3 dropVel = float3(windXZ.x, -d.speed, windXZ.y);
    // Relative velocity of drop vs translational camera velocity * exposure shutter time.
    const float3 relVel  = dropVel - g_Rain.camVel.xyz * 0.65;
    const float  shutter = g_Rain.boxHalf.w;

    const float3 pHead = d.pos;
    const float3 pTail = d.pos - relVel * shutter;

    const float4 cHead = mul(float4(pHead, 1.0), g_View.viewProj);
    const float4 cTail = mul(float4(pTail, 1.0), g_View.viewProj);
    if (cHead.w <= 0.1 || cTail.w <= 0.1)
    {
        o.position = float4(0.0, 0.0, -2.0, 1.0);
        return o;
    }

    const float2 ndcHead = cHead.xy / cHead.w;
    const float2 ndcTail = cTail.xy / cTail.w;
    const float2 pxHead  = ndcHead * (0.5 * g_View.viewport);
    const float2 pxTail  = ndcTail * (0.5 * g_View.viewport);

    float2 segPx = pxTail - pxHead;
    float  segLen = length(segPx);
    const float maxLen = g_View.viewport.y * 0.18;
    if (segLen > maxLen)
    {
        segPx *= (maxLen / segLen);
        segLen = maxLen;
    }
    const float2 dirPx  = (segLen > 1e-3) ? (segPx / segLen) : float2(0.0, 1.0);
    const float2 perpPx = float2(-dirPx.y, dirPx.x);

    // Physical width (~3.5 mm) clamped to >= 1.35 px with energy-conserving opacity scaling.
    const float focalY = g_View.jitter.w * 0.5 * g_View.viewport.y;
    const float worldW = 0.0038 * focalY / max(cHead.w, 0.35);
    const float drawW  = max(worldW, 1.35);
    const float energyScale = saturate(worldW / drawW);

    const float2 corner = kQuadCorners[vid];
    const float2 pxPos  = pxHead + dirPx * (corner.y * max(segLen, 3.0)) + perpPx * (corner.x * drawW * 0.5);
    const float2 outNdc = pxPos / (0.5 * g_View.viewport);
    const float  outZ   = lerp(cHead.z / cHead.w, cTail.z / cTail.w, corner.y);
    const float  outLinZ = lerp(cHead.w, cTail.w, corner.y);

    o.position = float4(outNdc, outZ, 1.0);
    o.uv       = float2(corner.x * 0.5 + 0.5, corner.y);
    o.light    = d.light;
    o.alpha    = d.alpha * lerp(0.35, 1.0, energyScale);
    o.dropLinZ = outLinZ;
    return o;
}

RainPSOut RainStreakPS(StreakVSOut i)
{
    RainPSOut o;
    o.color    = 0.0;
    o.reactive = 0.0;

    Texture2D<float> depthTex = ResourceDescriptorHeap[g_Rain.sceneDepthSrv];
    const float d = depthTex.Load(int3(int2(i.position.xy), 0));
    const float nearZ = max(g_View.cameraForward.w, 1e-4);
    const float sceneLinZ = (d > 1e-6) ? (nearZ / d) : 1e6;
    // Soft fade near opaque surfaces so drops never show hard clipping seams.
    const float depthFade = smoothstep(0.0, 0.35, sceneLinZ - i.dropLinZ);
    if (depthFade <= 0.004) discard;

    // Cross-section & longitudinal teardrop taper (brighter near head y=0, soft tail y=1).
    const float radial = 1.0 - abs(i.uv.x * 2.0 - 1.0);
    const float headTaper = smoothstep(0.0, 0.14, i.uv.y) * smoothstep(1.0, 0.08, i.uv.y);
    const float shape = (radial * radial) * headTaper;
    const float alpha = saturate(shape * i.alpha * depthFade);
    if (alpha <= 0.003) discard;

    o.color    = float4(i.light * alpha, alpha);
    o.reactive = saturate(alpha * 1.6);
    return o;
}

// ---- Pass 3c: Occlusion-driven surface splash crown flipbook -------------------------
struct SplashVSOut
{
    float4 position : SV_Position;
    float2 uv       : TEXCOORD0;
    float3 light    : TEXCOORD1;
    float  phase    : TEXCOORD2;
    float  linZ     : TEXCOORD3;
    nointerpolation uint seed : TEXCOORD4;
};

SplashVSOut RainSplashVS(uint vid : SV_VertexID, uint iid : SV_InstanceID)
{
    SplashVSOut o = (SplashVSOut)0;
    StructuredBuffer<VisibleSplash> splashes = ResourceDescriptorHeap[g_Rain.visSplashesSrv];
    const VisibleSplash sp = splashes[iid];
    const float sz = f16tof32(sp.sizeAndSeed & 0xFFFFu);

    const float3 toCam = g_View.cameraPos.xyz - sp.pos;
    const float3 right = normalize(cross(float3(0.0, 1.0, 0.0), float3(toCam.x, 0.0, toCam.z) + 1e-5));
    const float3 up    = float3(0.0, 1.0, 0.0);

    const float2 corner = kQuadCorners[vid];
    const float  w = sz * (0.65 + 0.55 * sp.phase);
    const float  h = sz * (0.50 + 0.65 * sin(sp.phase * 3.14159265));
    const float3 wp = sp.pos + right * (corner.x * w) + up * (corner.y * h);

    const float4 clip = mul(float4(wp, 1.0), g_View.viewProj);
    o.position = clip;
    o.uv       = float2(corner.x * 0.5 + 0.5, corner.y);
    o.light    = sp.light;
    o.phase    = sp.phase;
    o.linZ     = clip.w;
    o.seed     = sp.sizeAndSeed >> 16u;
    return o;
}

RainPSOut RainSplashPS(SplashVSOut i)
{
    RainPSOut o;
    o.color    = 0.0;
    o.reactive = 0.0;

    Texture2D<float> depthTex = ResourceDescriptorHeap[g_Rain.sceneDepthSrv];
    const float d = depthTex.Load(int3(int2(i.position.xy), 0));
    const float nearZ = max(g_View.cameraForward.w, 1e-4);
    const float sceneLinZ = (d > 1e-6) ? (nearZ / d) : 1e6;
    const float depthFade = smoothstep(-0.08, 0.14, sceneLinZ - i.linZ);
    if (depthFade <= 0.004) discard;

    const float p = i.phase;
    const float2 c = float2(i.uv.x * 2.0 - 1.0, i.uv.y);  // x in [-1,1], y in [0,1] from ground up

    // 1. Delicate expanding hollow base splash ring + soft mist puff
    const float rRing = length(float2(c.x / max(0.30 + 0.65 * p, 0.1), (c.y - 0.10) / 0.16));
    const float ring  = exp(-pow((rRing - 0.72) * 5.5, 2.0)) * (1.0 - p);
    const float mist  = smoothstep(0.95, 0.15, length(float2(c.x * 1.1, (c.y - 0.22) * 2.2))) * (1.0 - p) * 0.30;

    // 2. Randomized fine spray filaments/droplets per splash seed (no uniform paw-print pattern)
    float droplets = 0.0;
    uint rng = RainPcg(i.seed + 7919u);
    [unroll] for (int k = 0; k < 4; ++k)
    {
        const float rA = RainRand01(rng) * 2.0 - 1.0;
        const float rH = lerp(1.15, 1.95, RainRand01(rng));
        const float rS = lerp(0.055, 0.095, RainRand01(rng));
        const float2 dp = float2(rA * 0.85 * p, max(rH * p - 1.75 * p * p, 0.03));
        const float dist = length((c - dp) * float2(1.15, 1.55));
        droplets += smoothstep(rS, rS * 0.15, dist);
    }

    const float shape = saturate(ring * 0.55 + mist + droplets * 0.50) * smoothstep(0.0, 0.10, p) * (1.0 - smoothstep(0.60, 1.0, p));
    const float alpha = saturate(shape * 0.52 * depthFade);
    if (alpha <= 0.004) discard;

    o.color    = float4(i.light * alpha, alpha);
    o.reactive = saturate(alpha * 1.4);
    return o;
}

// ---- Pass 4 (Slice 6): Optional refracting rain drops on the camera lens -------------
// push: [1] src color SRV  [2] dst color UAV  [3] width  [4] height  [5] rainIntensity (bits)  [6] clock (bits)
float2 LensDropLayer(float2 uv, float scale, float clock, float rain, out float mask, out float rim)
{
    const float2 grid = float2(scale * 1.35, scale);
    float2 st = uv * grid;
    const float colIdx = floor(st.x);
    const float colRnd = WetHash2(float2(colIdx, scale * 3.1));
    // Each column slides downward at its own speed with gentle horizontal wobble.
    const float t = clock * (0.25 + 0.45 * colRnd) + colRnd * 19.3;
    st.y -= t * 0.50;
    const float2 cell = floor(st);
    const float2 f    = frac(st) - 0.5;
    const float  rnd  = WetHash2(cell + scale * 11.7);

    mask = 0.0;
    rim  = 0.0;
    if (rnd > rain * 0.72) return 0.0;

    // Wobble horizontally as the bead slides down the glass.
    const float wobble = sin(st.y * 6.2831853 + rnd * 17.0) * 0.18;
    const float dropY  = -0.22 * sin(frac(t * 0.35 + rnd) * 6.2831853);
    const float2 pos   = float2(wobble, dropY);
    const float2 d     = (f - pos) * float2(1.0, 1.30);
    const float  r     = length(d);
    const float  rad   = lerp(0.11, 0.20, frac(rnd * 13.7));
    const float  mainDrop = smoothstep(rad, rad * 0.45, r);
    const float  edgeRing = smoothstep(rad, rad * 0.80, r) * smoothstep(rad * 0.55, rad * 0.85, r);

    // Fading wet micro-trail behind the sliding bead.
    const float trailY = saturate((f.y - pos.y) * 2.1);
    const float trailX = abs(f.x - wobble);
    const float trail  = smoothstep(rad * 0.48, rad * 0.14, trailX) * smoothstep(0.0, 0.14, trailY) * (1.0 - trailY) * 0.40;

    mask = saturate(mainDrop + trail);
    rim  = edgeRing;
    return d * mainDrop * 2.4 + float2(f.x - wobble, 0.0) * trail;
}

[numthreads(8, 8, 1)]
void RainLensCS(uint3 id : SV_DispatchThreadID)
{
    const uint w = PushU(3), h = PushU(4);
    if (id.x >= w || id.y >= h) return;

    Texture2D<float4>   src = ResourceDescriptorHeap[PushU(1)];
    RWTexture2D<float4> dst = ResourceDescriptorHeap[PushU(2)];

    const float2 uv     = (float2(id.xy) + 0.5) / float2(w, h);
    const float  aspect = float(w) / max(float(h), 1.0);
    const float  rain   = asfloat(PushU(5));
    const float  clock  = asfloat(PushU(6));

    const float2 suv = float2(uv.x * aspect, uv.y);
    float m1, m2, r1, r2;
    const float2 n1 = LensDropLayer(suv, 4.2, clock, rain, m1, r1);
    const float2 n2 = LensDropLayer(suv + float2(3.1, 1.7), 7.6, clock * 0.70, rain, m2, r2);

    const float  mask   = saturate(m1 + m2 * 0.75);
    const float  edge   = saturate(r1 + r2 * 0.65);
    const float2 offset = (n1 + n2 * 0.60) * 0.045;

    const float2 refrUv = clamp(uv - offset, 0.001, 0.999);
    float4 col = src.SampleLevel(g_LinearClamp, refrUv, 0);

    if (mask > 0.01)
    {
        // Pure transparent glass-bead refraction with subtle meniscus specular glint.
        const float2 texel = float2(1.0 / float(w), 1.0 / float(h));
        float3 blur = col.rgb * 0.4 +
            (src.SampleLevel(g_LinearClamp, clamp(refrUv + texel * float2( 1.5,  1.5), 0.001, 0.999), 0).rgb +
             src.SampleLevel(g_LinearClamp, clamp(refrUv + texel * float2(-1.5,  1.5), 0.001, 0.999), 0).rgb +
             src.SampleLevel(g_LinearClamp, clamp(refrUv + texel * float2( 1.5, -1.5), 0.001, 0.999), 0).rgb +
             src.SampleLevel(g_LinearClamp, clamp(refrUv + texel * float2(-1.5, -1.5), 0.001, 0.999), 0).rgb) * 0.15;
        col.rgb = lerp(col.rgb, blur, mask * 0.55);

        const float rimUp   = pow(saturate(-offset.y * 22.0), 1.6) * (edge * 1.1 + mask * 0.25);
        const float rimDown = saturate( offset.y * 18.0) * (edge * 0.9 + mask * 0.15);
        const float3 skyHi  = max(SkyColor(float3(0.0, 0.85, 0.5)) * g_View.skyZenith.w, float3(0.40, 0.45, 0.52));
        col.rgb = col.rgb * (1.0 - rimDown * 0.18 - edge * 0.07) + skyHi * rimUp * 0.24;
    }

    dst[id.xy] = col;
}
