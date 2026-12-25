// =====================================================================================
// Phase 4 lighting & atmosphere passes (all compute):
//   TransmittanceLutCS   256x64   optical depth to the top of the atmosphere (0 below the horizon)
//   MultiScatterLutCS    32x32    isotropic multiple scattering (64 directions per texel)
//   SkyViewLutCS         192x108  sky radiance around the camera (per view)
//   AerialPerspectiveCS  32^3     in-scattering + transmittance along camera rays (per view)
//   SkyEnvCS / SkyEnvDownCS / SkyShCS   octahedral sky capture, mip chain, L2 SH irradiance
//   FogMediaCS           froxels: height fog density, clustered lights, sky/DDGI ambient (early, graphics queue)
//   FogInjectCS          froxels: + VSM/CSM-shadowed sun (single tap), temporal reprojection (async),
//                        jittered slices shared with FogMediaCS
//   FogIntegrateCS       front-to-back integration (energy conserving, Hillaire 2015)
//   AtmosphereApplyCS    sky background + aerial perspective + clouds + volumetric fog on SceneColor
// =====================================================================================
#include "Shading.hlsli"
#include "Atmosphere.hlsli"
#include "Clouds.hlsli"

float3 GreyLight(float3 c) { return lerp(c, dot(c, float3(0.2126, 0.7152, 0.0722)) * g_View.greyLight.rgb, g_View.greyLight.w); }  // T26.1
float3 AtmoSunIllum() { return g_View.sunDirection.w > 0.0 ? g_View.sunIlluminance.rgb : 0.0.xxx; }

float3 SphereFibonacci(uint i, uint n)
{
    const float phi = 2.0 * kAtmoPi * frac(float(i) * 0.61803399);
    const float z = 1.0 - (2.0 * float(i) + 1.0) / float(n);
    const float r = sqrt(saturate(1.0 - z * z));
    return float3(cos(phi) * r, z, sin(phi) * r);
}

// ---- transmittance LUT -----------------------------------------------------------------
// push: [1] LUT UAV
[numthreads(8, 8, 1)]
void TransmittanceLutCS(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= kTransmittanceLutSize)) return;
    const float2 uv = (float2(id.xy) + 0.5) / float2(kTransmittanceLutSize);
    float r, mu;
    TransmittanceRMu(uv, r, mu);
    const float3 ro = float3(0.0, r, 0.0);
    const float3 rd = float3(sqrt(saturate(1.0 - mu * mu)), mu, 0.0);
    float3 result = 0.0;
    if (RaySphere(ro, rd, AtmoBottom()) < 0.0)  // planet shadow: rays into the ground see no sun
    {
        const float tMax = max(RaySphere(ro, rd, AtmoTop()), 0.0);
        float3 depth = 0.0;
        const uint steps = 40;
        const float dt = tMax / steps;
        for (uint i = 0; i < steps; ++i)
        {
            const float3 p = ro + rd * ((i + 0.5) * dt);
            depth += SampleAtmoMedium(length(p) - AtmoBottom()).extinction * dt;
        }
        result = exp(-depth);
    }
    RWTexture2D<float4> lut = ResourceDescriptorHeap[PushU(1)];
    lut[id.xy] = float4(result, 1.0);
}

// ---- multiple scattering LUT (one 64-thread group per texel) ---------------------------
// push: [1] LUT UAV
groupshared float3 s_MsL[64];
groupshared float3 s_MsF[64];

[numthreads(64, 1, 1)]
void MultiScatterLutCS(uint3 gid : SV_GroupID, uint3 tid : SV_GroupThreadID)
{
    const float2 uv = (float2(gid.xy) + 0.5) / float2(kMultiScatterLutSize);
    const float muS = uv.x * 2.0 - 1.0;
    const float r = AtmoBottom() + max(uv.y, 0.002) * (AtmoTop() - AtmoBottom());
    const float3 ro = float3(0.0, r, 0.0);
    const float3 sunDir = float3(sqrt(saturate(1.0 - muS * muS)), muS, 0.0);
    const float3 rd = SphereFibonacci(tid.x, 64);

    const float rb = AtmoBottom();
    const float tTop = RaySphere(ro, rd, AtmoTop());
    const float tGround = RaySphere(ro, rd, rb);
    const float tMax = tGround >= 0.0 ? min(tGround, max(tTop, 0.0)) : max(tTop, 0.0);
    const float isoPhase = 1.0 / (4.0 * kAtmoPi);
    float3 L = 0.0, F = 0.0, T = 1.0;
    const uint steps = 20;
    for (uint i = 0; i < steps; ++i)
    {
        const float t0 = tMax * float(i) / steps, t1 = tMax * float(i + 1) / steps;
        const float dt = t1 - t0;
        const float3 p = ro + rd * (0.5 * (t0 + t1));
        const float h = length(p);
        const AtmoMedium m = SampleAtmoMedium(h - rb);
        const float3 scat = m.scatRay + m.scatMie;
        const float3 sunT = SampleSunTransmittance(h, dot(p / h, sunDir));
        const float3 sampleT = exp(-m.extinction * dt);
        const float3 ext = max(m.extinction, 1e-6);
        const float3 S = scat * isoPhase * sunT;
        L += T * (S - S * sampleT) / ext;
        F += T * (scat - scat * sampleT) / ext;
        T *= sampleT;
    }
    if (tGround >= 0.0)
    {
        const float3 p = ro + rd * tGround;
        const float3 up = normalize(p);
        const float mu = dot(up, sunDir);
        L += T * SampleTransmittance(rb, mu) * saturate(mu) * g_View.atmoGround.rgb / kAtmoPi;
    }
    s_MsL[tid.x] = L;
    s_MsF[tid.x] = F;
    GroupMemoryBarrierWithGroupSync();
    [unroll]
    for (uint s = 32; s > 0; s >>= 1)
    {
        if (tid.x < s)
        {
            s_MsL[tid.x] += s_MsL[tid.x + s];
            s_MsF[tid.x] += s_MsF[tid.x + s];
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (tid.x == 0)
    {
        const float3 L2 = s_MsL[0] / 64.0;  // second order (isotropic phase already applied)
        const float3 fms = s_MsF[0] / 64.0;
        RWTexture2D<float4> lut = ResourceDescriptorHeap[PushU(1)];
        lut[gid.xy] = float4(L2 / max(1.0 - fms, 1e-3), 1.0);
    }
}

// ---- sky-view LUT (per view) -------------------------------------------------------------
// push: [1] LUT UAV
[numthreads(8, 8, 1)]
void SkyViewLutCS(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= kSkyViewLutSize)) return;
    const float2 uv = (float2(id.xy) + 0.5) / float2(kSkyViewLutSize);
    const float viewHeight = AtmoCameraRadius();
    float cosViewZenith, cosLightView;
    SkyViewUvToDir(uv, viewHeight, cosViewZenith, cosLightView);
    const float sinViewZenith = sqrt(saturate(1.0 - cosViewZenith * cosViewZenith));
    const float3 rd = float3(cosLightView * sinViewZenith, cosViewZenith, sqrt(saturate(1.0 - cosLightView * cosLightView)) * sinViewZenith);
    const float muS = g_View.sunDirection.y;
    const float3 sunLocal = float3(sqrt(saturate(1.0 - muS * muS)), muS, 0.0);
    float3 T;
    const float3 L = IntegrateAtmosphere(float3(0.0, viewHeight, 0.0), rd, 1e9, 30, sunLocal, AtmoSunIllum(), true, T) + NightGlow(rd);
    RWTexture2D<float4> lut = ResourceDescriptorHeap[PushU(1)];
    lut[id.xy] = float4(L, 1.0);
}

float3 CameraRayDir(float2 uv)
{
    const float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
    if ((g_View.meshletFlags & 2u) != 0u) return g_View.cameraForward.xyz;
    const float4 p = mul(float4(ndc, 1e-4, 1.0), g_View.invViewProj);  // a point far away: next to the lens the digits run out high above the ground
    return normalize(p.xyz / p.w - g_View.cameraPos.xyz);
}

