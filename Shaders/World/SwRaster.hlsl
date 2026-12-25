// =====================================================================================
// T10.4: software rasterizer for micro-triangles (visibility buffer).
//
// MeshletAS (Meshlet.hlsl) sends the clusters whose triangles project to about 2 px or less
// here instead of to the mesh shader: a list of (instance, meshlet) entries per occlusion
// phase, counted in the meshlet stats buffer ([8] phase 0/1, [9] phase 2, [10] triangles).
//
//   SwRasterCS : one 64-thread group per cluster (indirect, SwArgsCS sizes it). Threads
//                transform one vertex each to pixels; then each triangle (two per thread) walks
//                its pixel bounds with exact integer edge functions (1/16 px, inclusive, so
//                shared edges leave no gap) and does a 64-bit atomic max of
//                (depth << 32 | entry << 7 | triangle) into a width x height buffer.
//                Reversed-Z: the larger depth is the nearer one.
//   SwMergePS  : full-screen; where the 64-bit buffer holds a sample it writes the
//                visibility-buffer id and SV_Depth, so the depth test (GREATER_EQUAL)
//                against the hardware-rasterized depth keeps the nearer surface. It clears
//                the sample it read, so the buffer is zero again for the next phase/frame.
//   SwClearCS  : zeroes the buffer once after it is created.
//
// Sources: Karis et al., SIGGRAPH 2021 Advances in Real-Time Rendering, software raster
// section; Pineda, "A Parallel Algorithm for Polygon Rasterization" (SIGGRAPH 1988).
// =====================================================================================
#include "WorldShared.hlsli"

static const uint kSwRow = 32768;  // groups per dispatch row (SwArgsCS; C++ reads the args)

groupshared float3 s_Pix[64];  // pixel x, y, NDC depth
groupshared int2   s_Fix[64];  // 1/16-pixel fixed point
groupshared int    s_Box[4];   // cluster bounds, 1/16 px: min x, min y, max x, max y

// Tiles: the merge only draws the 8 x 8 pixel tiles that software-rasterized clusters touch.
// Tile buffer: `maskWords` words of one bit per tile (set = listed), then the tile list.
// Draw arguments (drawIndirectSignature): [0] draw id, [1] vertices (6), [2] tiles, [3] [4] 0.

// push: [1] stats UAV, [2] dispatch args UAV, [3] region, [4] capacity per region, [5] draw args UAV
[numthreads(1, 1, 1)]
void SwArgsCS()
{
    RWByteAddressBuffer stats = ResourceDescriptorHeap[PushU(1)];
    RWByteAddressBuffer args  = ResourceDescriptorHeap[PushU(2)];
    RWByteAddressBuffer draw  = ResourceDescriptorHeap[PushU(5)];
    const uint count = min(stats.Load((8 + PushU(3)) * 4), PushU(4));
    args.Store3(0, uint3(min(count, kSwRow), (count + kSwRow - 1) / kSwRow, 1));
    draw.Store4(0, uint4(0, 6, 0, 0));
    draw.Store(16, 0);
}

