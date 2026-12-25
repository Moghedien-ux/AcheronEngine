// =====================================================================================
// T11.2 runtime virtual texture - filling it (see TerrainVt.hlsli for the lookup).
//   VtLayerCS, VtLayerMipCS   20 ground layers of 2 x 2 m, made once: 16 for the ground, 4 for roads
//   VtBakeCS                  pages: blends the layers, then roads and decals; writes both mips
//   VtClearCS                 empties the list of wanted pages
// The layers repeat every 2 m; the bake hides that with by-example noise on a triangle grid (Heitz & Neyret 2018,
// "High-Performance By-Example Noise using a Histogram-Preserving Blending Operator"; Mikkelsen 2022, "Practical
// Real-Time Hex-Tiling"), here with weights that follow the relief instead of a histogram transform.
// =====================================================================================
#include "Terrain.hlsli"
#include "TerrainVt.hlsli"
#include "HexTiling.hlsli"

static const uint  kLayerSide  = 512u;
static const uint  kLayerCount = 20u;
static const float kLayerSize  = 2.0;      // m
static const float kLayerRelief = 0.08;    // m: height 1
static const float kLayerSlope = 2.0;      // slopes are stored in -2 .. 2

// ---- making the layers --------------------------------------------------------------------
uint HashCell(int2 c, int cells, uint salt)
{
    const uint2 q = uint2((c % cells + cells) % cells);
    uint h = q.x * 374761393u + q.y * 668265263u + salt * 2246822519u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}
float2 Hash2(int2 c, int cells, uint salt) { const uint h = HashCell(c, cells, salt); return float2(h & 0xFFFFu, h >> 16) * (1.0 / 65535.0); }

float PeriodicNoise(float2 uv, int cells, uint salt)   // about -1 .. 1
{
    const float2 c = uv * float(cells), i = floor(c), f = c - i;
    const float2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    float v[4];
    for (uint k = 0; k < 4; ++k)
    {
        const float2 o = float2(k & 1u, k >> 1u);
        v[k] = dot(Hash2(int2(i + o), cells, salt) * 2.0 - 1.0, f - o);
    }
    return 1.8 * lerp(lerp(v[0], v[1], u.x), lerp(v[2], v[3], u.x), u.y);
}

float Fbm(float2 uv, int cells, uint octaves, uint salt)
{
    float sum = 0.0, a = 0.5;
    for (uint i = 0; i < octaves; ++i, cells *= 2, a *= 0.5) sum += a * PeriodicNoise(uv, cells, salt + i);
    return sum;
}

float3 Cells(float2 uv, int cells, float jitter, uint salt)   // nearest, second nearest (in cells), id
{
    const float2 c = uv * float(cells), i = floor(c), f = c - i;
    float3 o = float3(8, 8, 0);
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
        {
            const float2 h = Hash2(int2(i) + int2(x, y), cells, salt);
            const float d = length(float2(x, y) + 0.5 + (h - 0.5) * jitter - f);
            if (d < o.x) o = float3(d, o.x, frac(h.x * 57.0 + h.y * 113.0));
            else o.y = min(o.y, d);
        }
    return o;
}

float Stone(float3 c, float size) { const float d = saturate(1.0 - c.x / size); return sqrt(d * (2.0 - d)); }  // a dome

struct LayerTexel { float h; float3 albedo; float roughness; };   // h in m

