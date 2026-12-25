#ifndef ACHERON_ATMOSPHERE_HLSLI
#define ACHERON_ATMOSPHERE_HLSLI
// =====================================================================================
// Physically based sky & aerial perspective (after S. Hillaire, "A Scalable and Production
// Ready Sky and Atmosphere Rendering Technique", EGSR 2020).
// Units: kilometres. The planet centre is below the camera; world +Y is "up". Rayleigh,
// Mie and ozone densities, the transmittance LUT (Bruneton parametrisation) and the
// multiple-scattering LUT (isotropic second order + geometric series) follow the paper.
// =====================================================================================
#include "WorldShared.hlsli"

static const float kAtmoPi = 3.14159265;
static const uint2 kTransmittanceLutSize = uint2(256, 64);
static const uint2 kMultiScatterLutSize  = uint2(32, 32);
static const uint2 kSkyViewLutSize       = uint2(192, 108);
static const uint  kAerialSlices         = 32;

float AtmoBottom() { return g_View.atmoParams.x; }
float AtmoTop()    { return g_View.atmoParams.y; }
float AtmoCameraRadius() { return g_View.atmoParams.x + g_View.atmoParams.z; }

// Nearest non-negative intersection of a ray with a sphere centred at the origin (-1: none).
float RaySphere(float3 ro, float3 rd, float radius)
{
    const float b = dot(ro, rd);
    const float c = dot(ro, ro) - radius * radius;
    const float disc = b * b - c;
    if (disc < 0.0) return -1.0;
    const float s = sqrt(disc);
    const float t0 = -b - s;
    const float t1 = -b + s;
    if (t0 >= 0.0) return t0;
    if (t1 >= 0.0) return t1;
    return -1.0;
}

struct AtmoMedium
{
    float3 scatRay;
    float  scatMie;
    float3 extinction;
};

AtmoMedium SampleAtmoMedium(float altitudeKm)
{
    const float h = max(altitudeKm, 0.0);
    const float rayD = exp(-h / g_View.atmoRayleigh.w);
    const float mieD = exp(-h / g_View.atmoMie.z);
    const float ozD  = max(0.0, 1.0 - abs(h - g_View.atmoOzone.w) / max(g_View.atmoGround.w, 1e-3));
    AtmoMedium m;
    m.scatRay    = g_View.atmoRayleigh.rgb * rayD;
    m.scatMie    = g_View.atmoMie.x * mieD;
    m.extinction = m.scatRay + (g_View.atmoMie.x + g_View.atmoMie.y) * mieD + g_View.atmoOzone.rgb * ozD;
    return m;
}

float RayleighPhase(float c)
{
    return 3.0 / (16.0 * kAtmoPi) * (1.0 + c * c);
}

// Cornette-Shanks (Mie aerosols)
float MiePhase(float c, float g)
{
    const float g2 = g * g;
    const float k = 3.0 / (8.0 * kAtmoPi) * (1.0 - g2) / (2.0 + g2);
    return k * (1.0 + c * c) / pow(max(1.0 + g2 - 2.0 * g * c, 1e-4), 1.5);
}

float HenyeyGreenstein(float c, float g)
{
    const float g2 = g * g;
    return (1.0 - g2) / (4.0 * kAtmoPi * pow(max(1.0 + g2 - 2.0 * g * c, 1e-4), 1.5));
}

// ---- transmittance LUT parametrisation (r, mu) <-> uv ---------------------------------
float2 TransmittanceUv(float r, float mu)
{
    const float rb = AtmoBottom(), rt = AtmoTop();
    const float H   = sqrt(max(rt * rt - rb * rb, 0.0));
    const float rho = sqrt(max(r * r - rb * rb, 0.0));
    const float disc = r * r * (mu * mu - 1.0) + rt * rt;
    const float d = max(0.0, -r * mu + sqrt(max(disc, 0.0)));
    const float dMin = rt - r, dMax = rho + H;
    return float2((d - dMin) / max(dMax - dMin, 1e-6), rho / max(H, 1e-6));
}

void TransmittanceRMu(float2 uv, out float r, out float mu)
{
    const float rb = AtmoBottom(), rt = AtmoTop();
    const float H   = sqrt(max(rt * rt - rb * rb, 0.0));
    const float rho = H * uv.y;
    r = sqrt(rho * rho + rb * rb);
    const float dMin = rt - r, dMax = rho + H;
    const float d = dMin + uv.x * (dMax - dMin);
    mu = d <= 0.0 ? 1.0 : (H * H - rho * rho - d * d) / (2.0 * r * d);
    mu = clamp(mu, -1.0, 1.0);
}