// ---- aerial perspective volume (per view) ----------------------------------------------
// push: [1] 3D UAV (rgb in-scattering, a = mean transmittance)
[numthreads(8, 8, 1)]
void AerialPerspectiveCS(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= kAerialSlices)) return;
    RWTexture3D<float4> outVol = ResourceDescriptorHeap[PushU(1)];
    const float2 uv = (float2(id.xy) + 0.5) / float(kAerialSlices);
    const float3 rd = CameraRayDir(uv);
    const float rb = AtmoBottom();
    const float3 ro = float3(0.0, AtmoCameraRadius(), 0.0);
    const float3 sunDir = g_View.sunDirection.xyz;
    const float3 illum = AtmoSunIllum();
    const float cosTheta = dot(rd, sunDir);
    const float phR = RayleighPhase(cosTheta), phM = MiePhase(cosTheta, g_View.atmoMie.w);
    const float tGround = RaySphere(ro, rd, rb);
    float3 L = 0.0, T = 1.0;
    float tPrev = 0.0;
    for (uint s = 0; s < kAerialSlices; ++s)
    {
        float tEnd = AerialSliceDistance(float(s + 1));
        if (tGround >= 0.0) tEnd = min(tEnd, tGround);
        const uint sub = 2;
        const float dt = max(tEnd - tPrev, 0.0) / sub;
        for (uint k = 0; k < sub; ++k)
        {
            const float3 p = ro + rd * (tPrev + (k + 0.5) * dt);
            const float h = length(p);
            const float muS = dot(p / h, sunDir);
            const AtmoMedium m = SampleAtmoMedium(h - rb);
            const float3 S = illum * ((m.scatRay * phR + m.scatMie * phM) * SampleSunTransmittance(h, muS) +
                                      (m.scatRay + m.scatMie) * SampleMultiScatter(h, muS));
            const float3 sampleT = exp(-m.extinction * dt);
            L += T * (S - S * sampleT) / max(m.extinction, 1e-6);
            T *= sampleT;
        }
        tPrev = max(tEnd, tPrev);
        outVol[uint3(id.xy, s)] = float4(L, dot(T, 1.0 / 3.0));
    }
}

// ---- sky capture (octahedral, world space) + mips + SH ---------------------------------
// L2 SH irradiance / pi from the previous capture, read through its UAV (this pass rewrites it).
float3 EvalSkyShUav(RWStructuredBuffer<float4> sh, float3 n)
{
    const float x = n.x, y = n.y, z = n.z;
    const float3 e = sh[0].rgb + sh[1].rgb * y + sh[2].rgb * z + sh[3].rgb * x + sh[4].rgb * (x * y) + sh[5].rgb * (y * z) +
                     sh[6].rgb * (3.0 * z * z - 1.0) + sh[7].rgb * (x * z) + sh[8].rgb * (x * x - y * y);
    return all(isfinite(e)) ? max(e, 0.0) : 0.0.xxx;  // first capture: the buffer holds no SH yet
}

// T7.3 cirrus: a thin 2D layer on the sphere cirrusParams.w km above the ground (tiling noise from
// CirrusNoiseCS), lit by the sun through the atmosphere (transmittance LUT at the layer point, earth
// shadow after sunset), an ice-crystal phase (forward HG + weak back lobe), the moon and `ambient`
// (sky irradiance / pi). Returns rgb = radiance reaching the camera, a = share of the background it
// hides; composite L = L * (1 - a) + rgb. Applied behind the volumetric clouds.
static const float kCirrusTileKm = 48.0;  // AtmosphereRenderer::kCirrusTileKm
float4 CirrusLayer(float3 dir, float3 ambient)
{
    if (g_View.cirrusSrv == kInvalidIndex || dir.y <= 0.0) return 0.0;
    const float camR = AtmoCameraRadius();
    const float layerR = AtmoBottom() + g_View.cirrusParams.w;
    if (camR >= layerR) return 0.0;
    const float3 ro = float3(0.0, camR, 0.0);
    const float t = RaySphere(ro, dir, layerR);
    if (t <= 0.0) return 0.0;
    const float3 p = ro + dir * t;
    const float3 up = normalize(p);
    Texture2D<float4> tex = ResourceDescriptorHeap[g_View.cirrusSrv];
    const float2 uv = (p.xz + g_View.cameraPos.xz * 0.001 + g_View.cirrusParams.yz) / kCirrusTileKm;
    // The mip map by how far one pixel reaches there: along the layer it grows with the slant.
    const float texelKm = kCirrusTileKm / 1024.0, slant = max(dot(up, dir), 0.02);
    const float pixelKm = t * 0.0011 / sqrt(slant);
    const float lod = max(log2(pixelKm / texelKm), 0.0);
    const float4 n = tex.SampleLevel(g_LinearWrap, uv, lod);
    // The same again, five times finer, moved about a little by the first: what one texel is too large for.
    const float4 f = tex.SampleLevel(g_LinearWrap, uv * 5.0 + 0.61 + (n.gr - 0.5) * 0.006, lod + 2.32);
    const float4 g = tex.SampleLevel(g_LinearWrap, uv * 3.0 + 0.37 + (n.rg - 0.5) * 0.006, lod + 1.58);
    const float cov = g_View.cirrusParams.x;
    const float field = n.r - (1.0 - cov);
    const float mask = smoothstep(-0.18, 0.42, field);
    // Tails where the cloud is thin, a veil with fine texture where it is thick, puffs in some places.
    const float tails = n.g * (0.45 + 1.0 * g.g + 0.3 * g.a) * (0.45 + 0.7 * f.a + 0.6 * f.g);
    const float veil = smoothstep(0.1, 0.75, field) * (0.35 + 0.65 * n.a) * (0.7 + 0.6 * f.r);
    const float puffs = smoothstep(0.62, 0.85, f.r * 0.25 + g.r * 0.35 + n.a * 0.5) * n.b * (0.4 + f.b);
    // Towards full cover they grow together into a milky sheet (cirrostratus) in which the single tails are lost.
    const float sheet = smoothstep(0.5, 0.95, cov) * smoothstep(-0.1, 0.5, field);
    const float tau = (mask * (1.5 * tails * (1.0 - 0.7 * sheet) + 0.35 * veil + 0.3 * puffs) + sheet * (0.14 + 0.22 * n.r)) / lerp(1.0, slant, 0.5);
    float a = (1.0 - exp(-tau)) * smoothstep(0.0, 0.06, dir.y);
    if (a <= 0.002) return 0.0;

    const float3 sun = g_View.sunDirection.xyz;
    const float rb = AtmoBottom() / layerR;
    const float muHorizon = -sqrt(saturate(1.0 - rb * rb));
    const float muS = dot(up, sun);
    const float3 sunT = SampleTransmittance(layerR, muS) * smoothstep(muHorizon - 0.01, muHorizon + 0.02, muS);
    const float c = dot(dir, sun);
    const float phase = 0.7 * HenyeyGreenstein(c, 0.8) + 0.3 * HenyeyGreenstein(c, -0.15) + 0.06 * a;  // the last: light scattered more than once, to all sides
    float3 Lc = AtmoSunIllum() * sunT * phase + ambient;
    if (g_View.moonDirection.w > 0.0)
    {
        const float3 md = g_View.moonDirection.xyz;
        Lc += g_View.moonColor.rgb * HenyeyGreenstein(dot(dir, md), 0.6) * step(muHorizon, dot(up, md));
    }
    // air between the camera and the layer
    const float3 tv = saturate(SampleTransmittance(camR, dir.y) / max(SampleTransmittance(layerR, dot(up, dir)), 1e-4));
    return float4(Lc * a * tv, a * dot(tv, 1.0 / 3.0));
}

