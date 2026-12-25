// T26.3: the wind map of the next frame (Air.hlsli). 1024 m around the camera, 4 m a texel; a texel keeps its place in the world, so
// the map of the last frame can be read for motion. xy: what pushes the air (m/s, seen from above), z: gust 0..1, w: swirl.
#include "WorldShared.hlsli"

// push: [1] map UAV  [2, 3] way of the gusts
[numthreads(8, 8, 1)]
void AirMapCS(uint2 id : SV_DispatchThreadID)
{
    RWTexture2D<float4> map = ResourceDescriptorHeap[PushU(1)];
    float2 rel = (float2(id) + 0.5) * kAirTexel - g_View.worldTile.xz - g_View.cameraPos.xz;
    rel -= kAirMapSize * round(rel / kAirMapSize);
    const float2 p = g_View.cameraPos.xz + rel, at = p + g_View.worldTile.xz;
    const float2 way = float2(PushF(2), PushF(3));
    float2 push = 0.0;
    if (g_View.airCount.x > 0u)
    {
        StructuredBuffer<AirPush> pushes = ResourceDescriptorHeap[g_View.air.z];
        for (uint i = 0u; i < g_View.airCount.x; ++i)
        {
            const AirPush a = pushes[i];
            push += AirPushAt(a, float3(p.x, a.center.y, p.y)).xz;  // plants stand where it blows, whatever their height
        }
    }
    map[id] = float4(push, AirGust(at, way), AirSwirl(at, way));
}

// Self-test: the same places as the processor (Render/AirSystem.cpp).
struct AirTestPlace { float3 p; float pad; };
// push: [1] places SRV  [2] result UAV  [3] pushes SRV  [4] pushes  [5..7] wind  [8, 9] way  [11] places
[numthreads(64, 1, 1)]
void AirTestCS(uint id : SV_DispatchThreadID)
{
    if (id >= PushU(11)) return;
    StructuredBuffer<AirTestPlace> places = ResourceDescriptorHeap[PushU(1)];
    RWStructuredBuffer<float4> result = ResourceDescriptorHeap[PushU(2)];
    StructuredBuffer<AirPush> pushes = ResourceDescriptorHeap[PushU(3)];
    float3 v = AirWind(places[id].p, 0.0, float3(PushF(5), PushF(6), PushF(7)), float2(PushF(8), PushF(9)));
    for (uint i = 0u; i < PushU(4); ++i) v += AirPushAt(pushes[i], places[id].p);
    result[id] = float4(v, 0.0);
}