LayerTexel MakeLayer(uint layer, float2 uv)
{
    const uint s = layer * 16u + 1u;
    LayerTexel o;
    o.h = 0.0;
    o.albedo = 0.2;
    o.roughness = 0.9;
    const float2 warp = float2(Fbm(uv, 6, 3, s + 9u), Fbm(uv, 6, 3, s + 12u));
    if (layer <= 2u)                                         // grass: lush, dry; moss
    {
        const float3 tuft = Cells(uv + 0.03 * warp, layer == 2u ? 26 : 15, 0.95, s);
        const float blades = 0.5 + 0.5 * PeriodicNoise(uv + 0.012 * float2(PeriodicNoise(uv, 48, s + 1u), PeriodicNoise(uv, 48, s + 2u)), 170, s + 3u);
        const float body = saturate(1.0 - tuft.x), broad = 0.5 + Fbm(uv, 3, 3, s + 4u);
        o.h = layer == 2u ? 0.016 * body + 0.004 * blades : 0.034 * body * (0.6 + 0.4 * tuft.z) + 0.018 * blades;
        const float t = saturate(0.10 + 0.45 * body + 0.50 * (blades - 0.3) + 0.25 * (tuft.z - 0.5));
        if (layer == 0u)      o.albedo = lerp(float3(0.050, 0.068, 0.020), float3(0.170, 0.198, 0.066), t) * (0.85 + 0.3 * broad);
        else if (layer == 1u) o.albedo = lerp(float3(0.082, 0.074, 0.032), float3(0.262, 0.236, 0.112), t) * (0.85 + 0.3 * broad);
        else                  o.albedo = lerp(float3(0.040, 0.055, 0.014), float3(0.135, 0.165, 0.040), t) * (0.85 + 0.3 * broad);
        o.roughness = 0.95;
    }
    else if (layer == 3u)                                    // leaf litter
    {
        const float3 a = Cells(uv + 0.02 * warp, 22, 1.0, s), b = Cells(uv + 0.02 * warp, 34, 1.0, s + 1u);
        const float2 leaf = a.x < 0.42 ? float2(a.z, 1.0 - a.x) : float2(b.z, 0.5 - 0.5 * b.x);
        o.h = 0.010 * leaf.y + 0.010 * leaf.x + 0.008 * (0.5 + Fbm(uv, 8, 3, s + 2u));
        o.albedo = lerp(lerp(float3(0.082, 0.060, 0.036), float3(0.212, 0.156, 0.086), leaf.x), float3(0.130, 0.115, 0.045), saturate(leaf.x * 6.0 - 4.8)) * (0.55 + 0.6 * leaf.y);
        o.roughness = 0.85;
    }
    else if (layer == 4u || layer == 7u)                     // cracked rock, bare or with lichen
    {
        const float3 big = Cells(uv + 0.06 * warp, 3, 0.9, s), small = Cells(uv + 0.03 * warp, 11, 0.9, s + 1u);
        const float crack = smoothstep(0.0, 0.07, big.y - big.x), chip = smoothstep(0.0, 0.12, small.y - small.x);
        const float rough = Fbm(uv, 8, 6, s + 2u), grain = PeriodicNoise(uv, 128, s + 8u);
        o.h = 0.030 * crack * (0.7 + 0.6 * big.z) + 0.008 * chip * crack + 0.026 * (0.5 + rough) + 0.0015 * grain;
        o.albedo = lerp(float3(0.190, 0.175, 0.160), float3(0.365, 0.338, 0.300), saturate(0.5 + 0.7 * rough + 0.18 * (big.z - 0.5) + 0.10 * grain)) * lerp(0.45, 1.0, crack) * lerp(0.8, 1.0, chip);
        o.roughness = 0.80;
        if (layer == 7u)
        {
            const float patch = smoothstep(0.05, 0.22, Fbm(uv, 5, 5, s + 5u) + 0.05 * grain);
            o.albedo = lerp(o.albedo, lerp(float3(0.200, 0.205, 0.120), float3(0.330, 0.325, 0.215), 0.5 + 0.5 * grain), 0.75 * patch);
            o.h += 0.002 * patch;
            o.roughness = lerp(0.80, 0.93, patch);
        }
    }
    else if (layer == 5u)                                    // layered cliff: ledges across v
    {
        const float y = uv.y * 9.0 + 1.1 * Fbm(uv, 3, 4, s + 3u), i = floor(y), f = y - i;
        const float bed = Hash2(int2(int(i), 0), 9, s).x, next = Hash2(int2(int(i) + 1, 0), 9, s).x;
        const float step = smoothstep(0.80, 1.0, f), joints = smoothstep(0.0, 0.06, Cells(uv + 0.05 * warp, 6, 0.9, s + 1u).y - Cells(uv + 0.05 * warp, 6, 0.9, s + 1u).x);
        const float rough = Fbm(uv, 8, 5, s + 6u);
        o.h = 0.045 * lerp(bed, next, step) + 0.014 * (0.5 + rough) + 0.008 * joints;
        o.albedo = lerp(float3(0.200, 0.182, 0.160), float3(0.355, 0.318, 0.270), saturate(lerp(bed, next, step) * 0.8 + 0.1 + 0.5 * rough)) * lerp(0.62, 1.0, joints) * (1.0 - 0.3 * smoothstep(0.62, 0.82, f) * (1.0 - step));
        o.roughness = 0.82;
    }
    else if (layer == 6u || layer == 9u || layer == 17u)     // stones: scree, pebbles in dirt, gravel
    {
        const int n = layer == 6u ? 9 : layer == 9u ? 21 : 34;
        const float keep = layer == 9u ? 0.42 : 1.0;
        const float3 a = Cells(uv + 0.012 * warp, n, 0.8, s), b = Cells(uv + 0.012 * warp, n * 2 + 1, 0.8, s + 1u);
        const float sa = a.z < keep ? Stone(a, 0.36 + 0.22 * frac(a.z * 7.0)) : 0.0, sb = b.z < keep * 1.2 ? Stone(b, 0.40) : 0.0;
        const float soil = 0.5 + Fbm(uv, 16, 5, s + 2u), size = 1.0 / float(n);
        const float ha = sa * size * 0.55, hb = sb * size * 0.26, stone = max(ha, hb);
        o.h = 0.012 * soil + stone;
        const float id = ha >= hb ? a.z / keep : b.z / keep;
        const float3 rock = lerp(float3(0.170, 0.158, 0.146), float3(0.375, 0.345, 0.305), frac(id * 3.7)) * (0.9 + 0.35 * (soil - 0.5));
        const float3 earth = lerp(float3(0.120, 0.082, 0.052), float3(0.255, 0.182, 0.112), soil) * (layer == 6u ? 0.75 : 1.0);
        o.albedo = lerp(earth, rock, smoothstep(0.0, 0.25, max(sa, sb)));
        o.roughness = lerp(0.95, 0.80, saturate(4.0 * max(sa, sb)));
    }
    else if (layer == 8u || layer == 16u)                    // soil; the packed soil of a track
    {
        const float crumb = Fbm(uv, 24, 5, s), broad = Fbm(uv, 4, 4, s + 5u);
        const float3 c = Cells(uv, 46, 0.9, s + 6u);
        const float grit = c.z > 0.8 ? Stone(c, 0.38) : 0.0;
        const float flat = layer == 16u ? 0.35 : 1.0;
        o.h = flat * (0.020 * (0.5 + crumb) + 0.018 * (0.5 + broad)) + 0.004 * grit;
        o.albedo = lerp(float3(0.128, 0.086, 0.052), float3(0.262, 0.186, 0.116), saturate(0.5 + 0.9 * crumb + 0.5 * broad)) * (layer == 16u ? 1.12 : 1.0) * (1.0 + 0.35 * grit);
        o.roughness = 0.94;
    }
    else if (layer == 10u)                                   // mud
    {
        const float broad = Fbm(uv, 4, 4, s), fine = Fbm(uv, 24, 3, s + 5u);
        o.h = 0.016 * (0.5 + broad) + 0.003 * fine;
        const float wet = smoothstep(0.10, -0.15, broad);
        o.albedo = lerp(float3(0.185, 0.132, 0.084), float3(0.092, 0.064, 0.041), wet) * (1.0 + 0.3 * fine);
        o.roughness = lerp(0.80, 0.42, wet);
    }
    else if (layer == 11u)                                   // sand
    {
        const float phase = uv.y * 17.0 + 1.4 * Fbm(uv, 3, 3, s), wave = abs(frac(phase) * 2.0 - 1.0);
        const float grain = PeriodicNoise(uv, 230, s + 4u);
        o.h = 0.009 * wave * wave * (3.0 - 2.0 * wave) + 0.006 * (0.5 + Fbm(uv, 5, 3, s + 5u)) + 0.0006 * grain;
        o.albedo = lerp(float3(0.225, 0.172, 0.112), float3(0.325, 0.255, 0.170), saturate(0.35 + 0.4 * wave + 0.25 * grain));
        o.roughness = 0.90;
    }
    else if (layer <= 15u)                                   // snow: fresh, wind-packed, icy, with grit
    {
        const float soft = Fbm(uv, 4, 4, s), grain = PeriodicNoise(uv, 200, s + 5u);
        o.albedo = float3(0.855, 0.885, 0.925) * (1.0 + 0.03 * grain + 0.04 * soft);
        o.h = 0.020 * (0.5 + soft) + 0.0008 * grain;
        o.roughness = 0.62;
        if (layer == 13u)
        {
            const float ridge = 1.0 - abs(frac(uv.x * 5.0 + 1.6 * Fbm(uv, 3, 4, s + 6u)) * 2.0 - 1.0);
            o.h = 0.030 * ridge * ridge + 0.006 * (0.5 + soft);
            o.albedo *= lerp(0.93, 1.0, ridge);
            o.roughness = 0.55;
        }
        else if (layer == 14u)
        {
            const float3 plate = Cells(uv + 0.04 * warp, 7, 0.9, s + 7u);
            const float edge = smoothstep(0.0, 0.05, plate.y - plate.x);
            o.h = 0.010 * edge + 0.008 * plate.z;
            o.albedo = lerp(float3(0.62, 0.72, 0.80), float3(0.80, 0.86, 0.91), plate.z) * lerp(0.85, 1.0, edge);
            o.roughness = 0.32;
        }
        else if (layer == 15u)
        {
            const float3 c = Cells(uv + 0.012 * warp, 23, 0.85, s + 7u);
            const float stone = c.z < 0.22 ? Stone(c, 0.38) : 0.0;
            o.h += 0.014 * stone;
            o.albedo = lerp(o.albedo, float3(0.27, 0.25, 0.225), smoothstep(0.1, 0.4, stone));
            o.roughness = lerp(0.62, 0.82, saturate(4.0 * stone));
        }
    }
    else if (layer == 18u)                                   // cobbles
    {
        const float3 c = Cells(uv, 13, 0.42, s);
        const float gap = c.y - c.x, stone = smoothstep(0.03, 0.30, gap), grain = Fbm(uv, 32, 4, s + 2u);
        o.h = 0.026 * stone + 0.006 * c.z * stone + 0.003 * (0.5 + grain);
        o.albedo = lerp(float3(0.095, 0.072, 0.050), lerp(float3(0.165, 0.158, 0.152), float3(0.305, 0.285, 0.262), c.z) * (1.0 + 0.35 * grain), smoothstep(0.04, 0.14, gap));
        o.roughness = lerp(0.95, 0.66, stone);
    }
    else                                                     // asphalt
    {
        const float3 c = Cells(uv, 110, 0.9, s);
        const float stone = Stone(c, 0.55), wear = 0.5 + Fbm(uv, 3, 4, s + 1u);
        o.h = 0.003 * stone + 0.003 * wear;
        o.albedo = lerp(float3(0.040, 0.040, 0.042), float3(0.115, 0.112, 0.108), stone * c.z) * (0.8 + 0.4 * wear);
        o.roughness = 0.86;
    }
    return o;
}

