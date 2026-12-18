// Acheron Engine 13.0 — Seamless Tileable 3D Cloud Noise Generator (cs_6_0)
// Precomputes 128^3 Perlin-Worley base shape volume and 32^3 high-frequency Worley detail volume.

RWTexture3D<float4> gOutVolume : register(u0);

float3 Hash33Periodic(int3 cell, int period)
{
    int3 wrapped = ((cell % period) + period) % period;
    float3 p = float3(wrapped);
    p = float3(
        dot(p, float3(127.1, 311.7, 74.7)),
        dot(p, float3(269.5, 183.3, 246.1)),
        dot(p, float3(113.5, 271.9, 124.6)));
    return frac(sin(p) * 43758.5453123);
}

float TileableGradientNoise3D(float3 uvw, float freq)
{
    int period = max((int)round(freq), 1);
    float3 p = uvw * float(period);
    int3 i = (int3)floor(p);
    float3 f = frac(p);
    float3 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);

    float accum[8];
    [unroll]
    for (int dz = 0; dz <= 1; ++dz)
    {
        [unroll]
        for (int dy = 0; dy <= 1; ++dy)
        {
            [unroll]
            for (int dx = 0; dx <= 1; ++dx)
            {
                float3 grad = normalize(Hash33Periodic(i + int3(dx, dy, dz), period) * 2.0 - 1.0 + 1e-4);
                float3 delta = f - float3(dx, dy, dz);
                accum[dx + dy * 2 + dz * 4] = dot(grad, delta);
            }
        }
    }

    float nx00 = lerp(accum[0], accum[1], u.x);
    float nx10 = lerp(accum[2], accum[3], u.x);
    float nx01 = lerp(accum[4], accum[5], u.x);
    float nx11 = lerp(accum[6], accum[7], u.x);
    float nxy0 = lerp(nx00, nx10, u.y);
    float nxy1 = lerp(nx01, nx11, u.y);
    return saturate(lerp(nxy0, nxy1, u.z) * 0.72 + 0.5);
}

float TileablePerlinFbm3D(float3 uvw, float baseFreq, int octaves)
{
    float sum = 0.0;
    float amp = 0.5;
    float norm = 0.0;
    float freq = baseFreq;
    [loop]
    for (int o = 0; o < octaves; ++o)
    {
        sum += amp * TileableGradientNoise3D(uvw, freq);
        norm += amp;
        amp *= 0.5;
        freq *= 2.0;
    }
    return sum / max(norm, 1e-4);
}

float TileableWorley3D(float3 uvw, float freq)
{
    int period = max((int)round(freq), 1);
    float3 p = uvw * float(period);
    int3 id = (int3)floor(p);
    float3 fd = frac(p);

    float minDistSq = 10.0;
    [unroll]
    for (int z = -1; z <= 1; ++z)
    {
        [unroll]
        for (int y = -1; y <= 1; ++y)
        {
            [unroll]
            for (int x = -1; x <= 1; ++x)
            {
                int3 offset = int3(x, y, z);
                float3 rnd = Hash33Periodic(id + offset, period);
                float3 cellPos = float3(offset) + rnd - fd;
                minDistSq = min(minDistSq, dot(cellPos, cellPos));
            }
        }
    }
    return saturate(1.0 - sqrt(minDistSq));
}

float TileableWorleyFbm3D(float3 uvw, float freq)
{
    float w0 = TileableWorley3D(uvw, freq);
    float w1 = TileableWorley3D(uvw, freq * 2.0);
    float w2 = TileableWorley3D(uvw, freq * 4.0);
    return saturate(w0 * 0.625 + w1 * 0.25 + w2 * 0.125);
}

float RemapRange(float val, float oldMin, float oldMax, float newMin, float newMax)
{
    return newMin + (val - oldMin) / max(oldMax - oldMin, 1e-5) * (newMax - newMin);
}

[numthreads(8, 8, 4)]
void CSGenShape3D(uint3 dtid : SV_DispatchThreadID)
{
    uint3 dim;
    gOutVolume.GetDimensions(dim.x, dim.y, dim.z);
    if (dtid.x >= dim.x || dtid.y >= dim.y || dtid.z >= dim.z) return;

    float3 uvw = (float3(dtid) + 0.5) / float3(dim);
    float perlin = TileablePerlinFbm3D(uvw, 4.0, 5);
    float worley4  = TileableWorleyFbm3D(uvw, 4.0);
    float worley8  = TileableWorleyFbm3D(uvw, 8.0);
    float worley16 = TileableWorleyFbm3D(uvw, 16.0);
    float worley32 = TileableWorleyFbm3D(uvw, 32.0);

    // Hybrid Perlin-Worley base shape for billowy cumulus crowns & soft bottoms
    float perlinWorley = saturate(RemapRange(perlin, -(1.0 - worley4), 1.0, 0.0, 1.0));
    perlinWorley = saturate(lerp(perlinWorley, worley4, 0.35));

    gOutVolume[dtid] = float4(perlinWorley, worley8, worley16, worley32);
}

[numthreads(8, 8, 4)]
void CSGenDetail3D(uint3 dtid : SV_DispatchThreadID)
{
    uint3 dim;
    gOutVolume.GetDimensions(dim.x, dim.y, dim.z);
    if (dtid.x >= dim.x || dtid.y >= dim.y || dtid.z >= dim.z) return;

    float3 uvw = (float3(dtid) + 0.5) / float3(dim);
    float w4  = TileableWorleyFbm3D(uvw, 4.0);
    float w8  = TileableWorleyFbm3D(uvw, 8.0);
    float w16 = TileableWorleyFbm3D(uvw, 16.0);

    gOutVolume[dtid] = float4(w4, w8, w16, 1.0);
}
