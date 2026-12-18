// Acheron Engine 12.5 — Physically-Based Multi-Scattering Sky Atmosphere LUTs (cs_6_0)
// Computes curved-planet Rayleigh + Mie + Ozone Transmittance LUT (256x64) and
// Multi-Scattering Sky-View LUT (192x108) with non-linear horizon concentration.

#include "Common.hlsli"

cbuffer AtmoCB : register(b0)
{
    float4 gAtmoSunDirAndInt;      // xyz: normalized sun dir, w: intensity
    float4 gAtmoSunColorAndTime;   // rgb: sun color, w: time
    float4 gAtmoZenithAndRayleigh; // rgb: artistic zenith, w: rayleighScale
    float4 gAtmoHorizonAndMie;     // rgb: artistic horizon, w: mieScale
    float4 gAtmoGroundAndCamY;     // rgb: ground albedo, w: cameraAltitudeKm
    float4 gAtmoDims;              // xy: dst dims, z: artisticBlend (0..1), w: unused
    row_major float4x4 gAtmoInvViewProj;
    float4 gAtmoCamPosAndMaxDist;  // xyz: camPos, w: maxDistMeters (400)
};

Texture2D<float4>   gTransmittanceIn : register(t0);
RWTexture2D<float4> gLutOut          : register(u0);
RWTexture3D<float4> gAerialLutOut    : register(u1);
SamplerState        gLinearClamp     : register(s0);

static const float kPlanetRadiusKm = 6360.0;
static const float kAtmoTopKm      = 6460.0;

float RaySphereMaxDist(float r, float mu, float radius)
{
    float disc = r * r * (mu * mu - 1.0) + radius * radius;
    return max(-r * mu + sqrt(max(disc, 0.0)), 0.0);
}

bool HitsPlanet(float r, float mu)
{
    return (mu < 0.0) && ((r * r * (mu * mu - 1.0) + kPlanetRadiusKm * kPlanetRadiusKm) >= 0.0);
}

float3 EvaluateExtinction(float altKm, out float3 sigmaRayleigh, out float sigmaMieS, out float3 sigmaExt)
{
    const float3 betaR = float3(5.802e-3, 13.558e-3, 33.1e-3) * max(gAtmoZenithAndRayleigh.w, 0.1);
    const float  betaM = 3.996e-3 * max(gAtmoHorizonAndMie.w, 0.05);
    const float  betaMAbs = 0.444e-3 * max(gAtmoHorizonAndMie.w, 0.05);
    const float3 betaO = float3(0.650e-3, 1.881e-3, 0.085e-3);

    float dR = exp(-altKm / 8.0);
    float dM = exp(-altKm / 1.2);
    float dO = max(0.0, 1.0 - abs(altKm - 25.0) / 15.0);

    sigmaRayleigh = betaR * dR;
    sigmaMieS     = betaM * dM;
    sigmaExt      = sigmaRayleigh + (betaM + betaMAbs) * dM + betaO * dO;
    return sigmaExt;
}

float3 ComputeOpticalDepth(float r, float mu, float dist, int steps)
{
    float dt = dist / float(steps);
    float3 od = float3(0.0, 0.0, 0.0);
    for (int i = 0; i < steps; ++i)
    {
        float t = (float(i) + 0.5) * dt;
        float ri = sqrt(r * r + t * t + 2.0 * r * mu * t);
        float alt = max(ri - kPlanetRadiusKm, 0.0);
        float3 sR, sE;
        float sM;
        od += EvaluateExtinction(alt, sR, sM, sE) * dt;
    }
    return od;
}

[numthreads(8, 8, 1)]
void CSTransmittance(uint3 dtid : SV_DispatchThreadID)
{
    uint2 dims = uint2(gAtmoDims.xy + 0.5);
    if (dtid.x >= dims.x || dtid.y >= dims.y) return;

    float2 uv = (float2(dtid.xy) + 0.5) / gAtmoDims.xy;
    float H = sqrt(max(kAtmoTopKm * kAtmoTopKm - kPlanetRadiusKm * kPlanetRadiusKm, 1.0));
    float rho = H * uv.y;
    float r = sqrt(rho * rho + kPlanetRadiusKm * kPlanetRadiusKm);

    float dMin = kAtmoTopKm - r;
    float dMax = rho + H;
    float d = dMin + uv.x * (dMax - dMin);
    float mu = (d == 0.0) ? 1.0 : clamp((H * H - rho * rho - d * d) / (2.0 * r * d), -1.0, 1.0);
    float pathLen = RaySphereMaxDist(r, mu, kAtmoTopKm);

    float3 od = ComputeOpticalDepth(r, mu, pathLen, 32);
    gLutOut[dtid.xy] = float4(exp(-od), 1.0);
}