// push: [1] colour + height UAV  [2] slope + roughness + occlusion UAV
[numthreads(8, 8, 1)]
void VtLayerCS(uint3 id : SV_DispatchThreadID)
{
    RWTexture2DArray<unorm float4> colour = ResourceDescriptorHeap[PushU(1)];
    RWTexture2DArray<unorm float4> relief = ResourceDescriptorHeap[PushU(2)];
    const float2 uv = (float2(id.xy) + 0.5) / float(kLayerSide);
    const float e = 1.0 / float(kLayerSide), step = 2.0 * kLayerSize * e;
    // The texel itself, its four neighbours for the slope, then the surroundings at two distances: how far they rise above it is its
    // occlusion. One call in a loop: written out eleven times, this shader kept the graphics driver busy for 14 s at a first start (T16.6).
    LayerTexel t = (LayerTexel)0;
    float2 slope = 0.0;
    float around = 0.0;
    [loop] for (uint i = 0; i < 11; ++i)
    {
        float2 to = 0.0;
        const uint k = i - 5u;
        const float r = k < 3u ? 0.012 : 0.035;
        if (i >= 5u)
        {
            float2 d;
            sincos(float(k) * 2.0943951 + (k < 3u ? 0.0 : 1.0471976), d.x, d.y);
            to = d * r / kLayerSize;
        }
        else if (i > 0u) to = (i < 3u ? float2(e, 0) : float2(0, e)) * ((i & 1u) != 0u ? -1.0 : 1.0);
        const LayerTexel at = MakeLayer(id.z, uv + to);
        if (i == 0u) t = at;
        else if (i < 5u) slope += (i < 3u ? float2(at.h, 0) : float2(0, at.h)) * ((i & 1u) != 0u ? -1.0 : 1.0);
        else around += max(at.h - t.h, 0.0) / r;
    }
    slope /= step;
    colour[id] = float4(sqrt(saturate(t.albedo)), saturate(t.h / kLayerRelief));
    relief[id] = float4(slope / kLayerSlope * 0.5 + 0.5, t.roughness, saturate(1.0 - 0.22 * around));
}