float3 SampleTransmittance(float r, float mu)
{
    Texture2D<float4> lut = ResourceDescriptorHeap[g_View.transmittanceSrv];
    return lut.SampleLevel(g_LinearClamp, TransmittanceUv(r, mu), 0).rgb;
}

// Sunlight at a height: the table knows no direction below the horizon (it gives the last, deep red value there), so the shadow of the
// planet is put in here, as soft as the sun is wide (T20.2).
float3 SampleSunTransmittance(float r, float mu)
{
    const float rb = AtmoBottom();
    const float horizon = -sqrt(saturate(1.0 - rb * rb / (r * r)));
    return SampleTransmittance(r, mu) * smoothstep(horizon - 0.006, horizon + 0.006, mu);
}

float3 SampleMultiScatter(float r, float mu)
{
    Texture2D<float4> lut = ResourceDescriptorHeap[g_View.multiScatterSrv];
    const float2 uv = float2(saturate(mu * 0.5 + 0.5), saturate((r - AtmoBottom()) / (AtmoTop() - AtmoBottom())));
    return lut.SampleLevel(g_LinearClamp, uv, 0).rgb;
}

// Single scattering (sun, shadowed by the planet through the transmittance LUT) plus the
// multiple-scattering LUT along a ray. `ro` is relative to the planet centre.
// groundLit: when the ray hits the planet, add the sunlit ground (Lambert, ground albedo).
float3 IntegrateAtmosphere(float3 ro, float3 rd, float tLimit, uint steps, float3 sunDir, float3 illum,
                           bool groundLit, out float3 transmittance)
{
    transmittance = 1.0;
    const float rb = AtmoBottom(), rt = AtmoTop();
    const float tTop = RaySphere(ro, rd, rt);
    const float tGround = RaySphere(ro, rd, rb);
    if (tTop < 0.0) return 0.0;
    float tMax = tTop;
    const bool hitsGround = tGround >= 0.0;
    if (hitsGround) tMax = min(tMax, tGround);
    tMax = min(tMax, tLimit);

    const float cosTheta = dot(rd, sunDir);
    const float phR = RayleighPhase(cosTheta);
    const float phM = MiePhase(cosTheta, g_View.atmoMie.w);
    float3 L = 0.0, T = 1.0;
    for (uint i = 0; i < steps; ++i)
    {
        // quadratic step distribution: dense near the camera, sampled at segment centres
        const float a0 = float(i) / float(steps), a1 = float(i + 1) / float(steps);
        const float t0 = tMax * a0 * a0, t1 = tMax * a1 * a1;
        const float dt = t1 - t0;
        const float3 p = ro + rd * (0.5 * (t0 + t1));
        const float h = length(p);
        const float muS = dot(p / h, sunDir);
        const AtmoMedium m = SampleAtmoMedium(h - rb);
        const float3 sunT = SampleSunTransmittance(h, muS);
        const float3 ms = SampleMultiScatter(h, muS);
        const float3 S = illum * ((m.scatRay * phR + m.scatMie * phM) * sunT + (m.scatRay + m.scatMie) * ms);
        const float3 sampleT = exp(-m.extinction * dt);
        L += T * (S - S * sampleT) / max(m.extinction, 1e-6);
        T *= sampleT;
    }
    if (groundLit && hitsGround && tGround <= tLimit)
    {
        const float3 p = ro + rd * tGround;
        const float3 up = normalize(p);
        const float muS = dot(up, sunDir);
        L += T * illum * SampleTransmittance(rb, muS) * saturate(muS) * g_View.atmoGround.rgb / kAtmoPi;
    }
    transmittance = T;
    return L;
}

