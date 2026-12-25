// =====================================================================================
// T13.3 fur: culling, compute line raster into the visibility buffer, and the density volume for its shadow on itself.
//
//   FurArgsCS     : [phase 0] zero the counters, [phase 1] groups for the raster from the number of strands
//   FurCullCS     : a group per chunk of 64 strands; frustum, facing, Hi-Z and the distance rule; appends strand ids
//   FurRasterCS   : a thread per strand; walks its curve in line pieces and does a 64-bit atomic max of
//                   (depth << 32 | payload) per pixel whose centre the strand covers. The projection is jittered, so
//                   strands thinner than a pixel are sampled right and the temporal pass averages them.
//   FurMergePS    : writes visibility and depth where strands are nearest, and clears the 64-bit buffer behind itself
//   FurDensityCS  : an eighth of the strands leave their length in the voxels they pass
//   FurVolumeCS   : sums -> side area per volume
//   FurZeroCS     : zeroes a buffer
//
// Compute rasterization of strands: Tafuri (SIGGRAPH 2019 Advances). 64-bit visibility: Karis et al. (SIGGRAPH 2021 Advances).
// =====================================================================================
#include "Fur.hlsli"
#include "Occlusion.hlsli"

// push: [1] args UAV  [2] phase. args: [0..2] raster groups, [3] strands, [4] capacity
[numthreads(1, 1, 1)]
void FurArgsCS()
{
    RWByteAddressBuffer args = ResourceDescriptorHeap[PushU(1)];
    if (PushU(2) == 0u) { args.Store4(0, uint4(0, 1, 1, 0)); return; }
    const uint n = min(args.Load(12), PushU(3));
    args.Store4(0, uint4((n + 63u) / 64u, 1, 1, n));
}

// push: [1] fur index  [2] list UAV  [3] args UAV  [4] capacity  [5] hzb SRV or ~0  [6] hzb mips
[numthreads(64, 1, 1)]
void FurCullCS(uint gid : SV_GroupID, uint lane : SV_GroupThreadID)
{
    const FurView f = LoadFur(PushU(1));
    StructuredBuffer<Instance> instances = ResourceDescriptorHeap[g_View.instanceSrv];
    StructuredBuffer<FurStrand> strands  = ResourceDescriptorHeap[f.strands];
    const Instance inst = instances[f.instance];
    const uint strand = gid * kFurChunk + lane;
    bool alive = strand < f.count;
    if (alive)
    {
        const FurStrand s = strands[strand];
        const FurRoot r = MakeFurRoot(f, inst, s);
        const float3 toCam = g_View.cameraPos.xyz - r.position;
        const float dist = length(toCam);
        const float share = FurShare(f, dist * f.pixel);
        const float len = float(s.shape >> 20) / 4095.0 * kFurMaxLength * f.lengthScale;
        alive = float(lane) + FurHash(gid + 77u) < share * float(kFurChunk);
        // Fur that lies on the far side is behind the body; what stands out over the edge stays.
        alive = alive && dot(r.normal, toCam) > -0.60 * dist;
        const float3 v = mul(float4(r.position, 1.0), g_View.view).xyz;
        const float margin = len * 1.3;
        alive = alive && v.z > g_View.cameraForward.w - margin;
        alive = alive && all(abs(v.xy * g_View.jitter.zw) <= max(v.z, 0.0) * 1.01 + margin * g_View.jitter.zw + 0.02 * g_View.cameraForward.w);
        if (alive && PushU(5) != kInvalidIndex)
        {
            Texture2D<float> hzb = ResourceDescriptorHeap[PushU(5)];
            alive = !SphereOccluded(r.position + r.normal * (0.35 * len), len, hzb, PushU(6));
        }
    }
    const uint n = WaveActiveCountBits(alive), at = WavePrefixCountBits(alive);
    uint base = 0u;
    if (n == 0u) return;
    RWByteAddressBuffer args = ResourceDescriptorHeap[PushU(3)];
    if (WaveIsFirstLane()) args.InterlockedAdd(12, n, base);
    base = WaveReadLaneFirst(base);
    if (!alive || base + at >= PushU(4)) return;
    RWStructuredBuffer<uint> list = ResourceDescriptorHeap[PushU(2)];
    list[base + at] = f.first + strand;
}