// Detail that the next mip cannot show as a slope makes it rougher.
float WidenRoughness(float roughness, float2 mean, float meanSquare)
{
    const float variance = max(meanSquare - dot(mean, mean), 0.0), a = roughness * roughness;
    return sqrt(sqrt(saturate(a * a + min(variance, 0.18))));
}

// push: [1] [2] source mip UAVs  [3] [4] target mip UAVs
[numthreads(8, 8, 1)]
void VtLayerMipCS(uint3 id : SV_DispatchThreadID)
{
    RWTexture2DArray<unorm float4> colour = ResourceDescriptorHeap[PushU(1)], relief = ResourceDescriptorHeap[PushU(2)];
    RWTexture2DArray<unorm float4> colourOut = ResourceDescriptorHeap[PushU(3)], reliefOut = ResourceDescriptorHeap[PushU(4)];
    float4 c = 0.0, r = 0.0;
    float square = 0.0;
    for (uint k = 0; k < 4; ++k)
    {
        const uint3 at = uint3(id.xy * 2u + uint2(k & 1u, k >> 1u), id.z);
        float4 a = colour[at], b = relief[at];
        a.rgb *= a.rgb;
        b.xy = (b.xy * 2.0 - 1.0) * kLayerSlope;
        c += 0.25 * a;
        r += 0.25 * b;
        square += 0.25 * dot(b.xy, b.xy);
    }
    colourOut[id] = float4(sqrt(c.rgb), c.a);
    reliefOut[id] = float4(r.xy / kLayerSlope * 0.5 + 0.5, WidenRoughness(r.z, r.xy, square), r.w);
}

// push: [1] UAV  [2] words
[numthreads(64, 1, 1)]
void VtClearCS(uint id : SV_DispatchThreadID)
{
    RWStructuredBuffer<uint> wanted = ResourceDescriptorHeap[PushU(1)];
    if (id < PushU(2)) wanted[id] = 0u;
}

// ---- baking pages -------------------------------------------------------------------------
struct VtJob                // 64 bytes
{
    float2 base;            // absolute position of the page's low corner, modulo 4096 m
    float2 local;           // the same from the terrain's corner
    float  size;            // m
    float  height;          // absolute height of the terrain's zero
    uint   slot;
    uint   terrainLevel;    // whose normals, heights and weights suit the texels
    uint   firstRoad, roads, firstDecal, decals;
    uint4  pad;
};

struct VtRoad               // 48 bytes: one straight piece
{
    float2 a, b;            // from the page's low corner
    float  halfA, halfB;    // m
    float  alongA, alongB;  // m from the road's start
    uint   type;            // layer 16 .. 19
    float  edge;            // m of ragged border
    float  opacity;
    uint   road;            // pieces of one road have the same number and follow each other
};

struct LayerSample { float3 albedo; float height; float2 slope; float roughness, ao; };

// T19.3 per layer: x = how much of the per-hexagon rotation to use, y = how strongly the three
// taps mix (0 = plain average). Organic layers may turn and mix freely; paved, stratified and
// rippled ones keep their direction, or the cobbles, beds and dunes break.
static const float2 kLayerOptions[20] = {
    float2(1.0, 1.0),   float2(1.0, 1.0),   float2(1.0, 1.0),   float2(1.0, 1.0),   // grass lush, dry, moss; litter
    float2(1.0, 1.0),   float2(0.15, 0.8),  float2(1.0, 1.0),   float2(1.0, 1.0),   // cracked, layered cliff, scree, lichen rock
    float2(1.0, 1.0),   float2(1.0, 1.0),   float2(1.0, 0.9),   float2(0.25, 0.85), // soil, pebbles, mud, sand ripples
    float2(0.5, 0.9),   float2(0.5, 0.9),   float2(0.2, 0.7),   float2(0.5, 0.9),   // snow fresh, packed, ice, grit
    float2(1.0, 1.0),   float2(1.0, 1.0),   float2(0.0, 0.5),   float2(0.0, 0.5),   // track, gravel, cobbles, asphalt
};