// ---- sky-view LUT parametrisation (latitude concentrated at the horizon) ---------------
// uv.x: azimuth relative to the sun (sqrt mapping), uv.y < 0.5: sky, >= 0.5: below horizon.
void SkyViewUvToDir(float2 uv, float viewHeight, out float cosViewZenith, out float cosLightView)
{
    const float rb = AtmoBottom();
    const float vHorizon = sqrt(max(viewHeight * viewHeight - rb * rb, 0.0));
    const float cosBeta = vHorizon / viewHeight;
    const float beta = acos(clamp(cosBeta, -1.0, 1.0));
    const float zenithHorizonAngle = kAtmoPi - beta;
    float viewZenithAngle;
    if (uv.y < 0.5)
    {
        float c = 2.0 * uv.y;
        c = 1.0 - c;
        c *= c;
        c = 1.0 - c;
        viewZenithAngle = zenithHorizonAngle * c;
    }
    else
    {
        float c = uv.y * 2.0 - 1.0;
        c *= c;
        viewZenithAngle = zenithHorizonAngle + beta * c;
    }
    cosViewZenith = cos(viewZenithAngle);
    const float x = uv.x * uv.x;
    cosLightView = -(x * 2.0 - 1.0);
}

float2 SkyViewDirToUv(float viewHeight, float cosViewZenith, float cosLightView, bool intersectsGround)
{
    const float rb = AtmoBottom();
    const float vHorizon = sqrt(max(viewHeight * viewHeight - rb * rb, 0.0));
    const float cosBeta = vHorizon / viewHeight;
    const float beta = acos(clamp(cosBeta, -1.0, 1.0));
    const float zenithHorizonAngle = kAtmoPi - beta;
    const float viewZenithAngle = acos(clamp(cosViewZenith, -1.0, 1.0));
    float2 uv;
    if (!intersectsGround)
    {
        float c = viewZenithAngle / zenithHorizonAngle;
        c = 1.0 - c;
        c = sqrt(saturate(c));
        c = 1.0 - c;
        uv.y = c * 0.5;
    }
    else
    {
        float c = (viewZenithAngle - zenithHorizonAngle) / max(beta, 1e-5);
        c = sqrt(saturate(c));
        uv.y = c * 0.5 + 0.5;
    }
    uv.x = sqrt(saturate(-cosLightView * 0.5 + 0.5));
    return uv;
}

// Aerial perspective slice i covers distances up to ((i + 1) / N)^2 * range (km).
float AerialSliceDistance(float slice)
{
    const float a = slice / float(kAerialSlices);
    return a * a * g_View.atmoParams.w;
}

// Sky background for a view direction: sky-view LUT + sun disk (limb darkened).
// T20.2: light of the night sky itself (airglow, stars too faint to see): a little brighter towards the horizon.
float3 NightGlow(float3 dir) { return dir.y >= 0.0 ? g_View.nightSky.rgb * (1.0 + 1.2 * pow(1.0 - saturate(dir.y), 4.0)) : g_View.nightSky.rgb * g_View.atmoGround.rgb; }

// T26.1: northern lights. Thin curtains stand between 100 and 260 km above the ground, bright at their lower edge, with fine rays. A
// curtain is where a slowly moving field is 0. The view ray crosses it between two of a few steps; how much of it lies in between is
// known exactly for a straight field, so that the curtains are thin and smooth without small steps.
float AuroraHash(int2 c)
{
    uint h = uint(c.x) * 0x8da6b343u ^ uint(c.y) * 0xd8163841u;
    h = (h ^ (h >> 13)) * 0x5bd1e995u;
    return float((h ^ (h >> 15)) & 0xffffu) / 65535.0;
}
float AuroraNoise(float2 p)
{
    const float2 cell = floor(p), f = p - cell, u = f * f * (3.0 - 2.0 * f);
    const int2 i = int2(cell);
    return lerp(lerp(AuroraHash(i), AuroraHash(i + int2(1, 0)), u.x), lerp(AuroraHash(i + int2(0, 1)), AuroraHash(i + 1), u.x), u.y);
}
// xy across and along the curtains, z the field
float3 AuroraField(float2 p, float t)
{
    p += 0.32 * float2(sin(p.y * 1.7 + t * 0.021), sin(p.x * 1.1 - t * 0.017));
    float2 q = float2(dot(p, float2(-0.6, 0.8)), dot(p, float2(0.8, 0.6)));
    q.x += 0.045 * sin(q.y * 8.0 + 5.0 * AuroraNoise(q * 1.9 + t * 0.02));  // folds
    return float3(q, AuroraNoise(float2(q.x * 2.3 + 7.0, q.y * 0.45 + t * 0.006)) - 0.5);
}
float AuroraErf(float x) { return sign(x) * sqrt(1.0 - exp(-1.2732 * x * x)); }

