// Acheron Engine 13.0 — 3D Perlin-Worley Multi-Scattering Volumetric Cloudscape (cs_6_0)
// Samples precomputed 128^3 Perlin-Worley shape & 32^3 Worley erosion Texture3D volumes with
// adaptive 48-step raymarching, 6-step cone light-marching, 3-octave multi-scattering,
// physical Atmosphere LUT sun/sky coupling, wispy cirrus accent, and 256x256 Cloud Shadow Map!

#include "Common.hlsli"

#undef gInvViewProj
cbuffer CloudCB : register(b0)
{
    row_major float4x4 gCloudInvViewProj;
    row_major float4x4 gCloudPrevViewProj;
    float4 gCloudCamPosAndTime;    // xyz: camPos, w: elapsedTime
    float4 gCloudSunDirAndInt;     // xyz: sunDir, w: sunIntensity
    float4 gCloudSunColorAndCov;   // rgb: sunColor, w: coverage
    float4 gCloudZenithAndType;    // rgb: skyZenith, w: cloudType (0=stratus, 0.5=cumulus, 1=anvil)
    float4 gCloudHorizonAndAlt;    // rgb: skyHorizon, w: cloudAltitude (m)
    float4 gCloudGroundAndThick;   // rgb: groundBounce, w: cloudThickness (m)
    float4 gCloudWindAndShadow;    // xy: windXZ, z: cloudSpeed, w: cloudShadowStrength
    float4 gCloudTexAndFrame;      // xy: texSize, zw: frameIndex, historyValid
};

Texture2D<float4>   gPrevClouds      : register(t0);
Texture3D<float4>   gCloudShape3D    : register(t1);
Texture3D<float4>   gCloudDetail3D   : register(t2);
Texture2D<float4>   gSkyViewLut      : register(t3);
Texture2D<float4>   gTransmittanceLut: register(t4);
Texture2D<float>    gSceneDepth      : register(t5);
RWTexture2D<float4> gOutClouds       : register(u0); // CSRenderClouds -> rgb: radiance, a: transmittance
RWTexture2D<float>  gOutShadow       : register(u1); // CSCloudShadows -> shadow visibility (0..1)
SamplerState        gLinearClamp     : register(s0);
SamplerState        gLinearWrap      : register(s1);

float RemapCloud(float val, float oldMin, float oldMax, float newMin, float newMax)
{
    return newMin + (val - oldMin) / max(oldMax - oldMin, 1e-5) * (newMax - newMin);
}

float CloudHeightGradient(float h, float cloudType)
{
    float stratus = smoothstep(0.02, 0.14, h) * (1.0 - smoothstep(0.28, 0.52, h));
    float cumulus = smoothstep(0.03, 0.16, h) * (1.0 - smoothstep(0.58, 0.94, h));
    float anvil   = smoothstep(0.03, 0.14, h) * (1.0 - smoothstep(0.76, 0.99, h));
    float grad = (cloudType < 0.5)
        ? lerp(stratus, cumulus, cloudType * 2.0)
        : lerp(cumulus, anvil, (cloudType - 0.5) * 2.0);
    // Crisp flat condensation base + rounded vertical roll-off
    return saturate(grad);
}