// uv in layer repeats; `grid`: a position that does not wrap (m).
LayerSample SampleLayer(uint layer, float2 uv, float2 grid, float lod)
{
    Texture2DArray<float4> colour = ResourceDescriptorHeap[PushU(4)];
    Texture2DArray<float4> relief = ResourceDescriptorHeap[PushU(5)];
    float4 c = 0.0, r = 0.0;
    [branch]
    if (lod > 8.0)  // nothing left of the pattern
    {
        c = colour.SampleLevel(g_LinearWrap, float3(uv, layer), lod);
        r = relief.SampleLevel(g_LinearWrap, float3(uv, layer), lod);
        c.rgb *= c.rgb;
    }
    else if ((PushU(10) & 1u) == 0u)  // T19.3 off: the previous blend
    {
        const float2 g = grid / 1.3;
        const float2 skewed = float2(g.x - 0.57735027 * g.y, 1.15470054 * g.y);
        const int2 cell = int2(floor(skewed));
        const float2 f = skewed - float2(cell);
        const bool upper = f.x + f.y > 1.0;
        const float3 w = upper ? float3(f.x + f.y - 1.0, 1.0 - f.y, 1.0 - f.x) : float3(1.0 - f.x - f.y, f.x, f.y);
        const int2 v[3] = { cell + (upper ? 1 : 0), cell + int2(1, 0), cell + int2(0, 1) };
        float sum = 0.0;
        for (uint k = 0; k < 3; ++k)
        {
            uint h = uint(v[k].x) * 374761393u + uint(v[k].y) * 668265263u + layer * 2246822519u;
            h = (h ^ (h >> 13)) * 1274126177u;
            h ^= h >> 16;
            const float3 at = float3(uv + float2(h & 0xFFFFu, h >> 16) * (1.0 / 65536.0), layer);
            float4 a = colour.SampleLevel(g_LinearWrap, at, lod);
            a.rgb *= a.rgb;
            const float share = w[k] * w[k] * w[k] * w[k] * (0.15 + a.a);
            c += share * a;
            r += share * relief.SampleLevel(g_LinearWrap, at, lod);
            sum += share;
        }
        c /= max(sum, 1e-6);
        r /= max(sum, 1e-6);
    }
    else
    {
        // T19.3: hexagon grid, three taps with a random offset and rotation per hexagon; weights
        // sharpened by the T8.5 height channel (alpha). The page knows its mip level, so no gradients are needed.
        const float2 opt = kLayerOptions[layer];
        // The hexagon lattice lives on the continuous position (grid), never on the wrapping texture uv:
        // the same hexagons stay put when the world wraps at 4096 m. Only the offset is added to the uv.
        const float2 lattice = grid / kLayerSize;
        const HexTaps h = HexTiling(lattice, 0.0, 0.0, 0.65, layer, opt.x);
        float4 a[3];
        [unroll] for (uint k = 0; k < 3; ++k) a[k] = colour.SampleLevel(g_LinearWrap, float3(uv + h.uv[k] - lattice, layer), lod);
        float3 w = HexShares(h, 4.0, float3(a[0].a, a[1].a, a[2].a) * 0.85);
        w = lerp(1.0 / 3.0, w, opt.y);
        w /= dot(w, 1.0.xxx);
        float sum = 0.0;
        [unroll] for (uint k2 = 0; k2 < 3; ++k2)
        {
            if (w[k2] <= 0.004) continue;
            c += w[k2] * a[k2];
            float4 t = relief.SampleLevel(g_LinearWrap, float3(uv + h.uv[k2] - lattice, layer), lod);
            t.xy = HexUnturn(h, k2, t.xy * 2.0 - 1.0) * 0.5 + 0.5;  // the light comes from where it did before the turn
            r += w[k2] * t;
            sum += w[k2];
        }
        c /= max(sum, 1e-6);
        r /= max(sum, 1e-6);
        // Histogram preservation: the layer's mean is its last mip; the average lost 1/sqrt(sum w^2) of
        // the variance, so that factor goes back in (Heitz & Neyret 2018, second-moment form).
        const float4 mean = colour.SampleLevel(g_LinearWrap, float3(0.5, 0.5, layer), 9.0);
        c = max(HexPreserve(c, mean, w / max(sum, 1e-6)), 0.0);
        c.rgb *= c.rgb;
    }
    LayerSample o;
    o.albedo    = c.rgb;
    o.height    = c.a;
    o.slope     = (r.xy * 2.0 - 1.0) * kLayerSlope;
    o.roughness = r.z;
    o.ao        = r.w;
    return o;
}

struct Ground { float3 albedo; float3 gradient; float roughness, ao, height; };  // gradient: world space, m per m

// A layer on the ground, or on a wall if it is rock.
Ground GroundLayer(uint layer, float3 p, float3 grid, float3 n, float lod)
{
    Ground o = (Ground)0;
    float3 w = float3(0, 1, 0);
    if (layer >= 4u && layer < 8u)
    {
        w = pow(abs(n), 6.0);
        w /= w.x + w.y + w.z;
        w = saturate(w - 0.08);
        w /= w.x + w.y + w.z;
    }
    [branch]
    if (w.y > 0.0)
    {
        const LayerSample s = SampleLayer(layer, p.xz / kLayerSize, grid.xz, lod);
        o.albedo += w.y * s.albedo; o.roughness += w.y * s.roughness; o.ao += w.y * s.ao; o.height += w.y * s.height;
        o.gradient += w.y * float3(s.slope.x, 0.0, s.slope.y);
    }
    [branch]
    if (w.x > 0.0)
    {
        const LayerSample s = SampleLayer(layer, p.zy / kLayerSize, grid.zy, lod);
        o.albedo += w.x * s.albedo; o.roughness += w.x * s.roughness; o.ao += w.x * s.ao; o.height += w.x * s.height;
        o.gradient += w.x * float3(0.0, s.slope.y, s.slope.x);
    }
    [branch]
    if (w.z > 0.0)
    {
        const LayerSample s = SampleLayer(layer, p.xy / kLayerSize, grid.xy, lod);
        o.albedo += w.z * s.albedo; o.roughness += w.z * s.roughness; o.ao += w.z * s.ao; o.height += w.z * s.height;
        o.gradient += w.z * float3(s.slope.x, s.slope.y, 0.0);
    }
    return o;
}

