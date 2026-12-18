// Acheron Engine 7.0 — Real-Time Persistent Deformable Snow & Mud Trail Heightfield Compute Shader (cs_6_0)

cbuffer SnowTrailCB : register(b0)
{
    float4 gBounds;          // xy: worldCenterXZ, z: worldHalfExtent (36.0), w: deltaTime
    float4 gStampParams;     // x: stampCount (0..8), y: healRate, z: clearFlag (0/1), w: texSize (512)
    float4 gStamps[8];       // xy: worldXZ, z: radius, w: depthStrength
};

RWTexture2D<float> gTrailMap : register(u0);

[numthreads(8, 8, 1)]
void CSMain(uint3 dtid : SV_DispatchThreadID)
{
    uint dim = (uint)(gStampParams.w + 0.5);
    if (dtid.x >= dim || dtid.y >= dim) return;

    if (gStampParams.z > 0.5)
    {
        gTrailMap[dtid.xy] = 0.0;
        return;
    }

    float cur = gTrailMap[dtid.xy];

    // Optional gentle wind-blown snow refill
    if (gStampParams.y > 0.0)
    {
        cur = max(0.0, cur - gStampParams.y * gBounds.w);
    }

    float2 uv = (float2(dtid.xy) + 0.5) / gStampParams.w;
    float2 worldXZ = gBounds.xy + (uv * 2.0 - 1.0) * gBounds.z;

    uint cnt = min((uint)(gStampParams.x + 0.5), 8u);
    for (uint i = 0; i < cnt; ++i)
    {
        float2 d = worldXZ - gStamps[i].xy;
        float r = max(gStamps[i].z, 0.1);
        float distSq = dot(d, d);
        if (distSq < r * r)
        {
            float nd = sqrt(distSq) / r;
            // Smooth boot/trench profile with soft raised rim feel
            float press = (1.0 - nd * nd);
            press = press * press * gStamps[i].w;
            cur = max(cur, saturate(press));
        }
    }

    gTrailMap[dtid.xy] = cur;
}