float EvaluateCloudDensity3D(float3 worldPos, float hFrac, float coverage, float cloudType, float2 windDrift, bool sampleDetail)
{
    if (hFrac <= 0.0 || hFrac >= 1.0 || coverage <= 0.01) return 0.0;

    // Regional weather variation (fast single-tap 2D noise inside inner raymarch loop)
    float2 weatherUv = worldPos.xz * 0.00018 + windDrift * 0.35;
    float weatherCov = ValueNoise2D(weatherUv);
    float localType  = saturate(cloudType + (ValueNoise2D(weatherUv * 1.7 + 7.3) - 0.5) * 0.35);

    float3 baseUvw = worldPos * float3(0.00024, 0.00042, 0.00024) + float3(windDrift.x, hFrac * 0.04, windDrift.y);
    // Anvil shear along upper altitude
    baseUvw.xz += gCloudWindAndShadow.xy * (hFrac * hFrac * 0.085);

    float4 shapeTex = gCloudShape3D.SampleLevel(gLinearWrap, baseUvw, 0);
    float lowFreqFbm = shapeTex.g * 0.625 + shapeTex.b * 0.25 + shapeTex.a * 0.125;
    float baseShape  = RemapCloud(shapeTex.r, -(1.0 - lowFreqFbm), 1.0, 0.0, 1.0);

    float grad = CloudHeightGradient(hFrac, localType);
    baseShape *= grad;

    float regionalCov = saturate(coverage * lerp(0.74, 1.32, weatherCov));
    float anvilSpread = lerp(1.0, 1.18, smoothstep(0.65, 0.92, hFrac) * saturate(cloudType * 1.2));
    float effCov      = saturate(regionalCov * anvilSpread);

    float covRemap = RemapCloud(baseShape, 1.0 - effCov, 1.0, 0.0, 1.0);
    covRemap = saturate(covRemap) * effCov;
    if (covRemap <= 0.002) return 0.0;

    float finalDensity = covRemap;
    if (sampleDetail)
    {
        float3 detailUvw = baseUvw * 5.2 + float3(windDrift.x * 1.4, -hFrac * 0.25, windDrift.y * 1.4);
        // Subtle altitude swirl distortion
        detailUvw.xz += float2(shapeTex.g - 0.5, shapeTex.b - 0.5) * 0.14;
        float3 detailTex = gCloudDetail3D.SampleLevel(gLinearWrap, detailUvw, 0).rgb;
        float highFreqFbm = detailTex.r * 0.625 + detailTex.g * 0.25 + detailTex.b * 0.125;
        // Wispy tendrils near bottom, puffy cauliflower edges at top
        float detailMod = lerp(highFreqFbm, 1.0 - highFreqFbm, saturate(hFrac * 5.0));
        finalDensity = max(RemapCloud(covRemap, detailMod * 0.24, 1.0, 0.0, 1.0), 0.0);
    }

    return finalDensity * 2.55;
}

float EvaluateHighCirrus(float3 dir, float coverage, float2 windDrift)
{
    if (dir.y <= 0.04 || coverage <= 0.05) return 0.0;
    float2 cuv = (dir.xz / max(dir.y, 0.08)) * 0.78 + windDrift * 1.25;
    float wisp1 = Fbm2D(float2(cuv.x * 1.55 + cuv.y * 0.42, cuv.y * 0.58));
    float wisp2 = ValueNoise2D(cuv * 4.4);
    float c = saturate((wisp1 * 0.74 + wisp2 * 0.26 - lerp(0.74, 0.44, coverage)) * 3.1);
    return c * 0.26 * smoothstep(0.04, 0.22, dir.y);
}