// push: [1] env mip 0 UAV  [2] size  [3] SH UAV (previous capture; cloud ambient)  [4] tile origin (x | y << 16)
[numthreads(8, 8, 1)]
void SkyEnvCS(uint3 tid : SV_DispatchThreadID)
{
    const uint size = PushU(2);
    const uint2 id = tid.xy + uint2(PushU(4) & 0xffffu, PushU(4) >> 16);
    if (any(id.xy >= size)) return;
    const float2 oct = (float2(id.xy) + 0.5) / float(size) * 2.0 - 1.0;
    const float3 dir = OctDecode(oct);
    float3 T;
    float3 L = IntegrateAtmosphere(float3(0.0, AtmoCameraRadius(), 0.0), dir, 1e9, 24, g_View.sunDirection.xyz, AtmoSunIllum(), true, T) + NightGlow(dir);
    RWStructuredBuffer<float4> sh = ResourceDescriptorHeap[PushU(3)];
    if (g_View.cirrusSrv != kInvalidIndex && dir.y > 0.0)
    {
        const float4 ci = CirrusLayer(dir, EvalSkyShUav(sh, float3(0.0, 1.0, 0.0)));
        L = L * (1.0 - ci.a) + ci.rgb;
    }
    // T7.6: from inside / above the layer the clouds are also below the horizon
    if (CloudsOn() && (dir.y > -0.05 || (CloudFlyThrough() && g_View.cameraPos.y >= g_View.cloudLayer.x)))
    {
        // clouds seen from the camera, without detail erosion: reflections, sky light and DDGI misses see them
        const CloudLighting l = CloudSetupLightingFrom(dir, EvalSkyShUav(sh, float3(0.0, 1.0, 0.0)), EvalSkyShUav(sh, float3(0.0, -1.0, 0.0)));
        const CloudMarch m = MarchClouds(g_View.cameraPos.xyz, dir, 0.0, 1e9, 32u, 0.5, false, 3u, l);
        L = L * m.transmittance + m.radiance;
    }
    RWTexture2D<float4> env = ResourceDescriptorHeap[PushU(1)];
    if (g_View.aurora.w > 0.0 && dir.y > 0.03)  // T26.1: behind the clouds, but these are few then
        L += NorthernLights(dir, 0.0) * 0.25;  // the picture shows them brighter than they are, as a camera would
    env[id.xy] = float4(GreyLight(L), 1.0);
}

// push: [1] source mip UAV  [2] destination mip UAV  [3] destination size
[numthreads(8, 8, 1)]
void SkyEnvDownCS(uint3 id : SV_DispatchThreadID)
{
    const uint size = PushU(3);
    if (any(id.xy >= size)) return;
    RWTexture2D<float4> src = ResourceDescriptorHeap[PushU(1)];
    RWTexture2D<float4> dst = ResourceDescriptorHeap[PushU(2)];
    const uint2 s = id.xy * 2;
    dst[id.xy] = 0.25 * (src[s] + src[s + uint2(1, 0)] + src[s + uint2(0, 1)] + src[s + uint2(1, 1)]);
}

// One 256-thread group projects a 32x32 mip of the capture onto L2 SH, convolves it with the
// clamped cosine lobe and stores irradiance / pi coefficients (polynomial form).
// push: [1] source mip UAV  [2] SH buffer UAV  [3] source size
groupshared float3 s_Sh[256][9];
groupshared float s_ShW[256];

[numthreads(256, 1, 1)]
void SkyShCS(uint3 tid : SV_GroupThreadID)
{
    RWTexture2D<float4> src = ResourceDescriptorHeap[PushU(1)];
    const uint size = PushU(3);
    float3 c[9];
    [unroll] for (uint k = 0; k < 9; ++k) c[k] = 0.0;
    float wSum = 0.0;
    for (uint i = tid.x; i < size * size; i += 256)
    {
        const uint2 px = uint2(i % size, i / size);
        const float2 oct = (float2(px) + 0.5) / float(size) * 2.0 - 1.0;
        const float3 d = OctDecode(oct);
        const float l1 = abs(d.x) + abs(d.y) + abs(d.z);
        const float w = l1 * l1 * l1;  // octahedral solid-angle Jacobian
        const float3 L = src[px].rgb * w;
        const float x = d.x, y = d.y, z = d.z;
        c[0] += L * 0.282095;
        c[1] += L * 0.488603 * y;
        c[2] += L * 0.488603 * z;
        c[3] += L * 0.488603 * x;
        c[4] += L * 1.092548 * x * y;
        c[5] += L * 1.092548 * y * z;
        c[6] += L * 0.315392 * (3.0 * z * z - 1.0);
        c[7] += L * 1.092548 * x * z;
        c[8] += L * 0.546274 * (x * x - y * y);
        wSum += w;
    }
    [unroll] for (uint k2 = 0; k2 < 9; ++k2) s_Sh[tid.x][k2] = c[k2];
    s_ShW[tid.x] = wSum;
    GroupMemoryBarrierWithGroupSync();
    for (uint s = 128; s > 0; s >>= 1)
    {
        if (tid.x < s)
        {
            [unroll] for (uint k3 = 0; k3 < 9; ++k3) s_Sh[tid.x][k3] += s_Sh[tid.x + s][k3];
            s_ShW[tid.x] += s_ShW[tid.x + s];
        }
        GroupMemoryBarrierWithGroupSync();
    }
    if (tid.x < 9)
    {
        const float norm = 4.0 * kAtmoPi / max(s_ShW[0], 1e-6);
        // cosine lobe band factors A_l / pi: 1, 2/3, 1/4 ; basis constants folded in
        const float bandK[9] = { 1.0, 2.0 / 3.0, 2.0 / 3.0, 2.0 / 3.0, 0.25, 0.25, 0.25, 0.25, 0.25 };
        const float basisK[9] = { 0.282095, 0.488603, 0.488603, 0.488603, 1.092548, 1.092548, 0.315392, 1.092548, 0.546274 };
        RWStructuredBuffer<float4> sh = ResourceDescriptorHeap[PushU(2)];
        sh[tid.x] = float4(s_Sh[0][tid.x] * norm * bandK[tid.x] * basisK[tid.x], 0.0);
    }
}

// =====================================================================================
// Volumetric fog (froxels). Slice depth: viewZ = range * t^2, t in [0, 1].
// =====================================================================================
float FogRange() { return max(g_View.fogAlbedo.w, 1.0); }

float3 FroxelWorldPos(float2 uv, float viewZ, out float3 dir)
{
    dir = CameraRayDir(uv);
    const float cosF = max(dot(dir, g_View.cameraForward.xyz), 0.05);
    return g_View.cameraPos.xyz + dir * ((viewZ + AirStart()) / cosF);  // T25.7: slices begin where the air does
}

float Hash13(float3 p)
{
    p = frac(p * 0.1031);
    p += dot(p, p.zyx + 31.32);
    return frac((p.x + p.y) * p.z);
}

float ValueNoise(float3 p)
{
    const float3 i = floor(p);
    float3 f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    const float n000 = Hash13(i), n100 = Hash13(i + float3(1, 0, 0)), n010 = Hash13(i + float3(0, 1, 0)), n110 = Hash13(i + float3(1, 1, 0));
    const float n001 = Hash13(i + float3(0, 0, 1)), n101 = Hash13(i + float3(1, 0, 1)), n011 = Hash13(i + float3(0, 1, 1)), n111 = Hash13(i + float3(1, 1, 1));
    return lerp(lerp(lerp(n000, n100, f.x), lerp(n010, n110, f.x), f.y), lerp(lerp(n001, n101, f.x), lerp(n011, n111, f.x), f.y), f.z);
}

// T7.9: one trilinear tap of the 64^3 tiling noise; q in noise-cell units (cell = 1/4 tile)
float FogNoiseTex(float3 q)
{
    Texture3D<float> tex = ResourceDescriptorHeap[g_View.fogNoiseSrv];
    return tex.SampleLevel(g_LinearWrap, q * 0.25, 0);
}

