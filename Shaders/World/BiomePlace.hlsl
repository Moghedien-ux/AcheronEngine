// =====================================================================================
// T11.3 procedural placement on the large terrain: one dispatch per layer for a 512 m tile.
//
// Density-based placement with ordered patterns (van Muijden, "GPU-Based Run-Time Procedural Placement in Horizon Zero
// Dawn", GDC 2017): a tileable blue-noise stamp of 256 points repeats over the world, every point with a threshold. The
// species of a layer stack their densities at a point; the one whose share holds the threshold gets it. So species of
// one layer cannot overlap, tiles need nothing from their neighbours, and equal input gives equal output.
// The rules always read the same terrain level, so a tile does not change when finer ground streams in.
// Layouts must match Engine/Source/Render/BiomeSystem.cpp.
// =====================================================================================
#include "Terrain.hlsli"

static const uint  kStampPoints = 256u;
static const float kTileSize    = 512.0;    // m: one terrain tile of level 2
static const uint  kMaxSpecies  = 32u;

struct BiomeSpecies         // 80 bytes
{
    float4 ground;          // liking for grass, rock, dirt, snow
    float  density, minScale, maxScale, cosMaxSlope;
    float  minHeight, maxHeight, minMoisture, maxMoisture;
    float  clusterSize, clustering, clearance;  // clearance: m kept free next to roads and clearings
    uint   inWater;         // T16.8: 1 = may stand in rivers and lakes
    uint   layer, id, salt, pad2;
};

struct BiomeJob             // 48 bytes, one per tile and layer
{
    float2 corner;          // of the tile, from the terrain's corner (m)
    float2 base;            // the same in the noise lattice (absolute, modulo 4096 m)
    float  stamp;           // m per side
    uint   layer, species;  // number of species in the list
    uint   salt;
    uint   firstBlocker, blockers;
    uint   slot, capacity;  // place in the output: slot * capacity records, the counter at slot * 4
};

struct BiomeBlocker         // 32 bytes: a piece of road or a clearing (a == b), from the tile's corner
{
    float2 a, b;
    float  halfA, halfB;
    float  water;           // T16.8: 1 = a piece of river or a lake
    float  pad;
};

struct Placed               // 16 bytes
{
    uint  at;               // x | z << 16, 1 / 128 m from the tile's corner
    float height;
    uint  look;             // species 6 | yaw 12 | scale 14
    uint  normal;           // xz, 2 x snorm16
};

// push: [1] jobs SRV  [2] species SRV  [3] stamp SRV (float2, in threshold order)  [4] heights SRV (259^2)  [5] weights SRV (131^2)
//       [6] output UAV  [7] counters UAV  [8] job  [9] blockers SRV
float LoadHeight(StructuredBuffer<float> h, int2 q) { q = clamp(q + 1, 0, 258); return h[q.y * 259 + q.x]; }

float SampleHeight(StructuredBuffer<float> h, float2 q)
{
    const int2 i = int2(floor(q));
    const float2 f = q - float2(i);
    return lerp(lerp(LoadHeight(h, i), LoadHeight(h, i + int2(1, 0)), f.x), lerp(LoadHeight(h, i + int2(0, 1)), LoadHeight(h, i + 1), f.x), f.y);
}

float4 LoadWeights(StructuredBuffer<uint> s, int2 q)
{
    q = clamp(q + 1, 0, 130);
    const uint v = s[q.y * 131 + q.x];
    return float4(v & 255u, (v >> 8) & 255u, (v >> 16) & 255u, v >> 24) * (1.0 / 255.0);
}

uint Mix(uint h) { h = (h ^ (h >> 15)) * 2246822519u; h = (h ^ (h >> 13)) * 3266489917u; return h ^ (h >> 16); }

