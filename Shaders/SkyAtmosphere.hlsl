#include "Common.hlsli"

Texture2D<float4> gCloudTex         : register(t0);
Texture2D<float4> gSkyViewLut       : register(t1);
Texture2D<float4> gTransmittanceLut : register(t2);
SamplerState      gLinearClamp      : register(s0);

cbuffer SkyAtmoCB : register(b1)
{
    float4 gSkyAtmoParams;       // x: physicalAtmoEnable, y: nightSkyEnable, z: auroraStrength, w: trueSunIntensity
    float4 gTrueSunDirAndNightW; // xyz: true sunDir, w: nightWeight
    float4 gMoonDirAndPhase;     // xyz: moonDir, w: lunar phase
};

struct VSOut
{
    float4 pos : SV_Position;
    float2 ndc : TEXCOORD0;
    float2 uv  : TEXCOORD1;
};

VSOut VSMain(uint vid : SV_VertexID)
{
    VSOut o;
    float2 uv = float2((vid << 1) & 2, vid & 2);
    o.uv  = uv;
    o.ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    o.pos = float4(o.ndc, 1.0, 1.0);
    return o;
}

float4 PSMain(VSOut input) : SV_Target
{
    float4 worldNear = mul(float4(input.ndc, 0.0, 1.0), gInvViewProj);
    float4 worldFar  = mul(float4(input.ndc, 1.0, 1.0), gInvViewProj);
    float3 rayDir = normalize(worldFar.xyz / worldFar.w - worldNear.xyz / worldNear.w);

    float3 sunDir = normalize(gTrueSunDirAndNightW.xyz);
    float  sunInt = gSkyAtmoParams.w;
    const bool useLegacyClouds = (gPlayerPosAndRadius.w < 0.0);

    float3 col;
    if (gSkyAtmoParams.x > 0.5)
    {
        float2 skyUv = AtmoSkyViewDirToUV(rayDir);
        col = gSkyViewLut.SampleLevel(gLinearClamp, skyUv, 0).rgb;

        // Crisp solar disk + corona attenuated by physical Transmittance LUT (fades below horizon)
        float sunHorizFade = smoothstep(-0.04, 0.04, sunDir.y);
        if (rayDir.y > -0.05 && sunHorizFade > 1e-4)
        {
            float sunCos    = saturate(dot(rayDir, sunDir));
            float sunDisc   = smoothstep(0.99935, 0.99982, sunCos);
            float innerGlow = pow(sunCos, 512.0) * 2.8;
            float midHalo   = pow(sunCos, 48.0)  * 0.52;
            float outerMie  = pow(sunCos, 10.0)  * 0.09;
            float3 sunTrans = gTransmittanceLut.SampleLevel(
                gLinearClamp, AtmoTransmittanceUV(6360.2, clamp(rayDir.y, -0.2, 1.0)), 0).rgb;
            col += gSunColorAndShadowBias.rgb * sunTrans * (sunDisc * 26.0 + innerGlow + midHalo + outerMie)
                 * clamp(sunInt * 0.5, 0.3, 1.8) * sunHorizFade;
        }
        // Subtle procedural clouds fallback if dedicated raymarch is off
        if ((gShadowParams.w < 0.0 || useLegacyClouds) && gCloudAndWindParams.x > 0.01 && rayDir.y > 0.01)
        {
            float cloudN = Fbm2D(rayDir.xz / max(rayDir.y, 0.12) * 0.55 + gCameraPosAndTime.w * gCloudAndWindParams.y * 0.02);
            float cov = saturate((cloudN - (1.0 - gCloudAndWindParams.x)) * 2.2) * smoothstep(0.01, 0.16, rayDir.y);
            col = lerp(col, gSunColorAndShadowBias.rgb * 1.15 + col * 0.35, cov * 0.72);
        }
    }
    else
    {
        col = EvaluateProceduralSky(
            rayDir, sunDir,
            gSkyZenithAndAmbient.rgb,
            gSkyHorizonAndFogStart.rgb,
            gGroundColorAndFogDens.rgb,
            gSunColorAndShadowBias.rgb,
            true,
            gCameraPosAndTime.w * gCloudAndWindParams.y,
            (gShadowParams.w < 0.0 || useLegacyClouds) ? gCloudAndWindParams.x : 0.0,
            false);
    }

    // Astronomical Night Sky: Twinkling Starfield, Galactic Band, Phase-Lit 3D Moon & Polar Aurora
    if (gSkyAtmoParams.y > 0.5 && rayDir.y > 0.0)
    {
        float nightW = max(gTrueSunDirAndNightW.w, smoothstep(0.10, -0.14, sunDir.y)) * smoothstep(0.0, 0.12, rayDir.y);
        if (nightW > 0.001)
        {
            float nt = gCameraPosAndTime.w;

            // Dual-layer spherical 3D starfield (zero polar distortion)
            float3 starAccum = float3(0.0, 0.0, 0.0);
            [unroll]
            for (int sl = 0; sl < 2; ++sl)
            {
                float  scale = (sl == 0) ? 240.0 : 420.0;
                float3 p     = rayDir * scale;
                float3 cell  = floor(p);
                float3 f     = frac(p) - 0.5;
                float  h     = Hash31(cell + float3(19.7, 43.1, 71.3));
                if (h > (sl == 0 ? 0.968 : 0.955))
                {
                    float3 off = float3(Hash31(cell + 1.3), Hash31(cell + 5.7), Hash31(cell + 11.9)) - 0.5;
                    float  d   = length(f - off * 0.52);
                    float  rad = smoothstep(0.26, 0.03, d);
                    float  twk = 0.78 + 0.22 * sin(nt * 2.5 + h * 40.0);
                    float  temp = Hash31(cell + 29.1);
                    float3 sCol = lerp(float3(0.68, 0.82, 1.05), float3(1.05, 0.88, 0.65), temp);
                    starAccum += sCol * (rad * twk * (sl == 0 ? 1.85 : 0.72));
                }
            }

            // Subtle Galactic dust lane & faint nebular band
            float  galPlane = abs(dot(rayDir, normalize(float3(0.45, 0.65, 0.61))));
            float2 galUv    = float2(atan2(rayDir.z, rayDir.x) * 2.2, galPlane * 6.0);
            float  galBand  = exp(-galPlane * 6.8) * (0.35 + 0.65 * Fbm2D(galUv));
            float3 galCol   = float3(0.045, 0.062, 0.11) * galBand;

            // Phase-lit 3D Astronomical Moon, Craters & Cool Silver Lunar Corona
            float3 moonDir = normalize(gMoonDirAndPhase.xyz);
            float3 moonCol = float3(0.0, 0.0, 0.0);
            if (moonDir.y > -0.04)
            {
                float  moonDot    = dot(rayDir, moonDir);
                float3 moonRight  = normalize(cross(float3(0.0, 1.0, 0.0), moonDir));
                float3 moonUpVec  = cross(moonDir, moonRight);
                float2 moonLocal  = float2(dot(rayDir, moonRight), dot(rayDir, moonUpVec));
                float  moonRadius = 0.032;
                float  moonR      = length(moonLocal) / moonRadius;

                float  corona = pow(saturate(moonDot), 220.0) * 1.45
                              + pow(saturate(moonDot), 32.0) * 0.24
                              + pow(saturate(moonDot), 8.0) * 0.05;
                moonCol += float3(0.58, 0.74, 1.00) * corona;

                if (moonR < 1.04 && moonDot > 0.0)
                {
                    float2 sp     = clamp(moonLocal / moonRadius, float2(-1.0, -1.0), float2(1.0, 1.0));
                    float  z      = sqrt(saturate(1.0 - dot(sp, sp)));
                    float3 mNorm  = normalize(float3(sp.x, sp.y, z));
                    float3 phaseL = normalize(float3(0.45, 0.25, 0.86));
                    float  lit    = smoothstep(-0.08, 0.35, dot(mNorm, phaseL));
                    float  limb   = pow(saturate(z), 0.35);

                    float  mariaFbm = Fbm2D(sp * 3.4 + float2(1.7, 4.2));
                    float  detailN  = Fbm2D(sp * 11.5 + float2(8.3, 2.1));
                    float  albedoM  = lerp(0.42, 1.0, smoothstep(0.32, 0.72, mariaFbm)) * (0.80 + 0.36 * detailN);

                    float  discEdge = smoothstep(1.02, 0.94, moonR);
                    float3 moonSurf = float3(0.92, 0.96, 1.00) * (albedoM * lit * limb * 14.0);
                    moonCol = lerp(moonCol, moonSurf, discEdge);
                }
            }

            // Optional Polar Aurora Ribbons
            float3 auroraCol = float3(0.0, 0.0, 0.0);
            if (gSkyAtmoParams.z > 0.01)
            {
                float2 aUv  = (rayDir.xz / max(rayDir.y, 0.12)) * 1.35 + float2(nt * 0.035, -nt * 0.02);
                float  curt = pow(saturate(sin(aUv.x * 3.8 + Fbm2D(aUv * 1.8) * 5.2) * 0.5 + 0.5), 3.0);
                float  vEnv = smoothstep(0.08, 0.28, rayDir.y) * smoothstep(0.85, 0.28, rayDir.y);
                auroraCol = lerp(float3(0.10, 0.95, 0.48), float3(0.55, 0.22, 0.92), saturate(rayDir.y * 1.8)) * (curt * vEnv * gSkyAtmoParams.z * 0.75);
            }

            col += (starAccum * 1.45 + galCol + moonCol + auroraCol) * nightW;
        }
    }

    // Composite dedicated temporally accumulated volumetric cloudscape when enabled (w > 0)
    if (gCloudAndWindParams.x > 0.01 && rayDir.y > 0.0)
    {
        float4 cloud = gCloudTex.SampleLevel(gLinearClamp, input.uv, 0);
        col = col * saturate(cloud.a) + cloud.rgb;
    }

    return float4(col, 1.0);
}