float3 NorthernLights(float3 dir, float jitter)  // jitter 0..1 moves the steps, so that they do not show
{
    const float t = g_View.auroraTop.w;
    const float slope = 1.0 / (max(dir.y, 0.0) + 0.13);
    const uint kSteps = 16u;
    float3 sum = 0.0;
    float km0 = 100.0;
    float3 f0 = AuroraField(dir.xz * (km0 * slope * 0.0045), t);  // 1 = about 220 km
    for (uint i = 1; i <= kSteps; ++i)
    {
        const float h1 = (float(i) - (i < kSteps ? jitter : 0.0)) / float(kSteps);
        const float km1 = 100.0 + 160.0 * h1 * h1;
        const float3 f1 = AuroraField(dir.xz * (km1 * slope * 0.0045), t);
        const float d = f1.z - f0.z;
        const bool bends = abs(d) > 1e-3;
        const float thin = 0.024, wide = 0.20, len = (km1 - km0) * slope;
        const float curtain = bends ? thin * 0.8862 * (AuroraErf(f1.z / thin) - AuroraErf(f0.z / thin)) / d : exp(-f0.z * f0.z / (thin * thin));
        if (curtain > 1e-4)
        {
            const float s = bends ? saturate(f0.z / (f0.z - f1.z)) : 0.5;  // where it is crossed
            const float2 q = lerp(f0.xy, f1.xy, s);
            const float h = (lerp(km0, km1, s) - 100.0) / 160.0;
            const float here = smoothstep(0.26, 0.55, AuroraNoise(q * 0.8 + 31.0 - t * 0.008));
            const float rays = 0.35 + 0.65 * AuroraNoise(float2(q.y * 34.0 + 6.0 * AuroraNoise(q * 3.0) + t * 0.10, 3.0)) * (0.5 + AuroraNoise(float2(q.y * 7.0 - t * 0.05, 9.0)));
            const float up = smoothstep(0.0, 0.05, h) * exp(-3.2 * h);
            sum += lerp(g_View.aurora.rgb, g_View.auroraTop.rgb, smoothstep(0.08, 0.6, h)) * (curtain * here * rays * up * len);
        }
        const float2 m = 0.5 * (f0.xy + f1.xy);  // the glow around it
        const float hm = (0.5 * (km0 + km1) - 100.0) / 160.0, zm = 0.5 * (f0.z + f1.z) / wide;
        sum += lerp(g_View.aurora.rgb, g_View.auroraTop.rgb, smoothstep(0.08, 0.6, hm)) * (0.022 * exp(-zm * zm - 3.2 * hm) * smoothstep(0.26, 0.55, AuroraNoise(m * 0.8 + 31.0 - t * 0.008)) * len);
        km0 = km1;
        f0 = f1;
    }
    return sum * 0.12 * smoothstep(0.03, 0.24, dir.y);
}

