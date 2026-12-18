// Acheron Engine 17.0 — Tile-Based Per-Object + Camera Motion Blur (cs_6_0)
// 1) CSMotionTileMax: 16x16 display-pixel tile max velocity reduction
// 2) CSMotionNeighborMax: 3x3 neighbor dilation across moving silhouettes
// 3) CSMotionBlurGather: 12-tap IGN-jittered scatter-as-gather silhouette reconstruction

cbuffer MotionBlurCB : register(b0)
{
    float4 gScreenAndInv;      // xy: dispW, dispH; zw: 1/dispW, 1/dispH
    float4 gTileDimsAndParams; // xy: tileW, tileH; z: strength, w: maxRadiusPx
    float4 gDepthAndFrame;     // x: proj[2][2], y: proj[3][2], z: frameIndex, w: shutterScale
};

Texture2D<float4>   gSceneHdr    : register(t0);
Texture2D<float2>   gVelocityTex : register(t1);
Texture2D<float>    gDepthTex    : register(t2);
Texture2D<float2>   gTileVelIn   : register(t3);
RWTexture2D<float2> gOutTileVel  : register(u0);
RWTexture2D<float4> gOutColor    : register(u1);
SamplerState        gLinearClamp : register(s0);

float LinearizeDepthMb(float d)
{
    return gDepthAndFrame.y / max(d - gDepthAndFrame.x, 1e-5);
}

float SoftDepthCompareMb(float za, float zb)
{
    return clamp(1.0 - (za - zb) / max(0.05 * min(za, zb), 0.12), 0.0, 1.0);
}

float ConeMb(float distPx, float speedPx)
{
    return clamp(1.0 - distPx / max(speedPx, 1.0), 0.0, 1.0);
}

float CylinderMb(float distPx, float speedPx)
{
    return 1.0 - smoothstep(0.95 * speedPx, 1.05 * speedPx, distPx);
}

[numthreads(8, 8, 1)]
void CSMotionTileMax(uint3 dtid : SV_DispatchThreadID)
{
    uint tileW = (uint)(gTileDimsAndParams.x + 0.5);
    uint tileH = (uint)(gTileDimsAndParams.y + 0.5);
    if (dtid.x >= tileW || dtid.y >= tileH) return;

    float2 maxVel = float2(0.0, 0.0);
    float  maxLenSq = 0.0;

    // 4x4 strided subsamples across the 16x16 tile using normalized UVs (works at any RenderScale)
    [unroll]
    for (int ty = 0; ty < 4; ++ty)
    {
        [unroll]
        for (int tx = 0; tx < 4; ++tx)
        {
            float2 dispPx = float2(dtid.xy) * 16.0 + float2(float(tx) * 4.0 + 2.0, float(ty) * 4.0 + 2.0);
            float2 uv = clamp(dispPx * gScreenAndInv.zw, gScreenAndInv.zw, 1.0 - gScreenAndInv.zw);
            float  d  = gDepthTex.SampleLevel(gLinearClamp, uv, 0);
            if (d >= 0.9998) continue;

            float2 v = gVelocityTex.SampleLevel(gLinearClamp, uv, 0);
            float  lSq = dot(v, v);
            if (lSq > maxLenSq)
            {
                maxLenSq = lSq;
                maxVel = v;
            }
        }
    }

    float maxRadiusUv = gTileDimsAndParams.w * max(gScreenAndInv.z, gScreenAndInv.w);
    float vLen = sqrt(maxLenSq);
    if (vLen > maxRadiusUv && vLen > 1e-6)
    {
        maxVel *= (maxRadiusUv / vLen);
    }

    gOutTileVel[dtid.xy] = maxVel;
}