// Shares of a group's four layers from two fields in 0..1: one field picks between pairs, the other within them.
float4 Pick(float a, float b)
{
    a = smoothstep(0.12, 0.88, a);
    b = smoothstep(0.12, 0.88, b);
    return float4((1.0 - a) * (1.0 - b), a * (1.0 - b), (1.0 - a) * b, a * b);
}

// Everything that lies on the ground at one point. p: absolute, xz modulo 4096 m. grid: from the terrain's corner.
Ground BlendGround(float3 p, float3 grid, float3 n, float4 splat, float texel)
{
    float3 oct[5];
    static const float kCell[5] = { 0.5, 2.0, 16.0, 128.0, 512.0 };                                       // as in TerrainGround
    static const float2 kTurn[5] = { float2(3, 2), float2(2, 1), float2(1, 3), float2(1, 2), float2(1, 1) };
    static const float kSize[5] = { 0.139, 0.894, 5.06, 57.2, 362.0 };
    [unroll]
    for (uint i = 0; i < 5; ++i)
    {
        const float keep = saturate(1.5 - 2.0 * texel / kSize[i]);
        oct[i] = keep > 0.0 ? GroundNoise(p.xz, kCell[i], kTurn[i], i + 1u) * keep : 0.0;
    }
    const float broad = 0.5 * oct[4].x + 0.35 * oct[3].x + 0.25 * oct[2].x, near = 0.6 * oct[2].x + 0.4 * oct[1].x;

    float4 group = splat / max(dot(splat, 1.0), 1e-4);
    const float ragged = 0.5 * oct[2].x + 0.35 * oct[1].x + 0.15 * oct[0].x;
    const float4 lift = float4(-0.10, 0.30, 0.0, 0.05) * ragged;
    group = saturate(group * (1.0 + 2.0 * lift) + lift * (group > 0.02) * (1.0 - group));
    group *= group;
    group /= max(dot(group, 1.0), 1e-4);

    const float slope = 1.0 - n.y;
    float weights[16];
    const float4 grass = Pick(0.48 + 0.95 * broad, 0.24 + 0.55 * near + 0.5 * oct[3].x) * float4(1.0, 1.0, 0.9, 0.55) * group.x;  // lush dry moss litter
    const float4 rock  = Pick(0.5 + 0.8 * oct[2].x + 0.4 * oct[3].x, 0.5 + 6.0 * (0.20 - slope) + 0.4 * near) * group.y;  // cracked layered scree lichen
    const float4 dirt  = Pick(0.5 + 0.8 * near, 0.22 + 0.8 * oct[3].x - 1.5 * slope) * group.z;                                  // soil pebbles mud sand
    const float4 snow  = Pick(0.42 + 0.7 * near + 1.2 * slope, 0.30 + 0.7 * oct[2].x + 1.0 * slope) * group.w;                // fresh wind ice grit
    [unroll]
    for (uint k = 0; k < 4; ++k) { weights[k] = grass[k]; weights[4 + k] = rock[k]; weights[8 + k] = dirt[k]; weights[12 + k] = snow[k]; }

    // The layers that count, highest on top (height blend as in T8.5).
    const float lod = max(log2(texel * float(kLayerSide) / kLayerSize), 0.0);
    Ground layers[6];
    float top[6], best = 0.0;
    uint count = 0;
    for (uint l = 0; l < 16 && count < 6; ++l)
    {
        if (weights[l] < 0.03) continue;
        layers[count] = GroundLayer(l, p, grid, n, lod);
        top[count] = weights[l] + 0.45 * layers[count].height * saturate(weights[l] * 8.0);
        best = max(best, top[count]);
        ++count;
    }
    // Texels too coarse for stones and tufts mix by share: their mean is what the fine levels add up to.
    const float soft = lerp(0.20, 0.55, saturate(8.0 * texel - 0.1));
    Ground o = (Ground)0;
    float sum = 0.0;
    for (uint m = 0; m < count; ++m)
    {
        const float w = max(top[m] - (best - soft), 0.0);
        o.albedo += w * layers[m].albedo; o.gradient += w * layers[m].gradient;
        o.roughness += w * layers[m].roughness; o.ao += w * layers[m].ao; o.height += w * layers[m].height;
        sum += w;
    }
    const float inv = 1.0 / max(sum, 1e-5);
    o.albedo *= inv; o.gradient *= inv; o.roughness *= inv; o.ao *= inv; o.height *= inv;

    // What makes a hillside: broad colour changes, beds in the rock, relief of 2 and 16 m.
    const float strata = sin(p.y * 1.7 + 3.0 * oct[2].x + 1.2 * oct[1].x) * saturate(1.5 - 1.2 * texel);
    const float tone = 0.30 * broad + 0.16 * near + 0.10 * strata * group.y;
    o.albedo *= max(1.0 + tone * (1.0 - 0.85 * group.w), 0.2);
    const float2 hills = oct[1].yz * dot(group, float4(0.030, 0.090, 0.035, 0.030)) + oct[2].yz * dot(group, float4(0.08, 0.26, 0.12, 0.16));
    o.gradient += float3(hills.x, 0.0, hills.y);
    return o;
}