float HeightFogDensity(float3 p)
{
    const float h = p.y - g_View.fogParams.z;
    float d = g_View.fogParams.x * exp(-min(g_View.fogParams.y * h, 60.0) * (h > 0.0 ? 1.0 : 0.0));
    const float noiseAmount = g_View.fogGrid.w;
    if (noiseAmount > 0.0 && d > 1e-7)
    {
        const float t = g_View.cameraPos.w;
        const float3 q = p * 0.11 + g_View.fogNoiseOrigin[0].xyz + float3(t * 0.06, t * 0.01, t * 0.035);
        const float n = g_View.fogNoiseSrv != kInvalidIndex ? FogNoiseTex(q)
                                                             : ValueNoise(q) * 0.65 + ValueNoise(q * 2.7 + 17.0) * 0.35;
        d *= saturate(1.0 - noiseAmount + noiseAmount * 2.0 * n);
    }
    return d;
}

// T7.9 local fog volume k: edge weight (0 outside .. 1 inside past the falloff band) at p
float FogVolumeWeight(uint k, float3 p)
{
    const float4 p4 = float4(p, 1.0);
    const float3 l = float3(dot(p4, g_View.fogVolumes[k * 5 + 0]), dot(p4, g_View.fogVolumes[k * 5 + 1]), dot(p4, g_View.fogVolumes[k * 5 + 2]));
    const float r = g_View.fogVolumes[k * 5 + 4].w > 0.5 ? length(l) : max(abs(l.x), max(abs(l.y), abs(l.z)));
    return saturate((1.0 - r) / g_View.fogVolumes[k * 5 + 3].y);
}

// Extinction (a) and scattering colour (rgb = extinction-weighted albedo x extinction) at p:
// height fog + local volumes.
float4 FogMedium(float3 p)
{
    const float hd = HeightFogDensity(p);
    float4 m = float4(hd * g_View.fogAlbedo.rgb, hd);
    for (uint k = 0; k < g_View.fogVolumeCount; ++k)
    {
        const float w = FogVolumeWeight(k, p);
        if (w <= 0.0) continue;
        const float4 v = g_View.fogVolumes[k * 5 + 3];
        float d = v.x * w;
        if (v.z > 0.0 && v.w > 0.0)
        {
            const float t = g_View.cameraPos.w;
            const float3 q = p * v.z + g_View.fogNoiseOrigin[1 + k].xyz + float3(t * 0.15, t * 0.05, t * 0.1);
            const float n = g_View.fogNoiseSrv != kInvalidIndex ? FogNoiseTex(q) : ValueNoise(q);
            d *= saturate(1.0 - v.w + v.w * 2.0 * n);
        }
        m += float4(d * g_View.fogVolumes[k * 5 + 4].rgb, d);
    }
    return m;
}

// Scattering albedo for the sun term in FogInjectCS without re-sampling the noise: weights
// height fog and volumes by their noise-free density (approximate where noise varies a lot).
float3 FogAlbedoAt(float3 p)
{
    if (g_View.fogVolumeCount == 0u) return g_View.fogAlbedo.rgb;
    const float h = p.y - g_View.fogParams.z;
    const float hd = g_View.fogParams.x * exp(-min(g_View.fogParams.y * h, 60.0) * (h > 0.0 ? 1.0 : 0.0));
    float4 m = float4(hd * g_View.fogAlbedo.rgb, hd);
    for (uint k = 0; k < g_View.fogVolumeCount; ++k)
    {
        const float d = g_View.fogVolumes[k * 5 + 3].x * FogVolumeWeight(k, p);
        m += float4(d * g_View.fogVolumes[k * 5 + 4].rgb, d);
    }
    return m.a > 1e-9 ? m.rgb / m.a : g_View.fogAlbedo.rgb;
}

float3 FogAmbient(float3 p)
{
    // Average radiance of the sky (isotropic in-scattering), or DDGI inside the probe cascades.
    float3 amb = 0.5 * (SkyIrradiance(float3(0, 1, 0)) + SkyIrradiance(float3(0, -1, 0))) * g_View.skyZenith.w;
    float known;
    const float4 gi = SampleDdgiIsotropic(p, known);
    return gi.rgb + amb * ((1.0 - gi.a) * known);
}

// The jittered sample position of a froxel (interleaved gradient noise + a golden-ratio
// sequence over frames). Media and inject passes use the same jitter, so they agree.
struct FogFroxel
{
    float2 uv;
    float  viewZ;
    float3 p;
    float3 dir;
    float2 along;  // where the cell begins and ends on its ray, from p (m)
};

float2 FogCellEnds(FogFroxel f, uint slice, uint slices)
{
    const float2 ends = float2(slice, slice + 1.0) / float(slices);
    return (FogRange() * ends * ends - max(f.viewZ, 0.01)) / max(dot(f.dir, g_View.cameraForward.xyz), 0.05);
}

FogFroxel FogFroxelAt(uint3 id, uint3 dims, float frameJitter)
{
    FogFroxel f;
    f.uv = (float2(id.xy) + 0.5) / float2(dims.xy);
    const float ign = frac(52.9829189 * frac(dot(float2(id.xy) + float2(id.z * 5.0, 0.0), float2(0.06711056, 0.00583715))));
    const float t = (float(id.z) + frac(ign + frameJitter)) / float(dims.z);
    f.viewZ = FogRange() * t * t;
    f.p = FroxelWorldPos(f.uv, max(f.viewZ, 0.01), f.dir);
    f.along = FogCellEnds(f, id.z, dims.z);
    return f;
}

// One clustered light's in-scattering at a froxel (phase function included), without its shadow.
float3 FogLightUnshadowed(Light L, FogFroxel fx)
{
    const float3 toL = L.position - fx.p;
    const float d2 = max(dot(toL, toL), 1e-4);
    const float3 l = toL * rsqrt(d2);
    const float window = saturate(1.0 - pow(d2 / (L.range * L.range), 2.0));
    float atten = window * window / d2;
    float phase = HenyeyGreenstein(dot(l, fx.dir), g_View.fogParams.w);
    float3 beam = 1.0;
    if (L.type <= 2u && !IsStrike(L))
    {
        // T26.8: falloff and phase as they are on average between both ends of the cell, not at the one point of this frame: near a lamp they
        // are many times brighter at one end than at the other, which shows as a grid of dots. Seen from the ray's nearest point to the lamp,
        // dx / (h^2 + x^2) = d(angle) / h, and the phase depends on that angle alone (Kulla and Fajardo, "Importance Sampling Techniques for
        // Path Tracing in Participating Media", EGSR 2012, use the same change of variable for sampling). Three Gauss points.
        const float middle = dot(toL, fx.dir);
        const float h = sqrt(max(d2 - middle * middle, 0.0) + pow(fx.viewZ * g_View.pixelAngle * g_View.viewport.y * (0.5 / 90.0), 2.0) + 1e-4);
        const float a0 = atan((fx.along.x - middle) / h), a1 = atan((fx.along.y - middle) / h);
        const float c = 0.5 * (a0 + a1), r = 0.5 * (a1 - a0);
        atten = window * window * (a1 - a0) / (h * max(fx.along.y - fx.along.x, 1e-3));
        phase = (8.0 * HenyeyGreenstein(-sin(c), g_View.fogParams.w) + 5.0 * (HenyeyGreenstein(-sin(c - 0.7745967 * r), g_View.fogParams.w) +
                 HenyeyGreenstein(-sin(c + 0.7745967 * r), g_View.fogParams.w))) / 18.0;
        if (L.type == 2u || L.pad.x == 2.0)  // cone and picture: three places, one in each third, other ones in every frame
        {
            const float at = frac((atan(-middle / h) - a0) / max(a1 - a0, 1e-5) * 3.0);
            beam = 0.0;
            for (uint i = 0u; i < 3u; ++i)
            {
                const float3 q = fx.p + fx.dir * (middle + h * tan(a0 + (float(i) + at) / 3.0 * (a1 - a0)));
                beam += LightBeam(L, q, normalize(q - L.position), fx.viewZ * g_View.pixelAngle * g_View.viewport.y * (1.0 / 90.0)) / 3.0;
            }
        }
    }
    else if (L.type == 2u) beam = LightBeam(L, fx.p, -l);
    if (AreaLight(L)) atten *= AreaEmission(L, l) * d2 / (d2 + 1.0 / (2.0 * kPi * AreaShapeOf(L).radiance));  // solid angle, at most a hemisphere
    return L.color * beam * atten * phase;
}