[numthreads(8, 8, 1)]
void CSSkyView(uint3 dtid : SV_DispatchThreadID)
{
    uint2 dims = uint2(gAtmoDims.xy + 0.5);
    if (dtid.x >= dims.x || dtid.y >= dims.y) return;

    float2 uv = (float2(dtid.xy) + 0.5) / gAtmoDims.xy;
    float3 viewDir = AtmoSkyViewUVToDir(uv);
    float3 sunDir  = normalize(gAtmoSunDirAndInt.xyz);

    float camAlt = max(gAtmoGroundAndCamY.w, 0.08);
    float r = kPlanetRadiusKm + camAlt;
    float mu = viewDir.y;

    float tMax = RaySphereMaxDist(r, mu, kAtmoTopKm);
    if (HitsPlanet(r, mu))
    {
        float disc = r * r * (mu * mu - 1.0) + kPlanetRadiusKm * kPlanetRadiusKm;
        tMax = min(tMax, max(-r * mu - sqrt(max(disc, 0.0)), 0.0));
    }

    float cosTheta = dot(viewDir, sunDir);
    float phaseR   = 3.0 / (16.0 * PI) * (1.0 + cosTheta * cosTheta);
    float g        = 0.78;
    float g2       = g * g;
    float phaseM   = 3.0 / (8.0 * PI) * ((1.0 - g2) * (1.0 + cosTheta * cosTheta)) /
                     ((2.0 + g2) * pow(max(1.0 + g2 - 2.0 * g * cosTheta, 1e-3), 1.5));

    const int kSteps = 28;
    float dt = tMax / float(kSteps);
    float3 trans = float3(1.0, 1.0, 1.0);
    float3 accumR = float3(0.0, 0.0, 0.0);
    float3 accumM = float3(0.0, 0.0, 0.0);
    float3 multiScatter = float3(0.0, 0.0, 0.0);

    for (int i = 0; i < kSteps; ++i)
    {
        float t = (float(i) + 0.5) * dt;
        float3 samplePos = float3(0.0, r, 0.0) + viewDir * t;
        float ri = length(samplePos);
        float alt = max(ri - kPlanetRadiusKm, 0.0);
        float3 localUp = samplePos / ri;
        float sunMu = dot(localUp, sunDir);

        float3 sR, sE;
        float sM;
        EvaluateExtinction(alt, sR, sM, sE);

        float3 stepTrans = exp(-sE * dt);
        float3 sunTrans  = gTransmittanceIn.SampleLevel(gLinearClamp, AtmoTransmittanceUV(ri, sunMu), 0).rgb;
        if (HitsPlanet(ri, sunMu)) sunTrans *= 0.02;

        float3 integ = (1.0 - stepTrans) / max(sE, 1e-6);
        accumR += trans * sunTrans * sR * integ;
        accumM += trans * sunTrans * float3(sM, sM, sM) * integ;

        // Isotropic 2nd-order multi-scattering approximation (keeps twilight horizons luminous & grounded)
        float3 msSource = (sR + float3(sM, sM, sM) * 0.45) * (0.18 + 0.24 * saturate(sunMu * 0.5 + 0.5));
        multiScatter += trans * msSource * integ * (0.45 + 0.55 * sunTrans);

        trans *= stepTrans;
    }

    float dayHorizon = smoothstep(-0.14, 0.12, sunDir.y);
    float sunEnergy = clamp(gAtmoSunDirAndInt.w * 2.15, 0.25, 11.5);
    float3 sunTint  = gAtmoSunColorAndTime.rgb;
    float3 skyPhys  = (accumR * phaseR + accumM * phaseM + multiScatter) * sunTint * (sunEnergy * dayHorizon);

    // Ground bounce tint below the horizon + soft twilight ambient floor
    if (viewDir.y < 0.0)
    {
        float3 sunGroundTrans = gTransmittanceIn.SampleLevel(gLinearClamp, AtmoTransmittanceUV(kPlanetRadiusKm + 0.2, sunDir.y), 0).rgb;
        float3 groundLit = gAtmoGroundAndCamY.rgb * sunTint * sunGroundTrans * (0.14 + 0.38 * saturate(sunDir.y)) * dayHorizon;
        float horizonBlend = smoothstep(0.0, -0.18, viewDir.y);
        skyPhys = lerp(skyPhys, groundLit + skyPhys * 0.25, horizonBlend);
    }

    // Subtle artistic mood harmonization so stylized/night presets retain their color key
    float3 artistic = EvaluateProceduralSky(
        viewDir, sunDir,
        gAtmoZenithAndRayleigh.rgb,
        gAtmoHorizonAndMie.rgb,
        gAtmoGroundAndCamY.rgb,
        sunTint, false) * lerp(0.14, 1.0, dayHorizon);
    float3 starFloor = float3(0.005, 0.009, 0.022) * (1.0 - dayHorizon);
    float3 finalSky  = lerp(skyPhys, artistic, saturate(gAtmoDims.z)) + starFloor;

    gLutOut[dtid.xy] = float4(max(finalSky, 0.0), 1.0);
}

