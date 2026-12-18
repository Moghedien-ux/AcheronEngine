// Acheron Engine 20.0 — Hardware Variable Rate Shading (VRS Tier 2) Tile Rate Classifier (cs_6_0)
// Evaluates per-tile luminance contrast, depth discontinuities, and velocity to output a R8_UINT shading rate image.

cbuffer VrsCB : register(b0)
{
    uint4  gVrsDims;   // x: screenW, y: screenH, z: tileSize, w: tilesX
    float4 gVrsParams; // x: varianceThreshold, y: motionThresholdPx, z: hasPrevHdr (>0.5), w: tilesY
};

Texture2D<float4> gPrevHdr  : register(t0);
Texture2D<float2> gVelocity : register(t1);
Texture2D<float>  gDepth    : register(t2);
RWTexture2D<uint> gVrsOut   : register(u0);

static const uint kShadingRate1x1 = 0x0u;
static const uint kShadingRate1x2 = 0x1u;
static const uint kShadingRate2x1 = 0x4u;
static const uint kShadingRate2x2 = 0x5u;

[numthreads(8, 8, 1)]
void CSVrsGenerate(uint3 dtid : SV_DispatchThreadID)
{
    uint tilesX = gVrsDims.w;
    uint tilesY = (uint)(gVrsParams.w + 0.5);
    if (dtid.x >= tilesX || dtid.y >= tilesY) return;

    uint2 screenMax = max(gVrsDims.xy, uint2(1u, 1u)) - uint2(1u, 1u);
    uint  tileSize  = max(gVrsDims.z, 4u);
    uint  stepPx    = max(tileSize / 4u, 1u);
    uint2 originPx  = dtid.xy * tileSize;

    float  minL    = 1e6;
    float  maxL    = 0.0;
    float  minD    = 1.0;
    float  maxD    = 0.0;
    float2 velSum  = float2(0.0, 0.0);

    [unroll]
    for (uint iy = 0u; iy < 4u; ++iy)
    {
        [unroll]
        for (uint ix = 0u; ix < 4u; ++ix)
        {
            uint2 px = min(originPx + uint2(ix * stepPx + stepPx / 2u, iy * stepPx + stepPx / 2u), screenMax);
            float  d = gDepth.Load(int3(px, 0));
            minD = min(minD, d);
            maxD = max(maxD, d);

            float3 col = max(gPrevHdr.Load(int3(px, 0)).rgb, 0.0);
            float  l   = dot(col, float3(0.2126, 0.7152, 0.0722));
            l = l / (1.0 + l);
            minL = min(minL, l);
            maxL = max(maxL, l);

            velSum += gVelocity.Load(int3(px, 0));
        }
    }

    float  lumSpan   = maxL - minL;
    float  depthSpan = maxD - minD;
    float2 avgVelPx  = (velSum * (1.0 / 16.0)) * float2(gVrsDims.xy);
    float  speedPx   = length(avgVelPx);
    float  varThresh = max(gVrsParams.x, 0.01);

    uint rate = kShadingRate1x1;
    if (minD >= 0.9995)
    {
        rate = kShadingRate2x2;
    }
    else if (gVrsParams.z < 0.5 || depthSpan > 0.015 || lumSpan > varThresh * 2.5)
    {
        rate = kShadingRate1x1;
    }
    else if (speedPx > max(gVrsParams.y, 1.0) * 2.0 && lumSpan < varThresh * 1.4)
    {
        rate = kShadingRate2x2;
    }
    else if (lumSpan < varThresh * 0.55)
    {
        rate = kShadingRate2x2;
    }
    else if (lumSpan < varThresh)
    {
        rate = (abs(avgVelPx.x) >= abs(avgVelPx.y)) ? kShadingRate2x1 : kShadingRate1x2;
    }

    gVrsOut[dtid.xy] = rate;
}