// Clustered local lights in-scattered at a froxel. shadowed = false: the lights without a local VSM
// (FogMediaCS, every light when local shadows are off); true: only the VSM-shadowed ones (T9.1, FogInjectCS),
// unshadowed here: FogInjectCS multiplies them by the half-resolution visibility of FogLocalShadowCS.
float3 FogLocalLights(FogFroxel fx, bool shadowed)
{
    float3 light = 0.0;
    const bool localVsm = g_View.localShadowViewSrv != kInvalidIndex && (g_View.vsmFlags & 1) != 0;
    if (g_View.clusterGridSrv == kInvalidIndex || (shadowed && !localVsm)) return light;
    StructuredBuffer<Light> lights = ResourceDescriptorHeap[g_View.lightSrv];
    StructuredBuffer<uint2> grid   = ResourceDescriptorHeap[g_View.clusterGridSrv];
    StructuredBuffer<uint> list    = ResourceDescriptorHeap[g_View.clusterIndexSrv];
    const uint2 cell = grid[ClusterIndex(fx.uv * g_View.viewport, fx.viewZ + AirStart())];
    for (uint k = 0; k < cell.y; ++k)
    {
        const Light L = lights[list[cell.x + k]];
        if ((localVsm && L.shadowSlot != kVsmNoShadowSlot) != shadowed) continue;
        light += FogLightUnshadowed(L, fx);
    }
    return light;
}

// T9.1: shadow visibility of the VSM-shadowed local lights at a froxel, luminance-weighted over the lights of
// its cluster (1 = unshadowed, or no such light).
float FogLocalVisibility(FogFroxel fx)
{
    if (g_View.clusterGridSrv == kInvalidIndex || g_View.localShadowViewSrv == kInvalidIndex || (g_View.vsmFlags & 1) == 0) return 1.0;
    StructuredBuffer<Light> lights = ResourceDescriptorHeap[g_View.lightSrv];
    StructuredBuffer<uint2> grid   = ResourceDescriptorHeap[g_View.clusterGridSrv];
    StructuredBuffer<uint> list    = ResourceDescriptorHeap[g_View.clusterIndexSrv];
    const uint2 cell = grid[ClusterIndex(fx.uv * g_View.viewport, fx.viewZ + AirStart())];
    float lit = 0.0, total = 0.0;
    for (uint k = 0; k < cell.y; ++k)
    {
        const Light L = lights[list[cell.x + k]];
        if (L.shadowSlot == kVsmNoShadowSlot) continue;
        const float u = dot(FogLightUnshadowed(L, fx), float3(0.2126, 0.7152, 0.0722));
        if (u <= 0.0) continue;
        total += u;
        lit   += u * LocalShadow(L, fx.p, 0.0);
    }
    return total > 0.0 ? lit / total : 1.0;
}

// Everything about a froxel that does not need this frame's sun shadows: density, clustered
// local lights and ambient. Runs on async compute early in the frame (overlapping visibility
// and shadow rendering); FogInjectCS adds the shadowed sun once the shadow pages exist.
// T14.1: optional particle froxel accumulation buffer (80x45x32 x 32 B fixed point).
static const uint3 kPartFogDimsAtmo = uint3(80u, 45u, 32u);

float OrderedUintToFloatAtmo(uint u)
{
    return asfloat((u & 0x80000000u) != 0u ? (u & 0x7FFFFFFFu) : ~u);
}

// T14.1: soft analytical transmittance along `sunDir` through active smoke emitter GPU AABBs.
float SmokeShadowAt(float3 p, float3 sunDir, uint boundsSrv, uint count)
{
    if (boundsSrv == kInvalidIndex || count == 0u) return 1.0;
    ByteAddressBuffer bounds = ResourceDescriptorHeap[boundsSrv];
    float tr = 1.0;
    const uint n = min(count, 8u);
    [loop]
    for (uint i = 0u; i < n; ++i)
    {
        const uint base = i * 32u;
        if (bounds.Load(base + 28u) == 0u) continue;
        const float density = asfloat(bounds.Load(base + 24u));
        if (density <= 1e-4) continue;
        const float3 bMin = float3(OrderedUintToFloatAtmo(bounds.Load(base + 0u)),
                                   OrderedUintToFloatAtmo(bounds.Load(base + 4u)),
                                   OrderedUintToFloatAtmo(bounds.Load(base + 8u)));
        const float3 bMax = float3(OrderedUintToFloatAtmo(bounds.Load(base + 12u)),
                                   OrderedUintToFloatAtmo(bounds.Load(base + 16u)),
                                   OrderedUintToFloatAtmo(bounds.Load(base + 20u)));
        const float3 center  = 0.5 * (bMin + bMax);
        const float3 halfExt = max(0.5 * (bMax - bMin), 0.25);
        const float3 o = (p - center) / halfExt;
        const float3 d = sunDir / halfExt;
        const float a = dot(d, d);
        const float b = dot(o, d);
        const float c = dot(o, o) - 1.0;
        const float disc = b * b - a * c;
        if (disc <= 0.0 || a <= 1e-8) continue;
        const float s = sqrt(disc);
        const float t0 = max((-b - s) / a, 0.0);
        const float t1 = max((-b + s) / a, 0.0);
        const float chord = max(t1 - t0, 0.0);
        if (chord <= 1e-4) continue;
        const float r2 = saturate(c - (b * b) / a + 1.0);
        tr *= exp(-chord * (1.0 - r2) * density * 0.55);
    }
    return tr;
}

uint PartFogCellOffset(uint3 id, float frameJitter)
{
    // Sub-cell temporal spatial dither across the 80x45x32 particle froxel grid (its size stays, the fog grid is a quality setting: T15.3);
    // FogInjectCS's temporal blend reconstructs smooth trilinear filtering at 1/8th the bandwidth.
    const float ign = frac(52.9829189 * frac(dot(float2(id.xy) + float2(id.z * 7.0, 0.0), float2(0.06711056, 0.00583715))));
    const float3 jitter = (frac(ign + frameJitter + float3(0.0, 0.33, 0.67)) - 0.5) * 0.375;  // in cells of the particle grid
    const int3 pid = clamp(int3(floor((float3(id) + 0.5) * (float3(kPartFogDimsAtmo) / g_View.fogGrid.xyz) + jitter)), int3(0, 0, 0), int3(kPartFogDimsAtmo) - 1);
    return ((uint(pid.z) * kPartFogDimsAtmo.y + uint(pid.y)) * kPartFogDimsAtmo.x + uint(pid.x)) * 32u;
}

// T17.4: temporal amortization. Half the froxels are updated per frame, alternating whole
// slices each time the view is drawn (the caller passes which half: a view need not be drawn every frame), so the slices that are not updated this frame are still
// contiguous in z (the previous frame's) for a filtered history lookup.