// The road pieces of this page: the nearest one of each road decides.
void AddRoads(VtJob job, float2 at, float3 p, float3 grid, float texel, inout Ground g)
{
    if (job.roads == 0u) return;
    StructuredBuffer<VtRoad> roads = ResourceDescriptorHeap[PushU(6)];
    const float lod = max(log2(texel * float(kLayerSide) / kLayerSize), 0.0);
    uint i = 0;
    [loop] while (i < job.roads)
    {
        float nearest = 1e9, side = 0.0, reach = 1.0, along = 0.0;
        float2 fwd = float2(0, 1);
        VtRoad r = roads[job.firstRoad + i];
        const uint road = r.road;
        [loop] for (; i < job.roads; ++i)
        {
            const VtRoad c = roads[job.firstRoad + i];
            if (c.road != road) break;
            const float2 d = c.b - c.a, q = at - c.a;
            const float t = saturate(dot(q, d) / max(dot(d, d), 1e-6)), dist = length(q - d * t);
            if (dist >= nearest) continue;
            nearest = dist;
            reach = lerp(c.halfA, c.halfB, t);
            fwd = normalize(d + 1e-6);
            side = fwd.x * q.y - fwd.y * q.x;   // the pattern runs on past the ends
            along = c.alongA + dot(q, fwd);
        }
        if (nearest > reach + r.edge) continue;
        const float rough = GroundNoise(p.xz, 0.5, float2(1, 0), 21u).x * 0.5 + GroundNoise(p.xz, 2.0, float2(2, 1), 22u).x * 0.5;
        const float inside = saturate((reach - nearest) / max(r.edge, 1e-3) + 0.5 + 0.8 * rough * saturate(r.edge * 4.0));
        const float u = side / reach;
        const bool bank = r.type == 20u;
        const bool paved = !bank && r.type >= 18u;
        const float2 uv = paved ? float2(side, along) : p.xz;
        const LayerSample s = SampleLayer(bank ? 17u : r.type, uv / kLayerSize, paved ? uv : grid.xz, lod);
        float cover = inside;
        float3 albedo = s.albedo;
        float2 slope = s.slope;
        float roughness = s.roughness;
        if (bank)
        {
            float wet = smoothstep(0,1.45,reach-nearest+rough);
            float mud = smoothstep(-0.25,0.38,rough+0.15*(1-wet));
            LayerSample stones = SampleLayer(6u,uv/kLayerSize,grid.xz,lod);
            LayerSample soil = SampleLayer(10u,uv/kLayerSize,grid.xz,lod);
            albedo = lerp(lerp(albedo,stones.albedo,0.62),soil.albedo,mud)*(1-0.44*wet);
            slope = lerp(slope+stones.slope*0.85,soil.slope,mud);
            roughness = lerp(0.79,0.34,wet);
        }
        if (r.type == 16u)  // a track: two ruts, the ground between them survives
        {
            const float rut = 1.0 - saturate(abs(abs(u) - 0.52) / 0.24), crown = saturate(1.0 - abs(u) / 0.26);
            cover *= saturate(1.0 - 0.80 * crown + 0.35 * rough);
            albedo *= 1.0 - 0.16 * rut;
            roughness -= 0.10 * rut;
        }
        // Height decides at the border, so grass and stones stick out of the road's edge.
        const float w = saturate((cover * 1.35 + 0.35 * s.height - 0.35 * g.height * (1.0 - cover) - 0.35 * (1.0 - cover)) * 1.4) * saturate(cover * 4.0) * r.opacity;
        float3 gradient = float3(slope.x, 0.0, slope.y);
        if (paved)  // slopes across and along the road, back into the world
        {
            const float2 right = float2(-fwd.y, fwd.x);
            const float2 xz = right * slope.x + fwd * slope.y;
            gradient = float3(xz.x, 0.0, xz.y);
        }
        g.albedo    = lerp(g.albedo, albedo, w);
        g.gradient  = lerp(g.gradient, gradient, w);
        g.roughness = lerp(g.roughness, roughness, w);
        g.ao        = lerp(g.ao, s.ao, w);
        g.height    = lerp(g.height, s.height, w);
    }
}

// Decal components, as ApplyDecalList (Shading.hlsli) draws them. toLocal starts at the page's low corner, height 0 of the terrain.
void AddDecals(VtJob job, float3 at, float3 geoN, inout float3 albedo, inout float roughness, inout float3 n)
{
    StructuredBuffer<Decal> decals = ResourceDescriptorHeap[PushU(7)];
    for (uint i = 0; i < job.decals; ++i)
    {
        const Decal d = decals[job.firstDecal + i];
        const float4 p = float4(at, 1.0);
        const float3 lp = float3(dot(d.toLocal[0], p), dot(d.toLocal[1], p), dot(d.toLocal[2], p));
        const float2 q = lp.xz * 2.0;
        const float r2 = dot(q, q);
        if (abs(lp.y) >= 0.5 || r2 >= 1.0) continue;
        const float3 axisX = normalize(d.toLocal[0].xyz), axisY = normalize(d.toLocal[1].xyz), axisZ = normalize(d.toLocal[2].xyz);
        const float edge = max(d.params.z, 1e-3);
        const float a = saturate((1.0 - sqrt(r2)) / edge) * saturate((0.5 - abs(lp.y)) / (edge * 0.5)) *
                        saturate((dot(geoN, axisY) - d.params.y) / max(1.0 - d.params.y, 1e-3) * 4.0) * d.color.a;
        if (a <= 0.0) continue;
        albedo = (asuint(d.params.w) & 1u) != 0u ? albedo * lerp(1.0, d.color.rgb, a) : lerp(albedo, d.color.rgb, a);
        roughness = lerp(roughness, d.emissive.w, a);
        if (d.params.x > 0.0)
        {
            float3 u = normalize(float3(q * (2.0 * d.params.x), 1.0)), t = float3(dot(n, axisX), dot(n, axisZ), dot(n, axisY));
            if (t.z > -0.99)
            {
                t.z += 1.0;
                u.xy = -u.xy;
                const float3 rn = t * dot(t, u) / t.z - u;
                n = normalize(lerp(n, normalize(rn.x * axisX + rn.y * axisZ + rn.z * axisY), a));
            }
        }
    }
}

