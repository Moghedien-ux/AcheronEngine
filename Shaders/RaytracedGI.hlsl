// Acheron Engine 9.0 — Hardware DirectX Raytracing (DXR 1.1 Inline RayQuery, cs_6_5)
// Reads EXACT G-Buffer WorldNormal & Roughness (t4) for crisp bump-mapped shadows, RTAO,
// True Dark-Interior Long-Range Sky Visibility, and GGX Roughness-Cone Specular Reflections!
//   gRtOut     (u0): R = RT Soft Sun Shadows, G = Short-Range RTAO, B = Long-Range Sky Visibility (0=Enclosed Cave, 1=Open Sky), A = valid
//   gRtReflOut (u1): RGB = Hardware Raytraced Roughness-Filtered Reflections, A = confidence

struct GpuRtMaterial
{
    float4 albedoAndRough;   // rgb: linear surface albedo, a: roughness
    float4 emissiveAndMetal; // rgb: emissive radiance, a: metallic
};

cbuffer RtGiCB : register(b0)
{
    row_major float4x4 gInvViewProj;
    row_major float4x4 gViewProj;
    float4 gCameraPosAndTime;       // xyz: cameraPos, w: elapsed time
    float4 gSunDirAndSoftness;      // xyz: sunDir (normalized), w: solar disk angular radius
    float4 gRtParams;               // x: aoRadius, y: frameIndex, z: softShadowsEnable, w: rtaoEnable
    float4 gTexSizeAndStep;         // xy: rtWidth, rtHeight, z: denoiseStep, w: rtReflEnable
    float4 gLocalLightPosAndRange;  // xyz: nearest burning torch/brazier worldPos, w: range (>0 = trace local shadow!)
    row_major float4x4 gPrevViewProj;
    float4 gSvgfParams;             // x: historyValid, y: temporalAlpha, z: normalEdgePower, w: isShadowPass
    float4 gRtSunColAndMaxMat;      // rgb: sunColor * sunIntensity, w: maxRtMaterialIdx
};

RaytracingAccelerationStructure gSceneTLAS       : register(t0);
Texture2D<float>                gDepthTex        : register(t1);
Texture2D<float4>               gGBufAlbedoMetal : register(t2);
Texture2D<float4>               gEnvMap          : register(t3);
Texture2D<float4>               gGBufNormalRough : register(t4);
Texture2D<float4>               gPrevHdrTex      : register(t5);
StructuredBuffer<GpuRtMaterial> gRtMaterials     : register(t6);
Texture2D<float4>               gSkyViewLut      : register(t7);
RWTexture2D<float4>             gRtOut           : register(u0);
RWTexture2D<float4>             gRtReflOut       : register(u1);
RWTexture2D<float4>             gRtBounceOut     : register(u2);
SamplerState                    gLinear          : register(s0);

static const float PI     = 3.14159265359;
static const float TWO_PI = 6.28318530718;

float3 ReconstructWorldPos(float2 uv, float depth)
{
    float4 ndc = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, depth, 1.0);
    float4 wp  = mul(ndc, gInvViewProj);
    return wp.xyz / max(abs(wp.w), 1e-5) * (wp.w >= 0.0 ? 1.0 : -1.0);
}

float InterleavedGradientNoise(float2 pixelPos, float frameSeed)
{
    float2 p = pixelPos + float2(frameSeed * 5.588238, frameSeed * 3.719234);
    return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
}

void BuildOrthonormalBasis(float3 n, out float3 t, out float3 b)
{
    float3 up = (abs(n.y) < 0.96) ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    t = normalize(cross(up, n));
    b = cross(n, t);
}

float2 DirToEquirect(float3 d)
{
    float3 n = normalize(d);
    return float2(atan2(n.z, n.x) / TWO_PI + 0.5, acos(clamp(n.y, -1.0, 1.0)) / PI);
}

float2 SkyViewDirToUV(float3 dir)
{
    float3 d = normalize(dir);
    float u = atan2(d.z, d.x) / TWO_PI + 0.5;
    float sinLat = clamp(d.y, -1.0, 1.0);
    float adj = sqrt(abs(sinLat));
    float v = (sinLat >= 0.0) ? (0.5 - 0.5 * adj) : (0.5 + 0.5 * adj);
    return float2(frac(u), clamp(v, 0.004, 0.996));
}