float3 SkyBackground(float3 dir, float jitter)
{
    if ((g_View.atmoFlags & kAtmoPhysicalSky) == 0u || g_View.skyViewSrv == kInvalidIndex) return LegacySkyColor(dir);
    const float viewHeight = AtmoCameraRadius();
    const float3 ro = float3(0.0, viewHeight, 0.0);
    const bool hitsGround = RaySphere(ro, dir, AtmoBottom()) >= 0.0;
    const float3 sun = g_View.sunDirection.xyz;
    const float2 vh = dir.xz, sh = sun.xz;
    const float lv = dot(vh, vh) * dot(sh, sh);
    const float cosLightView = lv > 1e-10 ? dot(vh, sh) * rsqrt(lv) : 1.0;
    Texture2D<float4> lut = ResourceDescriptorHeap[g_View.skyViewSrv];
    float3 L = lut.SampleLevel(g_LinearClamp, SkyViewDirToUv(viewHeight, dir.y, cosLightView, hitsGround), 0).rgb;

    const float radius = g_View.sunIlluminance.w;
    if (!hitsGround && g_View.sunDirection.w > 0.0 && g_View.trueSun.w == 0.0 && radius > 0.0)
    {
        const float angle = acos(clamp(dot(dir, sun), -1.0, 1.0));
        const float x = angle / radius;
        if (x < 1.15)
        {
            const float solidAngle = 2.0 * kAtmoPi * (1.0 - cos(radius));
            const float mu2 = saturate(1.0 - x * x);
            const float limb = 1.0 - 0.6 * (1.0 - sqrt(mu2));  // simple limb darkening
            const float edge = smoothstep(1.15, 1.0, x);
            const float3 disk = g_View.sunIlluminance.rgb / solidAngle * SampleTransmittance(viewHeight, dir.y) * limb * edge;
            const float through = 1.0 - g_View.greyLight.w;  // T26.1: nor is it seen through clouds that take its colour
            L += min(disk, 24000.0.xxx) * (through * through * through * through);
        }
    }

    // T7.1 moon disk: a sphere lit by the sun direction (phase), plus faint earthshine
    if (!hitsGround && g_View.moonDirection.w > 0.0 && radius > 0.0)
    {
        const float3 md = g_View.moonDirection.xyz;
        const float mr = radius * 3.0;  // art-directed: 3x the real angular size so it reads on screen
        const float x = acos(clamp(dot(dir, md), -1.0, 1.0)) / mr;
        if (x < 1.1)
        {
            const float3 t = normalize(cross(md, abs(md.y) > 0.99 ? float3(1, 0, 0) : float3(0, 1, 0)));
            const float3 b = cross(md, t);
            const float3 q = (dir - md * dot(dir, md)) / max(sin(mr), 1e-6);  // disk-plane offset, ~1 at the rim
            const float2 uv = float2(dot(q, t), dot(q, b));
            const float3 nrm = uv.x * t + uv.y * b - sqrt(saturate(1.0 - dot(uv, uv))) * md;  // faces the viewer
            const float mare = 0.8 + 0.2 * sin(uv.x * 9.0 + 1.3) * sin(uv.y * 7.0 - 0.4);  // cheap albedo variation
            const float lit = saturate(dot(nrm, g_View.trueSun.xyz)) * mare + 0.03;  // sun dir from moon ~= from earth; + earthshine
            const float3 E = g_View.moonDisk.rgb;
            L += min(E * lit * SampleTransmittance(viewHeight, dir.y) * smoothstep(1.1, 1.0, x), 2000.0.xxx);
        }
    }

    if (!hitsGround && g_View.aurora.w > 0.0) L += NorthernLights(dir, jitter) * SampleTransmittance(viewHeight, dir.y);

    // T7.1 night sky: one hashed star per cell of a cube-face grid, twinkling, faded in as the sun sets
    if (!hitsGround && (g_View.atmoFlags & kAtmoStars) != 0u)
    {
        const float night = saturate((-g_View.trueSun.y - 0.02) / 0.15);
        if (night > 0.0)
        {
            const float3 a = abs(dir);
            const float m = max(a.x, max(a.y, a.z));
            const float2 face = (a.x == m) ? dir.yz : (a.y == m) ? dir.xz : dir.xy;
            const float faceId = (a.x == m) ? (dir.x > 0 ? 0.0 : 1.0) : (a.y == m) ? (dir.y > 0 ? 2.0 : 3.0) : (dir.z > 0 ? 4.0 : 5.0);
            const float kCells = 384.0;
            const float2 p = (face / m * 0.5 + 0.5) * kCells;
            const float2 cell = floor(p);
            // Integer random numbers (pcg3d, Jarzynski and Olano 2020): those from a sine stood in rows.
            uint3 v = uint3(uint2(cell), uint(faceId)) * 1664525u + 1013904223u;
            v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
            v ^= v >> 16u;
            v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
            if ((v.x >> 16u) < 983u)  // 1.5% of cells hold a star
            {
                const float2 off = float2(v.yz >> 16u) / 65536.0 * 0.6 + 0.2;
                const float3 r = float3(v.x & 0xffffu, v.y & 0xffffu, v.z & 0xffffu) / 65536.0;
                const float d = length(p - cell - off);
                const float mag = pow(r.x, 6.0);  // few bright, many dim
                const float twinkle = 0.75 + 0.25 * sin(g_View.cameraPos.w * (3.0 + 5.0 * r.y) + r.z * 6.2831853);
                const float star = exp2(-d * d * 18.0) * (0.02 + 0.6 * mag) * twinkle;
                L += star * night * SampleTransmittance(viewHeight, dir.y) * lerp(float3(1.0, 0.86, 0.7), float3(0.8, 0.9, 1.05), saturate(r.y * 1.6));  // some warm, most cool
            }
        }
    }
    return L;
}

#endif