// push: [1] list (RWByteAddressBuffer: 8 B entries, phase 2 after `capacity`), [2] stats UAV,
//       [3] region (0 = phase 0/1, 1 = phase 2), [4] capacity per region, [5] 64-bit buffer UAV,
//       [6] width, [7] height, [8] tile buffer UAV, [9] tile mask words, [10] draw args UAV.
//       One group per list entry (indirect: SwArgsCS).
[numthreads(64, 1, 1)]
void SwRasterCS(uint gtid : SV_GroupThreadID, uint2 gid : SV_GroupID)
{
    RWByteAddressBuffer list  = ResourceDescriptorHeap[PushU(1)];
    RWByteAddressBuffer stats = ResourceDescriptorHeap[PushU(2)];
    RWByteAddressBuffer vis64 = ResourceDescriptorHeap[PushU(5)];
    StructuredBuffer<Instance> instances = ResourceDescriptorHeap[g_View.instanceSrv];
    StructuredBuffer<Meshlet> meshlets   = ResourceDescriptorHeap[g_View.meshletSrv];

    const uint region = PushU(3), capacity = PushU(4);
    const uint width = PushU(6), height = PushU(7);
    const uint count = min(stats.Load((8 + region) * 4), capacity);
    const float2 size = float2(width, height);

    const uint e = gid.y * kSwRow + gid.x;
    if (e < count)
    {
        const uint entry = region * capacity + e;
        const uint2 im = list.Load2(entry * 8);
        const Meshlet m = meshlets[im.y];
        const Instance inst = instances[im.x];
        const ClusterGeometry geo = OpenCluster(m, inst);
        const uint4 en = uint4(im, m.vertexCount, m.triangleCount);
        if (gtid == 0)
        {
            s_Box[0] = s_Box[1] = 0x7FFFFFFF;
            s_Box[2] = s_Box[3] = -0x7FFFFFFF;
        }
        GroupMemoryBarrierWithGroupSync();
        if (gtid < en.z)
        {
            const Vertex v = ClusterVertex(geo, gtid);
            const float4 clip = mul(float4(TransformVertex(inst, v), 1.0), g_View.viewProj);
            const float3 ndc = clip.xyz / clip.w;  // w > 0: MeshletAS only sends clusters well in front of the camera
            const float2 pix = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5) * size;
            s_Pix[gtid] = float3(pix, ndc.z);
            const int2 fix = int2(round(pix * 16.0));
            s_Fix[gtid] = fix;
            InterlockedMin(s_Box[0], fix.x);
            InterlockedMin(s_Box[1], fix.y);
            InterlockedMax(s_Box[2], fix.x);
            InterlockedMax(s_Box[3], fix.y);
        }
        GroupMemoryBarrierWithGroupSync();

        // List the 8 x 8 tiles under the cluster's pixel bounds (once per tile and phase).
        {
            RWByteAddressBuffer tiles = ResourceDescriptorHeap[PushU(8)];
            const uint maskWords = PushU(9);
            const int px0 = max((s_Box[0] - 8 + 15) >> 4, 0), px1 = min((s_Box[2] - 8) >> 4, int(width) - 1);
            const int py0 = max((s_Box[1] - 8 + 15) >> 4, 0), py1 = min((s_Box[3] - 8) >> 4, int(height) - 1);
            const int tx0 = px0 >> 3, ty0 = py0 >> 3, tw = (px1 >> 3) - tx0 + 1, th = (py1 >> 3) - ty0 + 1;
            const uint tilesX = (width + 7) / 8;
            if (px0 <= px1 && py0 <= py1 && tw * th <= 4096)
            {
                for (uint k = gtid; k < uint(tw * th); k += 64)
                {
                    const uint tile = uint(ty0 + int(k) / tw) * tilesX + uint(tx0 + int(k) % tw);
                    const uint word = (tile >> 5) * 4, bit = 1u << (tile & 31);
                    if ((tiles.Load(word) & bit) != 0) continue;
                    uint old;
                    tiles.InterlockedOr(word, bit, old);
                    if ((old & bit) != 0) continue;
                    RWByteAddressBuffer draw = ResourceDescriptorHeap[PushU(10)];
                    uint slot;
                    draw.InterlockedAdd(8, 1, slot);
                    tiles.Store((maskWords + slot) * 4, tile);
                }
            }
        }

        for (uint t = gtid; t < en.w; t += 64)  // 64 threads: one vertex each, then up to two triangles
        {
            const uint packed = ClusterTriangle(geo, t);
            const uint i0 = packed & 0xFF, i1 = (packed >> 8) & 0xFF, i2 = (packed >> 16) & 0xFF;
            const int2 a = s_Fix[i0], b = s_Fix[i1], c = s_Fix[i2];
            const int2 ab = b - a, bc = c - b, ca = a - c;
            // Pixel space has y down: the hardware's front faces (clockwise on screen) have a positive area.
            const int area = ab.x * (c - a).y - ab.y * (c - a).x;
            const int2 lo = min(a, min(b, c)), hi = max(a, max(b, c));
            // Pixel centres (16 x + 8) inside the bounds; MeshletAS keeps clusters small, so the
            // bounds stay a few pixels and the products below far inside 32 bits.
            const int x0 = max((lo.x - 8 + 15) >> 4, 0), x1 = min((hi.x - 8) >> 4, int(width) - 1);
            const int y0 = max((lo.y - 8 + 15) >> 4, 0), y1 = min((hi.y - 8) >> 4, int(height) - 1);
            if (area > 0 && x1 - x0 < 64 && y1 - y0 < 64)
            {
                const float za = s_Pix[i0].z, zb = s_Pix[i1].z, zc = s_Pix[i2].z;
                const float invArea = 1.0 / float(area);
                const uint payload = (entry << 7) | t;
                for (int y = y0; y <= y1; ++y)
                {
                    for (int x = x0; x <= x1; ++x)
                    {
                        const int2 p = int2(x * 16 + 8, y * 16 + 8);
                        const int w0 = bc.x * (p - b).y - bc.y * (p - b).x;  // weight of a
                        const int w1 = ca.x * (p - c).y - ca.y * (p - c).x;  // weight of b
                        const int w2 = ab.x * (p - a).y - ab.y * (p - a).x;  // weight of c
                        if ((w0 | w1 | w2) < 0) continue;
                        const float z = (float(w0) * za + float(w1) * zb + float(w2) * zc) * invArea;
                        if (z <= 0.0) continue;  // 0 = empty
                        const uint address = (uint(y) * width + uint(x)) * 8;
                        // Most far pixels get many triangles: a plain read rejects the hidden ones without an atomic.
                        if (vis64.Load(address + 4) >= asuint(z)) continue;
                        const uint64_t value = (uint64_t(asuint(z)) << 32) | uint64_t(payload);
                        vis64.InterlockedMax64(address, value);
                    }
                }
            }
        }
    }
}