bool TraceOccluded(float3 origin, float3 dir, float tMin, float tMax)
{
    RayDesc ray;
    ray.Origin    = origin;
    ray.Direction = dir;
    ray.TMin      = tMin;
    ray.TMax      = tMax;

    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(gSceneTLAS, RAY_FLAG_NONE, 0xFF, ray);
    q.Proceed();
    return q.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
}

float TraceClosestHitEx(float3 origin, float3 dir, float tMin, float tMax, out uint outInstId, out bool outFrontFace)
{
    RayDesc ray;
    ray.Origin    = origin;
    ray.Direction = dir;
    ray.TMin      = tMin;
    ray.TMax      = tMax;

    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(gSceneTLAS, RAY_FLAG_NONE, 0xFF, ray);
    q.Proceed();
    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        outInstId    = q.CommittedInstanceID();
        outFrontFace = q.CommittedTriangleFrontFace();
        return q.CommittedRayT();
    }
    outInstId    = 0u;
    outFrontFace = true;
    return -1.0;
}

[numthreads(8, 8, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID)
{
    uint2 dim = uint2(gTexSizeAndStep.xy + 0.5);
    if (dtid.x >= dim.x || dtid.y >= dim.y) return;

    uint2 fullDim = uint2(1u, 1u);
    gDepthTex.GetDimensions(fullDim.x, fullDim.y);
    uint2  fullPx = min(dtid.xy * 2u, fullDim - 1u);
    float2 uv     = (float2(fullPx) + 0.5) / float2(fullDim);
    float  depth  = gDepthTex.Load(int3(fullPx, 0));

    if (depth >= 0.9998)
    {
        gRtOut[dtid.xy]       = float4(1.0, 1.0, 1.0, 0.0);
        gRtReflOut[dtid.xy]   = float4(0.0, 0.0, 0.0, 0.0);
        gRtBounceOut[dtid.xy] = float4(0.0, 0.0, 0.0, 0.0);
        return;
    }

    float3 P = ReconstructWorldPos(uv, depth);
    float4 gbNR = gGBufNormalRough.Load(int3(fullPx, 0));
    float3 N = (dot(gbNR.xyz, gbNR.xyz) > 1e-4) ? normalize(gbNR.xyz) : float3(0.0, 1.0, 0.0);
    float  roughness = clamp(gbNR.a, 0.04, 1.0);

    float3 V = normalize(gCameraPosAndTime.xyz - P);
    if (dot(N, V) < 0.0) N = -N;

    float distToCam = length(gCameraPosAndTime.xyz - P);
    float bias = clamp(0.025 + distToCam * 0.0022, 0.025, 0.16);
    float3 origin = P + N * bias;

    float frameMod  = fmod(gRtParams.y, 16.0);
    float randAngle = InterleavedGradientNoise(float2(dtid.xy), frameMod) * TWO_PI;
    float randRad   = InterleavedGradientNoise(float2(dtid.xy) + float2(37.0, 91.0), frameMod);

    // 1. Hardware DXR 1.1 Soft Area Sun Shadows
    float rtShadow = 1.0;
    if (gRtParams.z > 0.5)
    {
        float3 sunDir = normalize(gSunDirAndSoftness.xyz);
        if (dot(N, sunDir) > 0.01)
        {
            float3 sT, sB;
            BuildOrthonormalBasis(sunDir, sT, sB);
            float coneR = max(gSunDirAndSoftness.w, 0.004);
            float lit = 0.0;
            [unroll]
            for (int s = 0; s < 2; ++s)
            {
                float a = randAngle + float(s) * PI;
                float r = sqrt(saturate((float(s) + randRad) * 0.5)) * coneR;
                float3 rayDir = normalize(sunDir + (sT * cos(a) + sB * sin(a)) * r);
                lit += TraceOccluded(origin, rayDir, 0.04, 140.0) ? 0.0 : 1.0;
            }
            rtShadow = lit * 0.5;
        }
        else
        {
            rtShadow = 0.0;
        }
    }

    uint maxMatIdx = (uint)max(gRtSunColAndMaxMat.w, 0.0);

    // 2. Short-Range RTAO + Colored Multi-Bounce Radiance Feedback + Long-Range Sky Visibility
    float rtAo = 1.0;
    float rtSkyVis = 1.0;
    float3 bounceAccum = float3(0.0, 0.0, 0.0);
    if (gRtParams.w > 0.5)
    {
        float3 nT, nB;
        BuildOrthonormalBasis(N, nT, nB);
        float aoRad = max(gRtParams.x, 0.5);
        float occSum = 0.0;
        [unroll]
        for (int k = 0; k < 2; ++k)
        {
            float phi = randAngle + float(k) * PI;
            float u = saturate((float(k) + randRad) * 0.5);
            float sinT = sqrt(u);
            float cosT = sqrt(max(1.0 - u, 0.02));
            float3 dir = normalize(nT * (cos(phi) * sinT) + nB * (sin(phi) * sinT) + N * cosT);
            uint  hitInstId = 0u;
            bool  hitFront  = true;
            float hitT = TraceClosestHitEx(origin, dir, 0.03, aoRad, hitInstId, hitFront);
            if (hitT > 0.0)
            {
                float w = 1.0 - saturate(hitT / aoRad);
                occSum += w * w;

                // Reproject hit point to PREVIOUS-FRAME HDR radiance or fall back to GPU Material table off-screen
                float3 hitP = origin + dir * hitT;
                float4 prevHitClip = mul(float4(hitP, 1.0), gPrevViewProj);
                float2 prevHitUv   = float2(prevHitClip.x / max(abs(prevHitClip.w), 1e-5) * 0.5 + 0.5,
                                            0.5 - prevHitClip.y / max(abs(prevHitClip.w), 1e-5) * 0.5);
                float4 curHitClip  = mul(float4(hitP, 1.0), gViewProj);
                float2 curHitUv    = float2(curHitClip.x / max(abs(curHitClip.w), 1e-5) * 0.5 + 0.5,
                                            0.5 - curHitClip.y / max(abs(curHitClip.w), 1e-5) * 0.5);
                float3 prevRad = float3(0.0, 0.0, 0.0);
                if (prevHitClip.w > 0.0 && prevHitUv.x > 0.01 && prevHitUv.x < 0.99 && prevHitUv.y > 0.01 && prevHitUv.y < 0.99)
                    prevRad = min(max(gPrevHdrTex.SampleLevel(gLinear, prevHitUv, 0).rgb, 0.0), float3(3.2, 3.2, 3.2));

                GpuRtMaterial hitMat = gRtMaterials[min(hitInstId, maxMatIdx)];
                float3 matAlb = clamp(hitMat.albedoAndRough.rgb, 0.04, 0.92);
                if (curHitClip.w > 0.0 && curHitUv.x > 0.01 && curHitUv.x < 0.99 && curHitUv.y > 0.01 && curHitUv.y < 0.99)
                    matAlb = gGBufAlbedoMetal.SampleLevel(gLinear, curHitUv, 0).rgb;

                float3 offBounce = min(max(hitMat.emissiveAndMetal.rgb, 0.0), 3.0) * 0.60 +
                    matAlb * (gRtSunColAndMaxMat.rgb * (0.14 * saturate(gSunDirAndSoftness.y)) + float3(0.05, 0.06, 0.08));
                float3 radSrc = max(prevRad, offBounce);
                bounceAccum += radSrc * (0.48 * (1.0 - saturate(hitT / aoRad) * 0.65));
            }
        }
        rtAo = saturate(1.0 - (occSum * 0.5));

        // 2 fast binary ACCEPT_FIRST_HIT upper-hemisphere sky rays (18m max — catches vaulted cave ceilings instantly!)
        float skyOpen = 0.0;
        [unroll]
        for (int s = 0; s < 2; ++s)
        {
            float phi = randAngle + float(s) * PI + 0.7854;
            float sinT = 0.28 + 0.34 * frac(randRad + float(s) * 0.5);
            float cosT = sqrt(max(1.0 - sinT * sinT, 0.05));
            float3 upDir = normalize(float3(cos(phi) * sinT, cosT, sin(phi) * sinT));
            if (dot(upDir, N) < 0.08) upDir = normalize(upDir + N * 0.45);
            skyOpen += TraceOccluded(origin, upDir, 0.06, 18.0) ? 0.0 : 1.0;
        }
        rtSkyVis = skyOpen * 0.5;
    }

    gRtOut[dtid.xy]       = float4(rtShadow, rtAo, rtSkyVis, 1.0);
    gRtBounceOut[dtid.xy] = float4(bounceAccum, 1.0);

    // 3. Hardware DXR 1.1 Roughness-Filtered Glossy Specular Reflections (in-screen HDR + off-screen material & shadow evaluation!)
    if (gTexSizeAndStep.w > 0.5 && roughness < 0.78)
    {
        float3 R = reflect(-V, N);
        float3 rT, rB;
        BuildOrthonormalBasis(R, rT, rB);
        float coneSpread = roughness * roughness * 0.38;
        float3 rayDir = normalize(R + (rT * cos(randAngle) + rB * sin(randAngle)) * (coneSpread * sqrt(randRad)));
        if (dot(rayDir, N) < 0.02) rayDir = R;

        uint  reflInstId = 0u;
        bool  reflFront  = true;
        float hitT = TraceClosestHitEx(origin, rayDir, 0.08, 70.0, reflInstId, reflFront);
        float3 reflCol = float3(0.0, 0.0, 0.0);
        float hitConf = 0.0;

        if (hitT > 0.0)
        {
            float3 hitP = origin + rayDir * hitT;
            GpuRtMaterial hitMat = gRtMaterials[min(reflInstId, maxMatIdx)];
            bool   sunBlocked    = TraceOccluded(hitP - rayDir * 0.06, normalize(gSunDirAndSoftness.xyz), 0.04, 80.0);
            float3 hitSky        = gSkyViewLut.SampleLevel(gLinear, SkyViewDirToUV(float3(rayDir.x, max(rayDir.y, 0.05), rayDir.z)), 0).rgb;
            float3 offscreenRad  = min(max(hitMat.emissiveAndMetal.rgb, 0.0), 3.0) * 0.85 +
                clamp(hitMat.albedoAndRough.rgb, 0.04, 0.92) * (
                    gRtSunColAndMaxMat.rgb * (sunBlocked ? 0.04 : 0.30) +
                    max(hitSky, float3(0.06, 0.08, 0.12)) * (0.14 + 0.28 * rtSkyVis));

            float4 prevHitClip = mul(float4(hitP, 1.0), gPrevViewProj);
            float2 prevHitUv   = float2(prevHitClip.x / max(abs(prevHitClip.w), 1e-5) * 0.5 + 0.5,
                                        0.5 - prevHitClip.y / max(abs(prevHitClip.w), 1e-5) * 0.5);
            float4 curHitClip  = mul(float4(hitP, 1.0), gViewProj);
            float2 curHitUv    = float2(curHitClip.x / max(abs(curHitClip.w), 1e-5) * 0.5 + 0.5,
                                        0.5 - curHitClip.y / max(abs(curHitClip.w), 1e-5) * 0.5);
            if (prevHitClip.w > 0.0 && prevHitUv.x > 0.02 && prevHitUv.x < 0.98 && prevHitUv.y > 0.02 && prevHitUv.y < 0.98)
            {
                float edgeFade = saturate(min(min(prevHitUv.x, 1.0 - prevHitUv.x), min(prevHitUv.y, 1.0 - prevHitUv.y)) * 12.0);
                float3 prevHdr = min(max(gPrevHdrTex.SampleLevel(gLinear, prevHitUv, 0).rgb, 0.0), float3(5.0, 5.0, 5.0));
                float3 hitAlb  = (curHitClip.w > 0.0 && curHitUv.x > 0.01 && curHitUv.x < 0.99 && curHitUv.y > 0.01 && curHitUv.y < 0.99)
                    ? gGBufAlbedoMetal.SampleLevel(gLinear, curHitUv, 0).rgb
                    : clamp(hitMat.albedoAndRough.rgb, 0.04, 0.92);
                float3 sunLit = max(prevHdr, hitAlb * (0.18 + 0.80 * saturate(gSunDirAndSoftness.y) * rtSkyVis));
                reflCol = lerp(offscreenRad, sunLit, edgeFade);
                hitConf = lerp(0.84, 1.0, edgeFade);
            }
            else
            {
                reflCol = offscreenRad;
                hitConf = 0.84;
            }
        }
        else
        {
            float3 envCol = gEnvMap.SampleLevel(gLinear, DirToEquirect(rayDir), 0).rgb;
            float3 skyCol = gSkyViewLut.SampleLevel(gLinear, SkyViewDirToUV(float3(rayDir.x, max(rayDir.y, -0.02), rayDir.z)), 0).rgb;
            float  hasLut = step(0.01, dot(skyCol, float3(0.333, 0.333, 0.333)));
            reflCol = lerp(envCol, lerp(envCol, skyCol, 0.65), hasLut) * (0.08 + 0.92 * rtSkyVis);
            hitConf = 0.88;
        }
        gRtReflOut[dtid.xy] = float4(reflCol, hitConf * (1.0 - smoothstep(0.45, 0.78, roughness)));
    }
    else
    {
        gRtReflOut[dtid.xy] = float4(0.0, 0.0, 0.0, 0.0);
    }
}