// push: [1] list SRV  [2] args SRV (raw)  [3] 64-bit buffer UAV  [4] depth SRV  [5] width  [6] height  [7] FurDrawn UAV
[numthreads(64, 1, 1)]
void FurRasterCS(uint id : SV_DispatchThreadID)
{
    ByteAddressBuffer args = ResourceDescriptorHeap[PushU(2)];
    if (id >= args.Load(12)) return;
    StructuredBuffer<uint> list = ResourceDescriptorHeap[PushU(1)];
    uint strand, fur;
    const FurView f = FurOfStrand(list[id], strand, fur);
    StructuredBuffer<Instance> instances = ResourceDescriptorHeap[g_View.instanceSrv];
    StructuredBuffer<FurStrand> strands  = ResourceDescriptorHeap[f.strands];
    const FurStrand s = strands[strand];
    const Instance inst = instances[f.instance];
    const FurRoot root = MakeFurRoot(f, inst, s);
    FurCurve c, bent;
    if (!MakeFurCurves(f, s, root, strand, c, bent)) return;
    RWStructuredBuffer<FurDrawn> drawn = ResourceDescriptorHeap[PushU(7)];
    drawn[id] = PackFurDrawn(c, bent, FurRootBefore(f, inst, s) - root.position, s, strand);
    const uint name = (fur << 26) | (id << 7);

    RWByteAddressBuffer vis64 = ResourceDescriptorHeap[PushU(3)];
    Texture2D<float> depth    = ResourceDescriptorHeap[PushU(4)];
    const int2 size = int2(PushU(5), PushU(6));
    const float focal = 0.5 * float(size.y) * g_View.jitter.w;     // pixels per metre at 1 m
    const float4 h0 = mul(float4(c.p0, 1.0), g_View.viewProj), h1 = mul(float4(c.p1, 1.0), g_View.viewProj), h2 = mul(float4(c.p2, 1.0), g_View.viewProj);
    if (min(h0.w, min(h1.w, h2.w)) <= g_View.cameraForward.w) return;
    const float2 half2 = float2(0.5, -0.5) * float2(size), mid = 0.5 * float2(size);
    const float2 s0 = h0.xy / h0.w * half2 + mid, s1 = h1.xy / h1.w * half2 + mid, s2 = h2.xy / h2.w * half2 + mid;
    // The bend decides how many line pieces a strand needs (error of a chord = |p0 - 2 p1 + p2| / (4 n^2)): within a third of a pixel.
    const float bend = length(s0 - 2.0 * s1 + s2);
    const uint pieces = clamp(uint(ceil(sqrt(bend * 0.75))), 1u, 16u);

    float3 a = float3(s0, h0.z / h0.w);
    float ra = FurWidth(c, 0.0) * focal / h0.w;
    [loop] for (uint i = 1u; i <= pieces; ++i)
    {
        const float t0 = float(i - 1u) / float(pieces), t1 = float(i) / float(pieces);
        const float4 h = mul(float4(FurAt(c, t1), 1.0), g_View.viewProj);
        const float3 b = float3(h.xy / h.w * half2 + mid, h.z / h.w);
        const float rb = FurWidth(c, t1) * focal / h.w;
        const float2 d = b.xy - a.xy;
        const bool steep = abs(d.y) > abs(d.x);
        const float2 p = steep ? a.yx : a.xy, e = steep ? d.yx : d;      // walks along x of p
        const float major = abs(e.x);
        if (major > 1e-4)
        {
            const float slope = e.y / e.x, stretch = sqrt(1.0 + slope * slope);
            const float lo = min(p.x, p.x + e.x), hi = max(p.x, p.x + e.x);
            const int limit = (steep ? size.y : size.x) - 1, other = (steep ? size.x : size.y) - 1;
            const int first = max(int(ceil(lo - 0.5)), 0), last = min(int(ceil(hi - 0.5)) - 1, limit);   // centres in [lo, hi)
            [loop] for (int x = first; x <= min(last, first + 1023); ++x)
            {
                const float t = (float(x) + 0.5 - p.x) / e.x, y = p.y + slope * (float(x) + 0.5 - p.x);
                const float r = lerp(ra, rb, t) * stretch, z = lerp(a.z, b.z, t);
                const int y0 = max(int(ceil(y - r - 0.5)), 0), y1 = min(int(ceil(y + r - 0.5)) - 1, other);
                [loop] for (int q = y0; q <= min(y1, y0 + 31); ++q)
                {
                    const int2 xy = steep ? int2(q, x) : int2(x, q);
                    if (z <= depth[xy]) continue;
                    const uint address = (uint(xy.y) * uint(size.x) + uint(xy.x)) * 8u;
                    if (vis64.Load(address + 4u) >= asuint(z)) continue;
                    const uint payload = 0x80000000u | name | min(uint(lerp(t0, t1, t) * 128.0), 127u);
                    vis64.InterlockedMax64(address, (uint64_t(asuint(z)) << 32) | uint64_t(payload));
                }
            }
        }
        a = b;
        ra = rb;
    }
}

