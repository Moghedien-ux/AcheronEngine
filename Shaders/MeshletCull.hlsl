// Acheron Engine 12.0 — GPU Meshlet Cull (cs_6_0)
// Frustum-culls meshlets on the GPU and appends visible meshlet ids to a buffer
// via an atomic counter, producing the indirect draw / mesh-shader input list.

cbuffer CullCB : register(b0)
{
    float4 gPlanes[6]; // normal.xyz, d  (Left,Right,Bottom,Top,Near,Far)
    uint4  gParams;    // meshletCount, unused, unused, unused
};

ByteAddressBuffer    gMeshlets : register(t0); // per meshlet: center.xyz, radius, id (16 bytes)
RWByteAddressBuffer  gVisible  : register(u0); // appended visible meshlet ids
RWByteAddressBuffer  gCounter  : register(u1); // atomic visible counter at offset 0

[numthreads(64, 1, 1)]
void CSMain(uint3 tid : SV_DispatchThreadID)
{
    if (tid.x >= gParams.x) return;

    const uint base = tid.x * 16u;
    const float4 center = gMeshlets.Load(base);
    const float4 meta = gMeshlets.Load(base + 12u); // x = radius, y = id

    bool inside = true;
    [unroll]
    for (int i = 0; i < 6; ++i)
    {
        const float4 p = gPlanes[i];
        if (dot(p.xyz, center.xyz) + p.w < -meta.x)
        {
            inside = false;
            break;
        }
    }

    if (inside)
    {
        uint idx;
        gCounter.InterlockedAdd(0u, 1u, idx);
        gVisible.Store(idx * 4u, meta.y);
    }
}