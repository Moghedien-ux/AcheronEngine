// Acheron Engine 11.0 — Coherent 2D Advected World Wind Field Compute Pass (cs_6_0)
// Evaluates sweeping directional wind gusts + active radial/directional WindZones & transient explosions
// into a 128x128 RGBA16F texture sampled synchronously by Grass, Trees/Foliage, Strand Hair & Particles!

cbuffer WindFieldCB : register(b0)
{
    float4 gCenterAndExtent; // xy: worldCenterXZ, z: halfExtent (80m), w: elapsedTime
    float4 gBaseWind;        // xy: normalized windDirXZ, z: globalWindStrength, w: impulseCount
    float4 gImpulses[8];     // xy: worldXZ, z: radius, w: signed strength (+radial or localized gust)
};

RWTexture2D<float4> gWindOut : register(u0); // rg: velocityXZ, b: normalized gust 0..1, a: radial impulse mag

float WindHash(float2 p)
{
    p = frac(p * float2(127.1, 311.7));
    p += dot(p, p + 41.3);
    return frac(p.x * p.y);
}

float WindNoise(float2 p)
{
    float2 i = floor(p);
    float2 f = frac(p);
    float2 u = f * f * (3.0 - 2.0 * f);
    float a = WindHash(i);
    float b = WindHash(i + float2(1.0, 0.0));
    float c = WindHash(i + float2(0.0, 1.0));
    float d = WindHash(i + float2(1.0, 1.0));
    return lerp(lerp(a, b, u.x), lerp(c, d, u.x), u.y);
}

[numthreads(8, 8, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID)
{
    const uint kRes = 128u;
    if (dtid.x >= kRes || dtid.y >= kRes) return;

    float2 uv = (float2(dtid.xy) + 0.5) / float(kRes);
    float2 worldXZ = gCenterAndExtent.xy + (uv - 0.5) * (gCenterAndExtent.z * 2.0);
    float  t = gCenterAndExtent.w;

    float2 dir = gBaseWind.xy;
    float  dirLen = length(dir);
    dir = (dirLen > 1e-4) ? (dir / dirLen) : float2(0.86, 0.51);
    float  baseStr = max(gBaseWind.z, 0.0);

    // Advected rolling multi-octave wind gusts sweeping across open valleys
    float2 adv = worldXZ * 0.055 - dir * (t * 0.58);
    float gustLow  = WindNoise(adv * 0.65);
    float gustHigh = WindNoise(adv * 1.95 + float2(t * 0.14, -t * 0.11));
    float gust     = saturate(0.32 + gustLow * 0.52 + gustHigh * 0.34);

    // Transverse flutter wave perpendicular to prevailing wind
    float2 perp = float2(-dir.y, dir.x);
    float swirl = sin(dot(worldXZ, dir) * 0.24 - t * 2.1 + gustLow * 3.2) * 0.34;
    float2 velXZ = (dir * (0.55 + 0.95 * gust) + perp * swirl) * baseStr;

    float impulseAccum = 0.0;
    uint impCount = min((uint)(gBaseWind.w + 0.5), 8u);
    [loop]
    for (uint i = 0; i < impCount; ++i)
    {
        float4 imp = gImpulses[i];
        float  rad = max(imp.z, 0.25);
        float2 d = worldXZ - imp.xy;
        float  dist = length(d);
        if (dist < rad)
        {
            float falloff = 1.0 - dist / rad;
            falloff = falloff * falloff;
            float2 pushDir = (dist > 1e-3) ? (d / dist) : dir;
            velXZ += pushDir * (imp.w * falloff);
            impulseAccum += abs(imp.w) * falloff;
        }
    }

    gWindOut[dtid.xy] = float4(velXZ, gust, saturate(impulseAccum * 0.25));
}