float4 FurMergeVS(uint vertexId : SV_VertexID) : SV_Position
{
    const float2 uv = float2((vertexId << 1) & 2u, vertexId & 2u);
    return float4(uv * 2.0 - 1.0, 0.0, 1.0);
}

struct FurMergeOut { uint2 id : SV_Target0; float depth : SV_Depth; };

// push: [1] 64-bit buffer UAV  [2] width
FurMergeOut FurMergePS(float4 position : SV_Position)
{
    RWByteAddressBuffer vis64 = ResourceDescriptorHeap[PushU(1)];
    const uint2 xy = uint2(position.xy);
    const uint address = (xy.y * PushU(2) + xy.x) * 8u;
    const uint2 v = vis64.Load2(address);
    if (v.y == 0u) discard;
    vis64.Store2(address, uint2(0, 0));
    FurMergeOut o;
    o.id    = uint2(kFurVis, v.x);
    o.depth = asfloat(v.y);
    return o;
}

// ---- density volume ---------------------------------------------------------------------------------
static const uint kFurSplatRanks = 8u, kFurSplatSteps = 6u;

uint FurVoxel(uint3 v) { return ((v.z * kFurVolume + v.y) * kFurVolume + v.x) * 4u; }

// push: [1] fur index  [2] sums UAV (raw)
[numthreads(64, 1, 1)]
void FurDensityCS(uint id : SV_DispatchThreadID)
{
    FurView f = LoadFur(PushU(1));
    const uint strand = id / kFurSplatRanks * kFurChunk + id % kFurSplatRanks;
    if (strand >= f.count) return;
    StructuredBuffer<Instance> instances = ResourceDescriptorHeap[g_View.instanceSrv];
    StructuredBuffer<FurStrand> strands  = ResourceDescriptorHeap[f.strands];
    const FurStrand s = strands[strand];
    f.pixel = 0.0;                      // all of them, at their real width: the volume does not depend on the camera
    const float grows = f.density;
    f.density = 1.0;
    FurCurve c;
    if (!MakeFurCurve(f, s, MakeFurRoot(f, instances[f.instance], s), strand, c)) return;
    RWByteAddressBuffer sums = ResourceDescriptorHeap[PushU(2)];
    const float len = length(c.p1 - c.p0) + length(c.p2 - c.p1);
    const float share = len * grows * (float(kFurChunk) / float(kFurSplatRanks)) / float(kFurSplatSteps);
    [loop] for (uint i = 0; i < kFurSplatSteps; ++i)
    {
        const float t = (float(i) + FurHash(strand * 7u + i)) / float(kFurSplatSteps);
        const float3 q = (FurAt(c, t) - f.volumeLow) / f.volumeSize * float(kFurVolume);
        if (any(q < 0.0) || any(q >= float(kFurVolume))) continue;
        sums.InterlockedAdd(FurVoxel(uint3(q)), uint(share * (1.0 - 0.5 * t * t) * kFurDensityUnit + 0.5));
    }
}

// push: [1] fur index  [2] sums UAV (raw)  [3] volume UAV
[numthreads(8, 8, 8)]
void FurVolumeCS(uint3 id : SV_DispatchThreadID)
{
    const FurView f = LoadFur(PushU(1));
    RWByteAddressBuffer sums = ResourceDescriptorHeap[PushU(2)];
    RWTexture3D<float> volume = ResourceDescriptorHeap[PushU(3)];
    const float3 voxel = f.volumeSize / float(kFurVolume);
    volume[id] = float(sums.Load(FurVoxel(id))) * (f.width / kFurDensityUnit / (voxel.x * voxel.y * voxel.z));
}

// push: [1] buffer UAV (raw)  [2] bytes per row  [3] rows: zeroes rows * row bytes
[numthreads(64, 1, 1)]
void FurZeroCS(uint2 id : SV_DispatchThreadID)
{
    RWByteAddressBuffer b = ResourceDescriptorHeap[PushU(1)];
    const uint at = (id.y * PushU(2) + id.x * 16u);
    if (id.x * 16u < PushU(2) && id.y < PushU(3)) b.Store4(at, uint4(0, 0, 0, 0));
}