[numthreads(8, 8, 1)]
void CSMotionNeighborMax(uint3 dtid : SV_DispatchThreadID)
{
    int tileW = (int)(gTileDimsAndParams.x + 0.5);
    int tileH = (int)(gTileDimsAndParams.y + 0.5);
    if ((int)dtid.x >= tileW || (int)dtid.y >= tileH) return;

    float2 bestVel = float2(0.0, 0.0);
    float  bestLenSq = 0.0;

    [unroll]
    for (int oy = -1; oy <= 1; ++oy)
    {
        [unroll]
        for (int ox = -1; ox <= 1; ++ox)
        {
            int2 tc = clamp(int2(dtid.xy) + int2(ox, oy), int2(0, 0), int2(tileW - 1, tileH - 1));
            float2 v = gTileVelIn.Load(int3(tc, 0));
            float  lSq = dot(v, v);
            if (lSq > bestLenSq)
            {
                bestLenSq = lSq;
                bestVel = v;
            }
        }
    }

    gOutTileVel[dtid.xy] = bestVel;
}

[numthreads(8, 8, 1)]
void CSMotionBlurGather(uint3 dtid : SV_DispatchThreadID)
{
    uint w = (uint)(gScreenAndInv.x + 0.5);
    uint h = (uint)(gScreenAndInv.y + 0.5);
    if (dtid.x >= w || dtid.y >= h) return;

    float4 centerCol = gSceneHdr.Load(int3(dtid.xy, 0));
    float2 uv = (float2(dtid.xy) + 0.5) * gScreenAndInv.zw;

    uint tileW = max(1u, (uint)(gTileDimsAndParams.x + 0.5));
    uint tileH = max(1u, (uint)(gTileDimsAndParams.y + 0.5));
    uint2 tileCoord = min(dtid.xy / 16u, uint2(tileW - 1u, tileH - 1u));

    float2 domVel = gTileVelIn.Load(int3(tileCoord, 0)) * gTileDimsAndParams.z * gDepthAndFrame.w;
    float  domPx  = length(domVel * gScreenAndInv.xy);
    if (domPx < 0.75)
    {
        gOutColor[dtid.xy] = centerCol;
        return;
    }

    float  centerDepth = gDepthTex.SampleLevel(gLinearClamp, uv, 0);
    if (centerDepth >= 0.9998)
    {
        gOutColor[dtid.xy] = centerCol;
        return;
    }

    float  zC = LinearizeDepthMb(centerDepth);
    float2 velC = gVelocityTex.SampleLevel(gLinearClamp, uv, 0) * gTileDimsAndParams.z * gDepthAndFrame.w;
    float  speedC = max(length(velC * gScreenAndInv.xy), 0.5);

    float maxRadiusPx = max(gTileDimsAndParams.w, 4.0);
    if (domPx > maxRadiusPx)
    {
        domVel *= (maxRadiusPx / domPx);
        domPx = maxRadiusPx;
    }

    float ign = frac(52.9829189 * frac(dot(float2(dtid.xy) + gDepthAndFrame.z * 5.588238, float2(0.06711056, 0.00583715))));
    float weightSum = 1.0 / max(speedC, 0.5);
    float3 accumCol = centerCol.rgb * weightSum;

    static const int kTaps = 12;
    [unroll]
    for (int i = 0; i < kTaps; ++i)
    {
        float t = ((float(i) + ign) / float(kTaps)) * 2.0 - 1.0;
        float2 sampleUv = clamp(uv + domVel * (t * 0.5), gScreenAndInv.zw, 1.0 - gScreenAndInv.zw);

        float  dS = gDepthTex.SampleLevel(gLinearClamp, sampleUv, 0);
        if (dS >= 0.9998) continue;

        float  zS = LinearizeDepthMb(dS);
        float2 velS = gVelocityTex.SampleLevel(gLinearClamp, sampleUv, 0) * gTileDimsAndParams.z * gDepthAndFrame.w;
        float  speedS = max(length(velS * gScreenAndInv.xy), 0.5);

        float distPx = abs(t * 0.5) * domPx;
        float fg = SoftDepthCompareMb(zC, zS);
        float bg = SoftDepthCompareMb(zS, zC);

        float wSample = fg * ConeMb(distPx, speedS)
                      + bg * ConeMb(distPx, speedC)
                      + CylinderMb(distPx, speedS) * CylinderMb(distPx, speedC) * 2.0;

        float3 tapCol = gSceneHdr.SampleLevel(gLinearClamp, sampleUv, 0).rgb;
        accumCol  += tapCol * wSample;
        weightSum += wSample;
    }

    gOutColor[dtid.xy] = float4(accumCol / max(weightSum, 1e-5), centerCol.a);
}