[numthreads(8, 8, 1)]
void CSRenderClouds(uint3 dtid : SV_DispatchThreadID)
{
    uint2 dim = uint2(gCloudTexAndFrame.xy + 0.5);
    if (dtid.x >= dim.x || dtid.y >= dim.y) return;

    float2 uv  = (float2(dtid.xy) + 0.5) / gCloudTexAndFrame.xy;
    float2 ndc = float2(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    float4 worldNear = mul(float4(ndc, 0.0, 1.0), gCloudInvViewProj);
    float4 worldFar  = mul(float4(ndc, 1.0, 1.0), gCloudInvViewProj);
    float3 rayOrigin = gCloudCamPosAndTime.xyz;
    float3 rayDir    = normalize(worldFar.xyz / worldFar.w - worldNear.xyz / worldNear.w);

    float4 fresh = float4(0.0, 0.0, 0.0, 1.0); // zero radiance, full transmittance

    float sceneD = gSceneDepth.SampleLevel(gLinearClamp, uv, 0);
    float maxSceneDist = 1e6;
    if (sceneD < 0.9998)
    {
        float4 sceneWp = mul(float4(ndc, sceneD, 1.0), gCloudInvViewProj);
        float3 scenePos = sceneWp.xyz / max(abs(sceneWp.w), 1e-5) * (sceneWp.w >= 0.0 ? 1.0 : -1.0);
        maxSceneDist = length(scenePos - rayOrigin);
    }

    // 2x2 temporal Bayer checkerboard sampling (also force fresh evaluation on foreground mountain intersection silhouettes)
    uint frameIdx    = (uint)(gCloudTexAndFrame.z + 0.5);
    bool histValid   = (gCloudTexAndFrame.w > 0.5);
    uint checkerSlot = ((dtid.x & 1u) + (dtid.y & 1u) * 2u);
    bool computeNow  = (!histValid) || ((frameIdx & 3u) == checkerSlot) || (sceneD < 0.9998);

    float slabBot = gCloudHorizonAndAlt.w;
    float slabTop = slabBot + max(gCloudGroundAndThick.w, 240.0);
    float t0 = (rayDir.y > 0.010)
        ? max((slabBot - rayOrigin.y) / max(rayDir.y, 0.025), 0.0)
        : ((rayOrigin.y >= slabBot) ? 0.0 : 1e6);
    float t1 = (rayDir.y > 0.010)
        ? max((slabTop - rayOrigin.y) / max(rayDir.y, 0.025), t0 + 120.0)
        : ((rayOrigin.y > slabBot) ? max((slabBot - rayOrigin.y) / min(rayDir.y, -0.025), 0.0) : 0.0);
    t1 = min(min(t1, t0 + 11000.0), maxSceneDist);

    if (computeNow && gCloudSunColorAndCov.w > 0.01 && (t1 > t0 + 8.0))
    {

        const int kFineSteps = 28;
        float fineDt = (t1 - t0) / float(kFineSteps);
        float jitter = Hash21(float2(dtid.xy) + float2(frameIdx * 17.3, frameIdx * 31.7));

        float3 sunDir  = normalize(gCloudSunDirAndInt.xyz);
        float  sunCos  = dot(rayDir, sunDir);
        float  sunElev = saturate(sunDir.y * 2.2 + 0.15);
        float  nightBlend = smoothstep(0.08, -0.06, sunDir.y);
        float3 moonDir    = normalize(float3(-sunDir.x, -sunDir.y, max(sunDir.z, 0.35)));
        float  moonCos    = dot(rayDir, moonDir);
        float3 lightDir   = normalize(lerp(sunDir, moonDir, nightBlend));
        float3 moonIrr    = float3(0.46, 0.62, 0.94) * (0.72 * nightBlend);

        // Physical atmosphere transmittance & sky-view bounce sampling
        float camRadiusKm = 6360.0 + max(rayOrigin.y * 0.001 + 0.12, 0.05);
        float3 sunTrans   = gTransmittanceLut.SampleLevel(gLinearClamp, AtmoTransmittanceUV(camRadiusKm, sunDir.y), 0).rgb;
        float3 skyZenith  = gSkyViewLut.SampleLevel(gLinearClamp, AtmoSkyViewDirToUV(float3(0.0, 0.92, 0.39)), 0).rgb;
        float3 skyHoriz   = gSkyViewLut.SampleLevel(gLinearClamp, AtmoSkyViewDirToUV(normalize(float3(rayDir.x, 0.03, rayDir.z))), 0).rgb;
        float  useAtmoLuts = step(0.01, dot(skyZenith + skyHoriz, float3(0.33, 0.33, 0.33)));

        float3 physicalSunCol = lerp(gCloudSunColorAndCov.rgb, sunTrans * gCloudSunColorAndCov.rgb * 1.15, useAtmoLuts * 0.65);
        float3 sunIrr = physicalSunCol * max(gCloudSunDirAndInt.w * 0.50, 0.78) * (1.15 + 0.45 * sunElev);
        float3 ambTop = lerp(lerp(gCloudHorizonAndAlt.rgb, gCloudZenithAndType.rgb, 0.45),
                             lerp(skyHoriz, skyZenith, 0.55), useAtmoLuts * 0.75) * (0.92 * lerp(1.0, 0.24, nightBlend));
        float3 ambBot = lerp(lerp(gCloudGroundAndThick.rgb, gCloudHorizonAndAlt.rgb, 0.60),
                             lerp(gCloudGroundAndThick.rgb, skyHoriz, 0.65), useAtmoLuts * 0.70) * (0.58 * lerp(1.0, 0.24, nightBlend));

        float2 windDrift = gCloudWindAndShadow.xy * (gCloudCamPosAndTime.w * 0.016 * gCloudWindAndShadow.z);
        float coverage   = gCloudSunColorAndCov.w;
        float cType      = gCloudZenithAndType.w;

        float transmittance = 1.0;
        float3 scattered  = float3(0.0, 0.0, 0.0);
        float distAccum   = 0.0;
        float alphaAccum  = 0.0;

        // Adaptive empty-space skipping + 28 fine steps inside active cumulus volumes
        float t = t0 + fineDt * jitter;
        bool inCloud = false;
        int  emptyCount = 0;

        [loop]
        for (int iter = 0; iter < 28; ++iter)
        {
            if (t >= t1 || transmittance < 0.020) break;

            float3 pos   = rayOrigin + rayDir * t;
            float  hFrac = saturate((pos.y - slabBot) / max(slabTop - slabBot, 1.0));
            float  dens  = EvaluateCloudDensity3D(pos, hFrac, coverage, cType, windDrift, inCloud);

            if (!inCloud)
            {
                if (dens > 0.002)
                {
                    inCloud = true;
                    emptyCount = 0;
                    t = max(t0, t - fineDt * 0.85);
                    continue;
                }
                t += fineDt * 2.0;
                continue;
            }

            if (dens > 0.002)
            {
                emptyCount = 0;

                // 4-step cone-biased light march (sun by day, moon at night) for crisp volumetric self-shadowing
                static const float kSunStepDist[4] = { 85.0, 220.0, 520.0, 1150.0 };
                static const float kSunWeight[4]   = { 0.42, 0.50,  0.58,  0.68 };
                float opticalSun = 0.0;
                [unroll]
                for (int s = 0; s < 4; ++s)
                {
                    float3 sp  = pos + lightDir * kSunStepDist[s];
                    float  shF = saturate((sp.y - slabBot) / max(slabTop - slabBot, 1.0));
                    opticalSun += EvaluateCloudDensity3D(sp, shF, coverage, cType, windDrift, s == 0) * kSunWeight[s];
                }

                // 3-octave multi-scattering energy approximation + Beer-Powder dark-edge silver lining
                float powder = 1.0 - exp(-dens * 2.8);
                float3 directLight = float3(0.0, 0.0, 0.0);
                [unroll]
                for (int oct = 0; oct < 3; ++oct)
                {
                    float atten  = pow(0.46, float(oct));
                    float ext    = pow(0.50, float(oct));
                    float phaseE = pow(0.62, float(oct));
                    float hgF    = HenyeyGreenstein(sunCos, 0.80 * phaseE);
                    float hgB    = HenyeyGreenstein(sunCos, -0.28 * phaseE);
                    float ph     = lerp(hgB, hgF, 0.76) * 3.2 + 0.36;
                    float beer   = exp(-opticalSun * 1.15 * ext);
                    directLight += sunIrr * (beer * ph * atten);
                }
                // Enhance silver-lining rims near forward solar angles while keeping cloud bases sculptural
                float silverRim = lerp(0.45, 1.0, powder * (0.4 + 0.6 * saturate(sunCos * 0.5 + 0.5)));
                if (nightBlend > 0.01)
                {
                    float moonRim = lerp(0.48, 1.0, powder * (0.4 + 0.6 * saturate(moonCos * 0.5 + 0.5)));
                    float moonPh  = HenyeyGreenstein(moonCos, 0.72) * 1.8 + 0.35;
                    directLight = directLight * (1.0 - nightBlend * 0.97) + moonIrr * (exp(-opticalSun * 0.90) * moonPh * moonRim);
                }
                else
                {
                    directLight *= silverRim;
                }

                float3 amb = lerp(ambBot, ambTop, pow(hFrac, 0.65));
                float3 lum = amb + directLight;

                float stepTr = exp(-dens * fineDt * 0.0024);
                float3 integ = lum * (1.0 - stepTr);
                float wStep  = transmittance * (1.0 - stepTr);
                distAccum   += t * wStep;
                alphaAccum  += wStep;
                scattered   += transmittance * integ;
                transmittance *= stepTr;
            }
            else
            {
                ++emptyCount;
                if (emptyCount >= 4)
                {
                    inCloud = false;
                }
            }

            t += fineDt;
        }

        // High-altitude wispy cirrus canopy above cumulus slab (only on unoccluded sky rays)
        float cirrus = (sceneD >= 0.9998) ? EvaluateHighCirrus(rayDir, coverage, windDrift) : 0.0;
        if (cirrus > 0.002 && transmittance > 0.04)
        {
            float hgCir = HenyeyGreenstein(sunCos, 0.76) * 1.65;
            float3 cirCol = physicalSunCol * (0.62 + 0.55 * hgCir) + skyHoriz * 0.34;
            if (nightBlend > 0.01)
            {
                cirCol = cirCol * (1.0 - nightBlend * 0.95) + moonIrr * (0.45 + 0.65 * HenyeyGreenstein(moonCos, 0.72));
            }
            scattered += transmittance * cirCol * cirrus;
            transmittance *= (1.0 - cirrus * 0.42);
        }

        // Seamless distance aerial perspective extinction & horizon blending
        float  horizFade    = smoothstep(0.012, 0.18, rayDir.y);
        float  avgCloudDist = (alphaAccum > 1e-4) ? (distAccum / alphaAccum) : t1;
        float  aerialBlend  = saturate(1.0 - exp(-max(avgCloudDist - 900.0, 0.0) * 0.00018));
        float  cloudAlpha   = (1.0 - transmittance) * horizFade;
        float3 resolvedCol  = scattered / max(1.0 - transmittance, 1e-4);
        float3 horizonCol   = (useAtmoLuts > 0.5) ? skyHoriz : gCloudHorizonAndAlt.rgb;
        float3 farHaze      = lerp(resolvedCol, horizonCol, max(1.0 - horizFade, aerialBlend * 0.78));
        fresh = float4(farHaze * cloudAlpha, 1.0 - cloudAlpha);
    }

    if (!histValid || (rayDir.y <= 0.010 && t1 <= t0 + 8.0) || sceneD < 0.9998)
    {
        gOutClouds[dtid.xy] = (t1 <= t0 + 8.0) ? float4(0.0, 0.0, 0.0, 1.0) : fresh;
        return;
    }

    // Temporally reproject previous cloud frame at infinity along rayDir
    float4 prevClip = mul(float4(rayOrigin + rayDir * 4500.0, 1.0), gCloudPrevViewProj);
    float2 prevUv = uv;
    bool validProj = (prevClip.w > 0.1);
    if (validProj)
    {
        float2 pNdc = prevClip.xy / prevClip.w;
        prevUv = float2(pNdc.x * 0.5 + 0.5, 0.5 - pNdc.y * 0.5);
        validProj = (prevUv.x >= 0.0 && prevUv.x <= 1.0 && prevUv.y >= 0.0 && prevUv.y <= 1.0);
    }

    float4 prevVal = validProj ? gPrevClouds.SampleLevel(gLinearClamp, prevUv, 0) : fresh;
    if (computeNow)
    {
        gOutClouds[dtid.xy] = lerp(prevVal, fresh, validProj ? 0.34 : 1.0);
    }
    else
    {
        gOutClouds[dtid.xy] = prevVal;
    }
}

[numthreads(8, 8, 1)]
void CSCloudShadows(uint3 dtid : SV_DispatchThreadID)
{
    const uint kRes = 256u;
    if (dtid.x >= kRes || dtid.y >= kRes) return;

    float2 uv = (float2(dtid.xy) + 0.5) / float(kRes);
    float2 worldXZ = gCloudCamPosAndTime.xz + (uv - 0.5) * 240.0;

    float coverage  = gCloudSunColorAndCov.w;
    float shadowStr = gCloudWindAndShadow.w;
    if (coverage <= 0.02 || shadowStr <= 0.01)
    {
        gOutShadow[dtid.xy] = 1.0;
        return;
    }

    float3 sunDir = normalize(gCloudSunDirAndInt.xyz);
    float  slabMidY = gCloudHorizonAndAlt.w + gCloudGroundAndThick.w * 0.42;
    float  rayT = max((slabMidY - 2.0) / max(sunDir.y, 0.18), 100.0);
    float3 cloudHitPos = float3(worldXZ.x, 2.0, worldXZ.y) + sunDir * rayT;

    float2 windDrift = gCloudWindAndShadow.xy * (gCloudCamPosAndTime.w * 0.016 * gCloudWindAndShadow.z);
    float3 p = cloudHitPos * float3(1.35, 1.0, 1.35);
    float d0 = EvaluateCloudDensity3D(p, 0.32, coverage, gCloudZenithAndType.w, windDrift, false);
    float d1 = EvaluateCloudDensity3D(p * 1.12 + sunDir * 420.0, 0.62, coverage, gCloudZenithAndType.w, windDrift, false);
    float optical = (d0 + d1 * 0.85) * 0.90;

    float vis = lerp(1.0, exp(-optical * 1.45), saturate(shadowStr));
    gOutShadow[dtid.xy] = clamp(vis, 0.34, 1.0);
}