// T17.4: history of a froxel, from the volume of the previous frame, which holds only the
// slices of parity `validParity`. Hardware filtering in xy, two taps between the nearest
// valid slices in z.
float4 FogHistorySliceAt(Texture3D<float4> history, float2 uv, float t, float depth, uint validParity)
{
    const float zq = saturate(t) * depth - 0.5;
    const float uu = (zq - float(validParity)) * 0.5;
    const float k0 = clamp(floor(uu), 0.0, depth * 0.5 - 2.0);
    const float f  = saturate(uu - k0);
    const float z0 = float(validParity) + 2.0 * k0;
    const float z1 = z0 + 2.0;
    const float4 a = history.SampleLevel(g_LinearClamp, float3(uv, (z0 + 0.5) / depth), 0);
    const float4 b = history.SampleLevel(g_LinearClamp, float3(uv, (z1 + 0.5) / depth), 0);
    return lerp(a, b, f);
}

// push: [1] media UAV (3D: rgb = in-scattering without the sun, a = extinction)  [2] slice jitter
//       [3] particleFog SRV (T14.1, kInvalidIndex = off)  [4] flags (bit0: T17.4 half-rate slices, bit1: which half)
[numthreads(4, 4, 4)]
void FogMediaCS(uint3 id : SV_DispatchThreadID)
{
    const uint3 dims = uint3(g_View.fogGrid.xyz);
    if ((PushU(4) & 1u) != 0u) id.z = 2u * id.z + ((PushU(4) >> 1) & 1u);  // T17.4: packed half-rate dispatch (one froxel per thread)
    if (any(id >= dims)) return;
    const FogFroxel fx = FogFroxelAt(id, dims, PushF(2));
    const float3 p = fx.p;

    float4 medium = FogMedium(p);
    float3 pEmit = 0.0;
    if (PushU(3) != kInvalidIndex)
    {
        ByteAddressBuffer pBuf = ResourceDescriptorHeap[PushU(3)];
        const uint off = PartFogCellOffset(id, PushF(2));
        const uint4 a = pBuf.Load4(off);
        const uint4 b = pBuf.Load4(off + 16u);
        medium.rgb += float3(a.xyz) / 4096.0;
        medium.a   += float(a.w) / 4096.0;
        pEmit       = float3(b.xyz) / 1024.0;
    }
    const float density = medium.a;
    float3 light = 0.0;
    if (density > 1e-7) light = FogLocalLights(fx, false) + FogAmbient(p);
    RWTexture3D<float4> outVol = ResourceDescriptorHeap[PushU(1)];
    outVol[id] = float4(medium.rgb * light + pEmit, density);
}

// T9.1: visibility of the VSM-shadowed local lights on a half-resolution froxel grid (1/8 of the page-table +
// pool lookups). FogInjectCS multiplies its full-resolution unshadowed sum of those lights by it (trilinear),
// so the 1/d^2 falloff near each light stays sharp and only the shadow is low resolution (fog is low frequency
// and the volume is blended over ~10 frames). All cells share one slice jitter (no per-column noise) so that
// FogInjectCS can address them. push: [1] visibility UAV (3D R16F, (fogGrid + 1) / 2)  [2] slice jitter
[numthreads(4, 4, 4)]
void FogLocalShadowCS(uint3 id : SV_DispatchThreadID)
{
    const uint3 dims = (uint3(g_View.fogGrid.xyz) + 1u) / 2u;
    if (any(id >= dims)) return;
    FogFroxel fx;
    fx.uv = (float2(id.xy) + 0.5) / float2(dims.xy);
    const float t = (float(id.z) + frac(PushF(2))) / float(dims.z);
    fx.viewZ = FogRange() * t * t;
    fx.p = FroxelWorldPos(fx.uv, max(fx.viewZ, 0.01), fx.dir);
    fx.along = FogCellEnds(fx, id.z, dims.z);
    RWTexture3D<float> outVis = ResourceDescriptorHeap[PushU(1)];
    outVis[id] = FogLocalVisibility(fx);
}

// Adds the VSM/CSM-shadowed sun to the media volume, then blends with last frame's volume.
// push: [1] injected UAV (3D)  [2] history SRV (3D, or invalid)  [3] flags (bit0 history valid, bit1 T17.4 half-rate slices, bit2 which half)
//       [4] slice jitter  [5] media SRV (3D, from FogMediaCS)
//       [6] local-light visibility SRV (3D R16F, half dims, FogLocalShadowCS; invalid = slotted lights unshadowed)
//       [7] particleFog SRV (T14.1, kInvalidIndex = off)
//       [8] smokeBounds SRV (T14.1, kInvalidIndex = off)  [9] smokeBoundsCount
[numthreads(4, 4, 4)]
void FogInjectCS(uint3 id : SV_DispatchThreadID)
{
    const uint3 dims = uint3(g_View.fogGrid.xyz);
    const uint flags = PushU(3);
    const bool amortize = (flags & 2u) != 0u;
    const uint parity = (flags >> 2) & 1u;
    if (amortize) id.z = 2u * id.z + parity;  // T17.4: packed half-rate dispatch (one froxel per thread)
    if (any(id >= dims)) return;
    Texture3D<float4> media = ResourceDescriptorHeap[PushU(5)];
    float4 result = media[id];
    const float2 uv = (float2(id.xy) + 0.5) / float2(dims.xy);

    // T14.1: unpack particle smoke scattering/extinction/phase when particle fog coupling is active.
    float3 pScat = 0.0;
    float  pExt  = 0.0;
    float  pPhaseG = g_View.fogParams.w;
    bool   hasPartCell = false;
    if (PushU(7) != kInvalidIndex)
    {
        ByteAddressBuffer pBuf = ResourceDescriptorHeap[PushU(7)];
        const uint off = PartFogCellOffset(id, PushF(4));
        const uint4 a = pBuf.Load4(off);
        const uint4 b = pBuf.Load4(off + 16u);
        pScat = float3(a.xyz) / 4096.0;
        pExt  = float(a.w) / 4096.0;
        if (pExt > 1e-5)
            pPhaseG = clamp((float(b.w) / (4096.0 * pExt)) * 2.0 - 1.0, -0.85, 0.90);
        hasPartCell = (pExt > 1e-4) || any(b.xyz > 0u);
    }

    if (result.a > 1e-7)
    {
        const FogFroxel fx = FogFroxelAt(id, dims, PushF(4));  // T17.4: one setup for the local and sun blocks
        if (g_View.localShadowViewSrv != kInvalidIndex)  // T9.1: VSM-shadowed local lights (FogMediaCS left them out)
        {
            float3 local = FogLocalLights(fx, true);
            if (PushU(6) != kInvalidIndex && any(local > 0.0))
            {
                // FogLocalShadowCS cells sit at slice (k + jitter) / halfZ: shift this froxel's slice coordinate by
                // the half-res texel offset of that jitter to address them.
                Texture3D<float> vis = ResourceDescriptorHeap[PushU(6)];
                const float halfZ = float((dims.z + 1u) / 2u);
                const float w = sqrt(saturate(fx.viewZ / FogRange())) + (0.5 - frac(PushF(4))) / halfZ;
                local *= vis.SampleLevel(g_LinearClamp, float3(fx.uv, w), 0);
            }
            const float3 baseScat = max(result.a - pExt, 0.0) * FogAlbedoAt(fx.p);
            result.rgb += (baseScat + pScat) * local;
        }
        if (g_View.sunDirection.w > 0.0)
        {
            float sunVis = SunShadowPoint(fx.p) * CloudShadow(fx.p);
            if (PushU(8) != kInvalidIndex && PushU(9) > 0u)
                sunVis *= SmokeShadowAt(fx.p, g_View.sunDirection.xyz, PushU(8), PushU(9));
            const float cosTheta = dot(fx.dir, g_View.sunDirection.xyz);
            const float3 baseScat = max(result.a - pExt, 0.0) * FogAlbedoAt(fx.p);
            const float3 sunScat = baseScat * HenyeyGreenstein(cosTheta, g_View.fogParams.w) +
                                   pScat * HenyeyGreenstein(cosTheta, pPhaseG);
            result.rgb += sunScat * g_View.sunColor.rgb * sunVis;
        }
    }
    if (CloudFroxelHandoff())
    {
        // T7.6: camera inside the cloud layer: the cloud medium up to the fog range lives in the
        // froxels (fogs nearby geometry per pixel), lit like a MarchClouds sample (albedo 1)
        const FogFroxel fx = FogFroxelAt(id, dims, PushF(4));
        const float hf = CloudHeightFraction(CloudAltitude(fx.p));
        const float d = CloudDensity(fx.p, true);
        if (d > 0.0)
        {
            const float sigma = d * g_View.cloudLayer.w;
            result.rgb += sigma * CloudSampleRadiance(CloudSetupLighting(fx.dir), fx.p, hf, d, 3u);
            result.a += sigma;
        }
    }

    if ((flags & 1u) != 0u && PushU(2) != kInvalidIndex)
    {
        // Reproject this froxel's centre into last frame's volume.
        const float tc = (float(id.z) + 0.5) / float(dims.z);
        float3 dc;
        const float3 pc = FroxelWorldPos(uv, max(FogRange() * tc * tc, 0.01), dc);
        const float4 clip = mul(float4(pc, 1.0), g_View.prevViewProj);
        if (clip.w > 0.01)
        {
            const float2 puv = clip.xy / clip.w * float2(0.5, -0.5) + 0.5;
            const float pt = sqrt(saturate((clip.w - AirStart()) / FogRange()));
            if (all(puv > 0.0) && all(puv < 1.0) && clip.w < AirStart() + FogRange())
            {
                Texture3D<float4> history = ResourceDescriptorHeap[PushU(2)];
                float4 h;
                float  w;
                if (amortize)
                {
                    // T17.4: last frame's volume holds only its slice parity; where this froxel changed
                    // much against the history (a moving light, rising smoke) blend the new value in faster.
                    h = FogHistorySliceAt(history, puv, pt, float(dims.z), parity ^ 1u);
                    const float3 drgb = abs(result.rgb - h.rgb) / max(result.rgb + h.rgb, 1e-4);
                    const float  da   = abs(result.a - h.a) / max(result.a + h.a, 1e-4);
                    const float  delta = max(max(drgb.x, max(drgb.y, drgb.z)), da);
                    w = lerp(0.35, 0.85, saturate(1.0 - delta * 2.0));
                    if (hasPartCell) w = min(w, 0.6);
                }
                else
                {
                    h = history.SampleLevel(g_LinearClamp, float3(puv, pt), 0);
                    w = hasPartCell ? 0.65 : 0.9;
                }
                result = lerp(result, h, w);
            }
        }
    }
    RWTexture3D<float4> outVol = ResourceDescriptorHeap[PushU(1)];
    outVol[id] = result;
}

