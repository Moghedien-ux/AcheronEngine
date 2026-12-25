// =====================================================================================
// Clustered light culling: the view frustum is split into screen tiles x exponential depth
// slices; every cluster gets the list of local lights whose bounding sphere touches its
// view-space AABB. The forward shader then walks only its own cluster's list.
// One 64-thread group per cluster: the lights are tested in parallel and compacted in
// groupshared memory, then written to the cluster's fixed-size slot (maxLightsPerCluster).
// push: [1] grid UAV (uint2 first,count)  [2] index list UAV  [3] 1 = put the 4 brightest lights first (T9.2)
// =====================================================================================
#include "WorldShared.hlsli"

float3 ViewPointAt(float2 ndc, float viewZ)
{
    // jitter.zw = (P._11, P._22) of the projection; x_ndc = x_view * P11 / z_view
    return float3(ndc.x / g_View.jitter.z * viewZ, ndc.y / g_View.jitter.w * viewZ, viewZ);
}

static const uint kMaxClusterLights = 128;  // == kMaxLightsPerCluster on the CPU side
groupshared uint gs_Count;
groupshared uint gs_List[kMaxClusterLights];
groupshared float gs_W[kMaxClusterLights];  // T9.2 contact-shadow ranking weights

[numthreads(64, 1, 1)]
void ClusterCS(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
    const uint cluster = gid.x;
    const uint x = cluster % g_View.clusterDimX;
    const uint y = (cluster / g_View.clusterDimX) % g_View.clusterDimY;
    const uint z = cluster / (g_View.clusterDimX * g_View.clusterDimY);

    // Screen-space tile -> NDC rectangle (y down in pixels, up in NDC).
    const float2 pxMin = float2(x, y) * g_View.clusterTileSize;
    const float2 pxMax = min(pxMin + g_View.clusterTileSize, g_View.viewport);
    const float2 ndcMin = float2(pxMin.x * g_View.invViewport.x * 2.0 - 1.0, 1.0 - pxMax.y * g_View.invViewport.y * 2.0);
    const float2 ndcMax = float2(pxMax.x * g_View.invViewport.x * 2.0 - 1.0, 1.0 - pxMin.y * g_View.invViewport.y * 2.0);

    // Exponential slice bounds: s = log(z) * scale + bias  ->  z = exp((s - bias) / scale).
    // Slice 0 extends to the camera (geometry closer than clusterParams.z clamps into it).
    const float zNear = (z == 0) ? 0.001 : exp((float(z) - g_View.clusterParams.y) / g_View.clusterParams.x);
    const float zFar  = (z + 1 == g_View.clusterDimZ) ? 1e7 : exp((float(z + 1) - g_View.clusterParams.y) / g_View.clusterParams.x);

    float3 mn = 1e30, mx = -1e30;
    [unroll]
    for (uint c = 0; c < 8; ++c)
    {
        const float2 ndc = float2((c & 1) ? ndcMax.x : ndcMin.x, (c & 2) ? ndcMax.y : ndcMin.y);
        const float3 p = ViewPointAt(ndc, (c & 4) ? zFar : zNear);
        mn = min(mn, p);
        mx = max(mx, p);
    }

    if (gi == 0) gs_Count = 0;
    GroupMemoryBarrierWithGroupSync();

    StructuredBuffer<Light> lights = ResourceDescriptorHeap[g_View.lightSrv];
    for (uint li = gi; li < g_View.lightCount; li += 64)
    {
        const Light L = lights[li];
        const float3 c = mul(float4(L.position, 1.0), g_View.view).xyz;
        const float3 d = clamp(c, mn, mx) - c;
        if (dot(d, d) <= L.range * L.range)
        {
            uint slot;
            InterlockedAdd(gs_Count, 1, slot);
            if (slot < kMaxClusterLights) gs_List[slot] = li;
        }
    }
    GroupMemoryBarrierWithGroupSync();

    const uint count = min(gs_Count, min(g_View.maxLightsPerCluster, kMaxClusterLights));

    // T9.2: with contact shadows on (push [3] = 1), move the cell's 4 brightest lights to the front of its list, so
    // the resolve marches local-light contact shadows for list positions 0..3 instead of ranking per pixel.
    // Brightness = luminance * window^2 / d^2 at the cell centre (ranking at the cell point closest to each light
    // instead ties every light inside a big cell at the d^2 floor; the centre found 2x the relevant occluders).
    // Light sums do not depend on list order (the order above is already atomic-arbitrary).
    if (PushU(3) != 0u && count > 4u)
    {
        for (uint i = gi; i < count; i += 64)
        {
            const Light L = lights[gs_List[i]];
            const float3 c = mul(float4(L.position, 1.0), g_View.view).xyz;
            const float3 d = (mn + mx) * 0.5 - c;
            const float d2 = max(dot(d, d), 0.01);
            const float w = saturate(1.0 - pow(d2 / (L.range * L.range), 2.0));
            gs_W[i] = dot(L.color, float3(0.2126, 0.7152, 0.0722)) * w * w / d2;
        }
        GroupMemoryBarrierWithGroupSync();
        if (gi == 0)
        {
            for (uint r = 0; r < 4u; ++r)  // partial selection sort: 4 passes over the cell
            {
                uint best = r;
                for (uint j = r + 1; j < count; ++j)
                    if (gs_W[j] > gs_W[best]) best = j;
                const float tw = gs_W[r]; gs_W[r] = gs_W[best]; gs_W[best] = tw;
                const uint tl = gs_List[r]; gs_List[r] = gs_List[best]; gs_List[best] = tl;
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }

    RWStructuredBuffer<uint2> grid = ResourceDescriptorHeap[PushU(1)];
    RWStructuredBuffer<uint> list  = ResourceDescriptorHeap[PushU(2)];
    const uint first = cluster * g_View.maxLightsPerCluster;
    for (uint i = gi; i < count; i += 64) list[first + i] = gs_List[i];
    if (gi == 0) grid[cluster] = uint2(first, count);
}

// =====================================================================================
// T8.4 deferred decals: same clusters, decal bounding spheres. The decal cells live after the
// light cells in the same buffers (grid[clusterCount + c], list slot clusterCount + c), so every
// pass that already reads the light clusters sees the decals too. Indices are gathered into a
// bitmask so each cluster's list stays in the CPU sort order (sortOrder, then entity).
// push: [1] grid UAV  [2] index list UAV  [3] cluster count
// =====================================================================================
static const uint kMaxDecalWords = 32;  // 1024 decals == kMaxDecals on the CPU side
groupshared uint gs_DecalMask[kMaxDecalWords];

[numthreads(64, 1, 1)]
void DecalClusterCS(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
    const uint cluster = gid.x;
    const uint x = cluster % g_View.clusterDimX;
    const uint y = (cluster / g_View.clusterDimX) % g_View.clusterDimY;
    const uint z = cluster / (g_View.clusterDimX * g_View.clusterDimY);
    const float2 pxMin = float2(x, y) * g_View.clusterTileSize;
    const float2 pxMax = min(pxMin + g_View.clusterTileSize, g_View.viewport);
    const float2 ndcMin = float2(pxMin.x * g_View.invViewport.x * 2.0 - 1.0, 1.0 - pxMax.y * g_View.invViewport.y * 2.0);
    const float2 ndcMax = float2(pxMax.x * g_View.invViewport.x * 2.0 - 1.0, 1.0 - pxMin.y * g_View.invViewport.y * 2.0);
    const float zNear = (z == 0) ? 0.001 : exp((float(z) - g_View.clusterParams.y) / g_View.clusterParams.x);
    const float zFar  = (z + 1 == g_View.clusterDimZ) ? 1e7 : exp((float(z + 1) - g_View.clusterParams.y) / g_View.clusterParams.x);
    float3 mn = 1e30, mx = -1e30;
    [unroll]
    for (uint c = 0; c < 8; ++c)
    {
        const float2 ndc = float2((c & 1) ? ndcMax.x : ndcMin.x, (c & 2) ? ndcMax.y : ndcMin.y);
        const float3 p = ViewPointAt(ndc, (c & 4) ? zFar : zNear);
        mn = min(mn, p);
        mx = max(mx, p);
    }

    if (gi < kMaxDecalWords) gs_DecalMask[gi] = 0;
    GroupMemoryBarrierWithGroupSync();

    // cluster AABB centre in world space and the view axes in world space (view is rigid:
    // world = R^T (v - t)), for the separating-axis test on the decal's three box axes
    const float3 cv = (mn + mx) * 0.5, hv = (mx - mn) * 0.5;
    const float3x3 R = (float3x3)g_View.view;
    const float3 cw = mul(R, cv - g_View.view[3].xyz);
    StructuredBuffer<Decal> decals = ResourceDescriptorHeap[g_View.decalSrv];
    const uint decalCount = min(g_View.decalCount, kMaxDecalWords * 32);
    for (uint di = gi; di < decalCount; di += 64)
    {
        const float4 sph = decals[di].sphere;
        const float3 c = mul(float4(sph.xyz, 1.0), g_View.view).xyz;
        const float3 d = clamp(c, mn, mx) - c;
        if (dot(d, d) > sph.w * sph.w) continue;
        // OBB vs AABB on the decal's axes: the sphere is loose for thin boxes (flat splats)
        bool hit = true;
        [unroll]
        for (uint r = 0; r < 3; ++r)
        {
            const float4 row = decals[di].toLocal[r];
            const float3 a = mul(row.xyz, R);  // row . (world direction of view axis j)
            hit = hit && abs(dot(row.xyz, cw) + row.w) <= 0.5 + dot(abs(a), hv);
        }
        if (hit) InterlockedOr(gs_DecalMask[di >> 5], 1u << (di & 31));
    }
    GroupMemoryBarrierWithGroupSync();

    // one thread per mask word emits its bits at its prefix offset (order kept, no serial walk)
    if (gi >= kMaxDecalWords) return;
    RWStructuredBuffer<uint2> grid = ResourceDescriptorHeap[PushU(1)];
    RWStructuredBuffer<uint> list  = ResourceDescriptorHeap[PushU(2)];
    const uint cell  = PushU(3) + cluster;
    const uint first = cell * g_View.maxLightsPerCluster;
    const uint maxCount = g_View.maxLightsPerCluster;
    uint k = 0;
    for (uint w = 0; w < gi; ++w) k += countbits(gs_DecalMask[w]);
    uint bits = gs_DecalMask[gi];
    if (gi == kMaxDecalWords - 1) grid[cell] = uint2(first, min(k + countbits(bits), maxCount));
    while (bits != 0 && k < maxCount)
    {
        const uint b = firstbitlow(bits);
        bits &= bits - 1;
        list[first + k++] = gi * 32 + b;
    }
}