// Merge, drawn instanced over the listed tiles (6 vertices each).
// push: [1] list, [2] 64-bit buffer UAV, [3] width, [4] height, [5] tile buffer UAV, [6] tile mask words
float4 SwTileVS(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID) : SV_Position
{
    RWByteAddressBuffer tiles = ResourceDescriptorHeap[PushU(5)];
    const uint tile = tiles.Load((PushU(6) + instanceId) * 4);
    if (vertexId == 0) tiles.InterlockedAnd((tile >> 5) * 4, ~(1u << (tile & 31)));  // unlisted for the next phase
    const uint tilesX = (PushU(3) + 7) / 8;
    static const uint2 kCorner[6] = { uint2(0, 0), uint2(1, 0), uint2(0, 1), uint2(1, 0), uint2(1, 1), uint2(0, 1) };
    const float2 pix = float2((uint2(tile % tilesX, tile / tilesX) + kCorner[vertexId]) * 8);
    const float2 uv = min(pix, float2(PushU(3), PushU(4))) / float2(PushU(3), PushU(4));
    return float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
}

struct SwMergeOut
{
    uint2 id    : SV_Target0;
    float depth : SV_Depth;
};

SwMergeOut SwMergePS(float4 position : SV_Position)
{
    RWByteAddressBuffer vis64 = ResourceDescriptorHeap[PushU(2)];
    const uint2 xy = uint2(position.xy);
    const uint address = (xy.y * PushU(3) + xy.x) * 8;
    const uint2 v = vis64.Load2(address);  // .x low word: entry << 7 | triangle, .y high word: depth
    if (v.y == 0u) discard;
    vis64.Store2(address, uint2(0, 0));
    RWByteAddressBuffer list = ResourceDescriptorHeap[PushU(1)];
    const uint2 im = list.Load2((v.x >> 7) * 8);
    SwMergeOut o;
    o.id    = uint2(im.x + 1, (im.y << 7) | (v.x & 127u));
    o.depth = asfloat(v.y);
    return o;
}

// push: [1] 64-bit buffer UAV, [2] width, [3] height, [4] tile buffer UAV, [5] tile mask words
[numthreads(8, 8, 1)]
void SwClearCS(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= PushU(2) || id.y >= PushU(3)) return;
    RWByteAddressBuffer vis64 = ResourceDescriptorHeap[PushU(1)];
    vis64.Store2((id.y * PushU(2) + id.x) * 8, uint2(0, 0));
    const uint i = id.y * PushU(2) + id.x;
    if (i < PushU(5))
    {
        RWByteAddressBuffer tiles = ResourceDescriptorHeap[PushU(4)];
        tiles.Store(i * 4, 0);
    }
}