[numthreads(64, 1, 1)]
void BiomePlaceCS(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    StructuredBuffer<BiomeJob> jobs = ResourceDescriptorHeap[PushU(1)];
    StructuredBuffer<float2> stamp  = ResourceDescriptorHeap[PushU(3)];
    const BiomeJob job = jobs[PushU(8)];
    const uint place = group.z * 64u + lane;

    // Stamps are laid out from the terrain's corner; a point belongs to the tile that holds it.
    const int2 cell = int2(floor(job.corner / job.stamp)) + int2(group.xy);
    const float2 local = (float2(cell) + stamp[place]) * job.stamp - job.corner;
    if (any(local < 0.0) || any(local >= kTileSize)) return;

    StructuredBuffer<float> heights = ResourceDescriptorHeap[PushU(4)];
    StructuredBuffer<uint> weights  = ResourceDescriptorHeap[PushU(5)];
    const float2 q = local * 0.5;           // samples, 2 m apart
    const float h = SampleHeight(heights, q);
    const float2 g = float2(SampleHeight(heights, q + float2(1, 0)) - SampleHeight(heights, q - float2(1, 0)),
                            SampleHeight(heights, q + float2(0, 1)) - SampleHeight(heights, q - float2(0, 1))) * 0.25;
    const float3 n = normalize(float3(-g.x, 1.0, -g.y));
    const float2 sq = q * 0.5;
    const int2 si = int2(floor(sq));
    const float2 sf = sq - float2(si);
    const float4 ground = lerp(lerp(LoadWeights(weights, si), LoadWeights(weights, si + int2(1, 0)), sf.x),
                               lerp(LoadWeights(weights, si + int2(0, 1)), LoadWeights(weights, si + 1), sf.x), sf.y);

    // Moist: hollows (the surroundings 24 m away are higher), flat ground, and broad patches of weather.
    const float around = 0.25 * (SampleHeight(heights, q + float2(12, 0)) + SampleHeight(heights, q - float2(12, 0)) +
                                 SampleHeight(heights, q + float2(0, 12)) + SampleHeight(heights, q - float2(0, 12)));
    const float2 w = job.base + local;
    const float moisture = saturate(0.5 + 0.10 * (around - h) + 0.45 * GroundNoise(w, 512.0, float2(1, 1), 40u).x + 0.2 * GroundNoise(w, 128.0, float2(1, 2), 41u).x - 0.7 * (1.0 - n.y));

    StructuredBuffer<BiomeSpecies> species = ResourceDescriptorHeap[PushU(2)];
    float room = 1e9;       // m to the nearest road or clearing
    float shore = 1e9;      // m to the nearest water
    StructuredBuffer<BiomeBlocker> blockers = ResourceDescriptorHeap[PushU(9)];
    for (uint i = 0; i < job.blockers; ++i)
    {
        const BiomeBlocker b = blockers[job.firstBlocker + i];
        const float2 ab = b.b - b.a, ap = local - b.a;
        const float t = saturate(dot(ap, ab) / max(dot(ab, ab), 1e-6));
        const float away = length(ap - ab * t) - lerp(b.halfA, b.halfB, t);
        if (b.water > 0.0) shore = min(shore, away);
        else room = min(room, away);
    }
    // Every repeat of the stamp starts at another threshold, so a sparse species does not take the same few points each time:
    // that would show as rows from afar.
    const uint first = Mix(uint(cell.x) * 2654435761u + uint(cell.y) * 3266489917u + job.salt * 668265263u);
    const float threshold = (float((place + first) & (kStampPoints - 1u)) + 0.5) / float(kStampPoints);
    float sum = 0.0;
    for (uint k = 0; k < job.species; ++k)
    {
        const BiomeSpecies s = species[k];
        if (s.layer != job.layer) continue;
        float d = s.density * saturate(dot(ground, s.ground));
        d *= smoothstep(s.cosMaxSlope, lerp(s.cosMaxSlope, 1.0, 0.25), n.y);
        d *= saturate((h - s.minHeight) / 30.0 + 0.5) * saturate((s.maxHeight - h) / 30.0 + 0.5);
        d *= saturate((moisture - s.minMoisture) * 8.0 + 0.5) * saturate((s.maxMoisture - moisture) * 8.0 + 0.5);
        if (d <= 0.0) continue;
        // Lattice sizes that divide 4096 m keep the noise seamless.
        const float lattice = exp2(clamp(round(log2(s.clusterSize)), 2.0, 10.0));
        const float grouping = GroundNoise(w, lattice, float2(1, 1), 50u + s.salt).x + 0.4 * GroundNoise(w, lattice * 0.5, float2(1, 2), 90u + s.salt).x;
        d *= lerp(1.0, smoothstep(-0.05, 0.35, grouping), s.clustering);
        sum += d;
        if (threshold >= sum) continue;
        if (min(room, s.inWater != 0u ? 1e9 : shore) < s.clearance) return;

        const uint r = Mix(uint(cell.x) * 374761393u + uint(cell.y) * 668265263u + place * 2654435761u + job.salt);
        const float size = lerp(s.minScale, s.maxScale, float((r >> 12) & 0xFFFu) * (1.0 / 4095.0));
        RWByteAddressBuffer counter = ResourceDescriptorHeap[PushU(7)];
        uint at;
        counter.InterlockedAdd(job.slot * 4, 1u, at);
        if (at >= job.capacity) return;         // the CPU sees the count and reports it
        Placed o;
        const uint2 p = min(uint2(local * 128.0), 65535u);
        o.at     = p.x | (p.y << 16);
        o.height = h;
        o.look   = s.id | ((r & 0xFFFu) << 6) | (uint(clamp(size * 1024.0, 1.0, 16383.0)) << 18);
        const int2 nq = int2(round(n.xz * 32767.0));
        o.normal = (uint(nq.x) & 0xFFFFu) | (uint(nq.y) << 16);
        RWStructuredBuffer<Placed> placed = ResourceDescriptorHeap[PushU(6)];
        placed[job.slot * job.capacity + at] = o;
        return;
    }
}

// push: [1] counters UAV  [2] count
[numthreads(8, 1, 1)]
void BiomeClearCS(uint id : SV_DispatchThreadID)
{
    RWByteAddressBuffer counters = ResourceDescriptorHeap[PushU(1)];
    if (id < PushU(2)) counters.Store(id * 4, 0u);
}