struct Texel { float3 albedo; float ao; float2 n; float roughness; };
groupshared Texel gs_Texels[64];

// Heights, normals and weights of the terrain at a point given from its corner; the level named by the job, or the finest coarser one here.
void GroundInput(TerrainView t, float2 local, uint level, out float height, out float3 n, out float4 splat)
{
    Texture2DArray<float>  heights = ResourceDescriptorHeap[t.heightSrv];
    Texture2DArray<float2> normals = ResourceDescriptorHeap[t.normalSrv];
    Texture2DArray<float4> splats  = ResourceDescriptorHeap[t.splatSrv];
    height = 0.0;
    n = float3(0, 1, 0);
    splat = float4(1, 0, 0, 0);
    for (uint l = level; l < t.levels; ++l)
    {
        const float tileSize = TerrainSpacing(l) * float(kTerrainQuads);
        const int2 tile = clamp(int2(floor(local / tileSize)), 0, int(1u << (t.levels - 1u - l)) - 1);
        const uint slot = TerrainPage(t, l, tile);
        if (slot == kInvalidIndex) continue;
        const float2 q = (local / tileSize - float2(tile)) * float(kTerrainQuads);
        const float3 fine = float3((q + 1.5) / float(kTerrainQuads + 3), slot);
        {
            const int2 i = clamp(int2(floor(q)), -1, kTerrainQuads);  // by hand: samples in holes are marked (T26.10)
            const float2 f = q - float2(i);
            const float a = TerrainHeightOf(heights.Load(int4(i + 1, slot, 0))), b = TerrainHeightOf(heights.Load(int4(i + int2(2, 1), slot, 0)));
            const float c = TerrainHeightOf(heights.Load(int4(i + int2(1, 2), slot, 0))), d = TerrainHeightOf(heights.Load(int4(i + 2, slot, 0)));
            height = lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
        }
        const float2 xz = normals.SampleLevel(g_LinearClamp, fine, 0);
        n = normalize(float3(xz.x, sqrt(max(1.0 - dot(xz, xz), 1e-4)), xz.y));
        splat = splats.SampleLevel(g_LinearClamp, float3((q * 0.5 + 1.5) / float(kTerrainQuads / 2 + 3), slot), 0);
        return;
    }
}

// One group: 8 x 8 texels and the 4 x 4 of the next mip. z: job.
// push: [1] jobs  [2] albedo mip 0 UAV  [3] surface mip 0 UAV  [4] [5] layers  [6] roads  [7] decals  [8] [9] mip 1 UAVs
[numthreads(8, 8, 1)]
void VtBakeCS(uint3 group : SV_GroupID, uint3 inGroup : SV_GroupThreadID, uint index : SV_GroupIndex)
{
    StructuredBuffer<VtJob> jobs = ResourceDescriptorHeap[PushU(1)];
    RWTexture2DArray<unorm float4> albedoOut = ResourceDescriptorHeap[PushU(2)], surfaceOut = ResourceDescriptorHeap[PushU(3)];
    const VtJob job = jobs[group.z];
    const TerrainView t = LoadTerrain();
    const uint2 at = group.xy * 8u + inGroup.xy;
    const float texel = job.size / kVtInner;
    const float2 offset = (float2(at) + 0.5 - kVtBorder) * texel, local = job.local + offset;

    float height;
    float3 n;
    float4 splat;
    GroundInput(t, local, job.terrainLevel, height, n, splat);
    const float3 p = float3(job.base.x + offset.x, job.height + height, job.base.y + offset.y);
    const float3 grid = float3(local.x, p.y, local.y);
    Ground g = BlendGround(p, grid, n, splat, texel);
    AddRoads(job, offset, p, grid, texel, g);

    const float3 geoN = n;
    n = normalize(n - g.gradient + n * dot(n, g.gradient));
    n = n.y < 0.05 ? normalize(float3(n.x, 0.05, n.z)) : n;
    if (job.decals > 0u) AddDecals(job, float3(offset.x, height, offset.y), geoN, g.albedo, g.roughness, n);
    n = n.y < 0.05 ? normalize(float3(n.x, 0.05, n.z)) : n;

    Texel o;
    o.albedo = saturate(g.albedo);
    o.ao = saturate(g.ao);
    o.n = n.xz;
    o.roughness = saturate(g.roughness);
    gs_Texels[index] = o;
    albedoOut[uint3(at, job.slot)]  = float4(sqrt(o.albedo), o.ao);
    surfaceOut[uint3(at, job.slot)] = float4(o.n * 0.5 + 0.5, o.roughness, 1.0);

    GroupMemoryBarrierWithGroupSync();
    if (any((inGroup.xy & 1u) != 0u)) return;
    RWTexture2DArray<unorm float4> albedoMip = ResourceDescriptorHeap[PushU(8)], surfaceMip = ResourceDescriptorHeap[PushU(9)];
    float3 albedo = 0.0;
    float2 mean = 0.0;
    float ao = 0.0, roughness = 0.0, square = 0.0;
    for (uint k = 0; k < 4; ++k)
    {
        const Texel s = gs_Texels[index + (k & 1u) + (k >> 1u) * 8u];
        albedo += 0.25 * s.albedo; ao += 0.25 * s.ao; mean += 0.25 * s.n; roughness += 0.25 * s.roughness; square += 0.25 * dot(s.n, s.n);
    }
    albedoMip[uint3(at >> 1u, job.slot)]  = float4(sqrt(albedo), ao);
    surfaceMip[uint3(at >> 1u, job.slot)] = float4(mean * 0.5 + 0.5, WidenRoughness(roughness, mean, square), 1.0);
}