// Acheron 20.0 — 3D Frustum-Aligned Aerial Perspective Volume LUT (32x32x32)
[numthreads(8, 8, 4)]
void CSAerialPerspectiveLut(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= 32u || dtid.y >= 32u || dtid.z >= 32u) return;

    float2 uv  = (float2(dtid.xy) + 0.5) / 32.0;
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float4 wN  = mul(float4(ndc, 0.0, 1.0), gAtmoInvViewProj);
    float4 wF  = mul(float4(ndc, 1.0, 1.0), gAtmoInvViewProj);
    float3 viewDir = normalize(wF.xyz / max(abs(wF.w), 1e-5) - wN.xyz / max(abs(wN.w), 1e-5));
    float3 sunDir  = normalize(gAtmoSunDirAndInt.xyz);

    float  sliceT  = (float(dtid.z) + 0.5) / 32.0;
    float  maxDist = max(gAtmoCamPosAndMaxDist.w, 40.0) * 0.001; // km
    float  tMax    = max(sliceT * sliceT * maxDist, 1e-4);

    float camAlt = max(gAtmoGroundAndCamY.w, 0.05);
    float r      = kPlanetRadiusKm + camAlt;

    float cosTheta = dot(viewDir, sunDir);
    float phaseR   = 3.0 / (16.0 * PI) * (1.0 + cosTheta * cosTheta);
    float g        = 0.78;
    float g2       = g * g;
    float phaseM   = 3.0 / (8.0 * PI) * ((1.0 - g2) * (1.0 + cosTheta * cosTheta)) /
                     ((2.0 + g2) * pow(max(1.0 + g2 - 2.0 * g * cosTheta, 1e-3), 1.5));

    const int kSteps = 8;
    float  dt        = tMax / float(kSteps);
    float3 trans     = float3(1.0, 1.0, 1.0);
    float3 accumR    = float3(0.0, 0.0, 0.0);
    float3 accumM    = float3(0.0, 0.0, 0.0);
    float3 multiScat = float3(0.0, 0.0, 0.0);

    [unroll]
    for (int i = 0; i < kSteps; ++i)
    {
        float  t         = (float(i) + 0.5) * dt;
        float3 samplePos = float3(0.0, r, 0.0) + viewDir * t;
        float  ri        = length(samplePos);
        float  alt       = max(ri - kPlanetRadiusKm, 0.0);
        float  sunMu     = dot(samplePos / ri, sunDir);

        float3 sR, sE;
        float  sM;
        EvaluateExtinction(alt, sR, sM, sE);

        float3 stepTrans = exp(-sE * dt);
        float3 sunTrans  = gTransmittanceIn.SampleLevel(gLinearClamp, AtmoTransmittanceUV(ri, sunMu), 0).rgb;
        if (HitsPlanet(ri, sunMu)) sunTrans *= 0.02;

        float3 integ = (1.0 - stepTrans) / max(sE, 1e-6);
        accumR    += trans * sunTrans * sR * integ;
        accumM    += trans * sunTrans * float3(sM, sM, sM) * integ;
        float3 msSrc = (sR + float3(sM, sM, sM) * 0.45) * (0.18 + 0.24 * saturate(sunMu * 0.5 + 0.5));
        multiScat += trans * msSrc * integ * (0.45 + 0.55 * sunTrans);
        trans     *= stepTrans;
    }

    float  dayHorizon = smoothstep(-0.14, 0.12, sunDir.y);
    float  sunEnergy = clamp(gAtmoSunDirAndInt.w * 2.15, 0.25, 11.5);
    float3 inScatter = (accumR * phaseR + accumM * phaseM + multiScat) * gAtmoSunColorAndTime.rgb * (sunEnergy * dayHorizon);
    float  avgTrans  = saturate(dot(trans, float3(0.3333, 0.3333, 0.3333)));
    inScatter += float3(0.006, 0.012, 0.026) * ((1.0 - avgTrans) * (1.0 - dayHorizon));
    gAerialLutOut[dtid] = float4(max(inScatter, 0.0), avgTrans);
}