// push: [1] injected SRV (3D)  [2] integrated UAV (3D)  [3] previous frame's injected SRV
//       [4] bit0 = T17.4 half-rate slices: read [3] on the slices this frame did not update (else [3] unused), bit1 = the updated half
[numthreads(8, 8, 1)]
void FogIntegrateCS(uint3 id : SV_DispatchThreadID)
{
    const uint3 dims = uint3(g_View.fogGrid.xyz);
    if (any(id.xy >= dims.xy)) return;
    Texture3D<float4> src  = ResourceDescriptorHeap[PushU(1)];
    Texture3D<float4> prev = ResourceDescriptorHeap[PushU(3)];
    RWTexture3D<float4> dst = ResourceDescriptorHeap[PushU(2)];
    const bool two = (PushU(4) & 1u) != 0u;
    const uint parity = (PushU(4) >> 1) & 1u;
    const float2 uv = (float2(id.xy) + 0.5) / float2(dims.xy);
    const float3 dir = CameraRayDir(uv);
    const float invCos = 1.0 / max(dot(dir, g_View.cameraForward.xyz), 0.05);
    float3 L = 0.0;
    float T = 1.0;
    float zPrev = 0.0;
    for (uint s = 0; s < dims.z; ++s)
    {
        const float a = float(s + 1) / float(dims.z);
        const float z = FogRange() * a * a;
        const float len = (z - zPrev) * invCos;
        float4 v;
        if (two && (s & 1u) != parity)
        {
            // Last frame's slice, looked up where this place was in last frame's view.
            const float tc = (float(s) + 0.5) / float(dims.z);
            float3 dc;
            const float4 clip = mul(float4(FroxelWorldPos(uv, max(FogRange() * tc * tc, 0.01), dc), 1.0), g_View.prevViewProj);
            const float2 puv = clip.xy / max(clip.w, 0.01) * float2(0.5, -0.5) + 0.5;
            if (clip.w > 0.01 && clip.w < AirStart() + FogRange() && all(puv > 0.0) && all(puv < 1.0))
                v = FogHistorySliceAt(prev, puv, sqrt(saturate((clip.w - AirStart()) / FogRange())), float(dims.z), parity ^ 1u);
            else  // was not in view: between this frame's neighbours
                v = 0.5 * (src[uint3(id.xy, s > 0u ? s - 1u : 1u)] + src[uint3(id.xy, min(s + 1u, dims.z - 2u + parity))]);
        }
        else v = src[uint3(id.xy, s)];
        const float od = v.a * len;
        const float segT = exp(-od);
        const float factor = od > 1e-3 ? (1.0 - segT) / max(v.a, 1e-7) : len * (1.0 - 0.5 * od);
        L += T * v.rgb * factor;
        T *= segT;
        dst[uint3(id.xy, s)] = float4(L, T);
        zPrev = z;
    }
}

// Analytic exponential height fog between distances t0 and t1 along a ray (unshadowed).
void AnalyticFog(float3 ro, float3 rd, float t0, float t1, out float3 inscatter, out float transmittance)
{
    const float k = max(g_View.fogParams.y, 1e-5);
    const float h0 = ro.y - g_View.fogParams.z;
    const float dy = rd.y;
    float od;
    if (abs(dy * k) < 1e-4) od = g_View.fogParams.x * exp(-k * max(h0, 0.0)) * (t1 - t0);
    else od = g_View.fogParams.x * exp(-k * h0) * (exp(-k * dy * t0) - exp(-k * dy * t1)) / (k * dy);
    od = clamp(od, 0.0, 60.0);
    transmittance = exp(-od);
    const float3 sky = 0.5 * (SkyIrradiance(float3(0, 1, 0)) + SkyIrradiance(float3(0, -1, 0))) * g_View.skyZenith.w;
    float3 light = sky;
    if (g_View.sunDirection.w > 0.0) light += g_View.sunColor.rgb * HenyeyGreenstein(dot(rd, g_View.sunDirection.xyz), g_View.fogParams.w);
    inscatter = (1.0 - transmittance) * g_View.fogAlbedo.rgb * light;
}

// push: [1] scene colour UAV  [2] depth SRV  [3] integrated fog SRV (3D or invalid)
// Aerial perspective (rgb in-scattering, a transmittance) between the camera and distM metres.
float4 SampleAerialAt(float2 uv, float distM)
{
    Texture3D<float4> ap = ResourceDescriptorHeap[g_View.aerialSrv];
    const float w = sqrt(saturate((distM - AirStart()) * 0.001 / g_View.atmoParams.w));
    const float slice = w * float(kAerialSlices) - 1.0;
    float4 a = ap.SampleLevel(g_LinearClamp, float3(uv, (max(slice, 0.0) + 0.5) / float(kAerialSlices)), 0);
    if (slice < 0.0)
    {
        const float f = saturate(w * float(kAerialSlices));
        a = float4(a.rgb * f, lerp(1.0, a.a, f));
    }
    return a;
}

