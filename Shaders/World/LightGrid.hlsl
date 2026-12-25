// =====================================================================================
// T9.7: builds the world-space light grid (layout: ManyLights.hlsli) by scattering lights into the
// cells their range touches: count, allocate, fill. Cost follows the number of light-cell overlaps
// instead of lights x cells, and no cell truncates its list (kLgListCapacity bounds the total).
// push: [1] grid UAV (uint2 first, count)  [2] cursor UAV (uint per cell, last = allocator)  [3] list UAV
// =====================================================================================
#include "ManyLights.hlsli"

void VisitCells(uint li, bool fill)
{
    StructuredBuffer<Light> lights  = ResourceDescriptorHeap[g_View.lightSrv];
    RWStructuredBuffer<uint2> grid  = ResourceDescriptorHeap[PushU(1)];
    RWStructuredBuffer<uint> cursor = ResourceDescriptorHeap[PushU(2)];
    RWStructuredBuffer<uint> list   = ResourceDescriptorHeap[PushU(3)];
    const Light L = lights[li];
    if (IsStrike(L)) return;
    for (uint level = 0; level < kLgLevels; ++level)
    {
        const float cell = LgCell(level);
        const int3 origin = LgOrigin(level);
        const int3 lo = max(int3(floor((L.position - L.range) / cell)) - origin, 0);
        const int3 hi = min(int3(floor((L.position + L.range) / cell)) - origin, kLgDim - 1);
        for (int z = lo.z; z <= hi.z; ++z)
            for (int y = lo.y; y <= hi.y; ++y)
                for (int x = lo.x; x <= hi.x; ++x)
                {
                    const float3 mn = float3(origin + int3(x, y, z)) * cell;
                    const float3 d = clamp(L.position, mn, mn + cell) - L.position;
                    if (dot(d, d) > L.range * L.range) continue;
                    const uint c = LgIndex(level, int3(x, y, z));
                    uint slot;
                    InterlockedAdd(cursor[c], 1, slot);
                    if (fill)
                    {
                        const uint2 g = grid[c];
                        if (slot < g.y) list[g.x + slot] = li;
                    }
                }
    }
}

[numthreads(64, 1, 1)]
void LightGridClearCS(uint3 id : SV_DispatchThreadID)
{
    RWStructuredBuffer<uint> cursor = ResourceDescriptorHeap[PushU(2)];
    if (id.x <= kLgCells) cursor[id.x] = 0;
}

[numthreads(64, 1, 1)]
void LightGridCountCS(uint3 id : SV_DispatchThreadID)
{
    if (id.x < g_View.manyLightCount) VisitCells(id.x, false);
}

[numthreads(64, 1, 1)]
void LightGridAllocCS(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= kLgCells) return;
    RWStructuredBuffer<uint2> grid  = ResourceDescriptorHeap[PushU(1)];
    RWStructuredBuffer<uint> cursor = ResourceDescriptorHeap[PushU(2)];
    const uint count = cursor[id.x];
    uint first = 0;
    if (count > 0) InterlockedAdd(cursor[kLgCells], count, first);
    grid[id.x]   = uint2(first, first < kLgListCapacity ? min(count, kLgListCapacity - first) : 0u);
    cursor[id.x] = 0;
}

[numthreads(64, 1, 1)]
void LightGridFillCS(uint3 id : SV_DispatchThreadID)
{
    if (id.x < g_View.manyLightCount) VisitCells(id.x, true);
}