// push: [1] colour UAV  [2] depth SRV  [3] integrated fog SRV  [4] cloud colour SRV (half res)  [5] cloud depth SRV
[numthreads(8, 8, 1)]
void AtmosphereApplyCS(uint3 id : SV_DispatchThreadID)
{
    if (any(float2(id.xy) >= g_View.viewport)) return;
    if (PushU(6) != kInvalidIndex)  // T12.4: this pixel looks through water (Underwater.hlsl), not through air
    {
        Texture2D<float> wet = ResourceDescriptorHeap[PushU(6)];
        if (wet[id.xy] > 0.0) return;
    }
    RWTexture2D<float4> color = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float> depthTex = ResourceDescriptorHeap[PushU(2)];
    const float2 uv = (float2(id.xy) + 0.5) * g_View.invViewport;
    const float depth = depthTex.Load(int3(id.xy, 0));
    const float3 dir = CameraRayDir(uv);
    const bool sky = depth <= 0.0;

    float3 c;
    float dist, viewZ;
    if (sky)
    {
        c = SkyBackground(dir, frac(52.9829189 * frac(dot(float2(id.xy) + 5.588238 * float(g_View.frameIndex & 63u), float2(0.06711056, 0.00583715)))));
        if (g_View.cirrusSrv != kInvalidIndex)
        {
            const float4 ci = CirrusLayer(dir, SkyIrradiance(float3(0.0, 1.0, 0.0)));
            c = c * (1.0 - ci.a) + ci.rgb;
        }
        c = GreyLight(c);
        dist = 1e9;
        viewZ = 1e9;
    }
    else
    {
        c = color[id.xy].rgb;
        const float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
        const float4 wp = mul(float4(ndc, depth, 1.0), g_View.invViewProj);
        const float3 p = wp.xyz / wp.w;
        dist = length(p - g_View.cameraPos.xyz);
        viewZ = dot(p - g_View.cameraPos.xyz, g_View.cameraForward.xyz);

        // T14.1: soft ground shadow cast by active smoke columns (only on sunlit pixels).
        if (PushU(7) != kInvalidIndex && PushU(8) > 0u && g_View.sunDirection.w > 0.0 && g_View.sunDirection.y > 0.02)
        {
            const float smokeT = SmokeShadowAt(p, g_View.sunDirection.xyz, PushU(7), PushU(8));
            if (smokeT < 0.999)
            {
                const float sunMask = smoothstep(0.02, 0.14, g_View.sunDirection.y) * SunShadowPoint(p, 2.0 + 0.75 / max(g_View.sunDirection.y, 0.08)) * CloudShadow(p);
                c *= lerp(1.0, lerp(0.35, 1.0, smokeT), sunMask);
            }
        }

        // Aerial perspective (km scale)
        if ((g_View.atmoFlags & kAtmoAerial) != 0u && g_View.aerialSrv != kInvalidIndex)
        {
            const float4 a = SampleAerialAt(uv, dist);
            c = c * a.a + GreyLight(a.rgb);
        }
    }

    // Clouds (half resolution, bilinear) in front of the sky or of distant geometry. The cloud
    // radiance is attenuated by the air in front of it, which also scatters into the part of
    // the view the cloud blocks.
    if (PushU(4) != kInvalidIndex)
    {
        Texture2D<float4> cloudTex = ResourceDescriptorHeap[PushU(4)];
        Texture2D<float> cloudDepth = ResourceDescriptorHeap[PushU(5)];
        float4 cloud = cloudTex.SampleLevel(g_LinearClamp, uv, 0);
        float cDist = cloudDepth.SampleLevel(g_LinearClamp, uv, 0);
        bool inFront = sky || dist > cDist;
        if ((g_View.atmoFlags & kAtmoCloudBilateral) != 0u)
        {
            // T7.2 joint bilateral upsample: each half-res tap was marched up to the farthest
            // scene depth of its 2x2 full-res block. Weight the 4 bilinear taps by how well that
            // depth matches this pixel's (relative linear depth, read straight off reversed Z),
            // then by transmittance similarity to the best-matching tap; a tap whose cloud lies
            // behind this pixel's surface counts as clear sky.
            uint hw, hh;
            cloudTex.GetDimensions(hw, hh);
            const int2 hMax = int2(hw, hh) - 1;
            const float2 hp = (float2(id.xy) + 0.5) * float2(hw, hh) * g_View.invViewport - 0.5;
            const int2 b0 = int2(floor(hp));
            const float2 f = hp - float2(b0);
            const float bil[4] = { (1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y };
            float4 tc[4];
            float td[4], w[4];
            float best = -1.0, bestA = 1.0;
            [unroll] for (int i = 0; i < 4; ++i)
            {
                const int2 t = clamp(b0 + int2(i & 1, i >> 1), int2(0, 0), hMax);
                tc[i] = cloudTex.Load(int3(t, 0));
                td[i] = cloudDepth.Load(int3(t, 0));
                const float4 g = depthTex.GatherRed(g_LinearClamp, (float2(t) * 2.0 + 1.0) * g_View.invViewport);
                const float tz = min(min(g.x, g.y), min(g.z, g.w));
                const float rel = abs(tz - depth) / max(max(tz, depth), 1e-7);
                w[i] = bil[i] * max(exp2(-16.0 * rel), 1e-4);
                if (w[i] > best) { best = w[i]; bestA = tc[i].a; }
            }
            float4 acc = 0.0;
            float wSum = 0.0, dAcc = 0.0, dW = 0.0;
            [unroll] for (int j = 0; j < 4; ++j)
            {
                const float wj = w[j] * exp2(-3.0 * abs(tc[j].a - bestA));
                const bool front = sky || dist > td[j];
                const float4 s = front ? tc[j] : float4(0.0, 0.0, 0.0, 1.0);
                acc += s * wj;
                wSum += wj;
                const float dw = wj * (1.0 - s.a) + 1e-6;
                dAcc += td[j] * dw;
                dW += dw;
            }
            cloud = acc / wSum;
            cDist = dAcc / dW;
            inFront = true;
        }
        if (cloud.a < 0.999 && inFront)
        {
            const float4 a = ((g_View.atmoFlags & kAtmoAerial) != 0u && g_View.aerialSrv != kInvalidIndex) ? SampleAerialAt(uv, cDist) : float4(0.0, 0.0, 0.0, 1.0);
            c = c * cloud.a + GreyLight(cloud.rgb * a.a + a.rgb * (1.0 - cloud.a));
            if (any(g_View.flashColor.rgb > 0.0))  // T26.1: a strike lights them from within
            {
                const float3 to = g_View.flash.xyz - g_View.cameraPos.xyz;
                const float along = max(dot(to, dir), 0.0);
                const float r2 = (dot(to, to) - along * along) * g_View.flash.w;
                c += g_View.flashColor.rgb * (exp(-r2) + 0.16 * exp(-r2 * 0.09)) * (1.0 - cloud.a) * a.a;
            }
        }
    }

    if ((g_View.atmoFlags & kAtmoFogVolume) != 0u && PushU(3) != kInvalidIndex)
    {
        const float range = FogRange();
        const float cosF = max(dot(dir, g_View.cameraForward.xyz), 0.05);
        // Beyond the froxel range: analytic height fog (no shadows) up to the surface.
        if (g_View.fogParams.x > 0.0 && viewZ > AirStart() + range && (g_View.meshletFlags & 2u) == 0u)
        {
            float3 s;
            float tr;
            AnalyticFog(g_View.cameraPos.xyz, dir, (AirStart() + range) / cosF, sky ? 2.0e4 : dist, s, tr);
            c = c * tr + s;
        }
        Texture3D<float4> fog = ResourceDescriptorHeap[PushU(3)];
        const float tz = sqrt(saturate((viewZ - AirStart()) / range));
        const float dimsZ = g_View.fogGrid.z;
        const float slice = tz * dimsZ - 1.0;
        float4 f = fog.SampleLevel(g_LinearClamp, float3(uv, (max(slice, 0.0) + 0.5) / dimsZ), 0);
        if (slice < 0.0)
        {
            const float k = saturate(tz * dimsZ);
            f = float4(f.rgb * k, lerp(1.0, f.a, k));
        }
        c = c * f.a + f.rgb;
    }
    color[id.xy] = float4(c, 1.0);
}
