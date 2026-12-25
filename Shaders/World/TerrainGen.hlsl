// =====================================================================================
// T11.1 world generator (Engine/Source/World/TerrainGenerator.cpp), all on the GPU:
//   TerrainBaseCS       mountains and plains on a coarse grid: domain-warped ridged fBm (Musgrave 1994)
//   TerrainFluxCS ..    hydraulic erosion with virtual pipes (Mei, Decaudin & Hu 2007, "Fast Hydraulic
//   TerrainMoveCS       Erosion Simulation and Visualization on GPU") and thermal erosion (talus creep),
//                       on a grid that doubles its resolution twice while the rivers keep their beds
//   TerrainRefineCS     the step to the next finer grid
//   TerrainSamplesCS    0.5 m samples of one region: the eroded surface (cubic B-spline) plus rock and soil detail
//   TerrainLayersCS     layer weights from slope, height, water and deposits
// World positions come from integer sample coordinates, so neighbouring regions compute the same border.
// =====================================================================================
#include "../Gfx/GfxBindless.hlsli"

struct GenParams
{
    uint  seed;
    uint  worldQuads;     // level 0 quads per side
    uint  grid;           // cells per side of the current simulation grid
    float cell;           // m
    float maxHeight;      // m
    float featureSize;    // m
    float detail;         // amplitude of the fine relief
    float snowLine;       // m
    float dt;             // s
    float rain;           // m/s
    float erode;          // strength
    float talus;          // tan of the steepest loose slope
    int   regionX;        // first level 0 sample of the region, margin included
    int   regionZ;
    uint  regionSide;
    uint  splatSide;
    int   splatX;
    int   splatZ;
    uint  mapSrv;         // T16.8: heights and layers from pictures, or kInvalidIndex
    uint  layerSrv;
};
ConstantBuffer<GenParams> g_Gen : register(b1);

uint Hash(uint3 v)
{
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z; v.y += v.z * v.x; v.z += v.x * v.y;
    return v.x ^ v.z;
}

// Gradient noise in about [-1, 1].
float Noise(float2 p, uint salt)
{
    const float2 i = floor(p), f = p - i;
    const float2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    float v[4];
    for (uint c = 0; c < 4; ++c)
    {
        const float2 o = float2(c & 1u, c >> 1u);
        const uint h = Hash(uint3(asuint(int2(i + o)), g_Gen.seed * 31u + salt));
        const float a = float(h & 0xFFFFu) * (6.2831853 / 65536.0);
        v[c] = dot(float2(cos(a), sin(a)), f - o);
    }
    return lerp(lerp(v[0], v[1], u.x), lerp(v[2], v[3], u.x), u.y) * 1.5;
}

float Fbm(float2 p, uint octaves, uint salt)
{
    float s = 0.0, a = 0.5;
    for (uint i = 0; i < octaves; ++i)
    {
        s += a * Noise(p, salt + i);
        p = p * 2.03 + 17.3;
        a *= 0.5;
    }
    return s;
}

// Ridges sharpen where the coarser octave is high, so valleys stay smooth. About [0, 1].
float Ridged(float2 p, uint octaves, uint salt)
{
    float s = 0.0, a = 0.5, w = 1.0;
    for (uint i = 0; i < octaves; ++i)
    {
        float r = 1.0 - abs(Noise(p, salt + i));
        r *= r;
        s += a * r * w;
        w = saturate(r * 1.8);
        p = float2(0.8 * p.x - 0.6 * p.y, 0.6 * p.x + 0.8 * p.y) * 2.07 + 31.7;
        a *= 0.5;
    }
    return s;
}

// Cubic B-spline of a grid at `at` (cells), from four bilinear taps.
float SplineBed(Texture2D<float> t, float2 at, float size)
{
    const float2 i = floor(at - 0.5) + 0.5, f = at - i;
    const float2 w0 = (1.0 - f) * (1.0 - f) * (1.0 - f) / 6.0, w1 = (4.0 - 6.0 * f * f + 3.0 * f * f * f) / 6.0, w3 = f * f * f / 6.0;
    const float2 w2 = 1.0 - w0 - w1 - w3;
    float s = 0.0;
    const float2 c = float2(size - 1.0, size - 1.0);
    // Loads instead of filtered taps: 8-bit filter weights would leave steps in the slope.
    const float wx[4] = { w0.x, w1.x, w2.x, w3.x }, wy[4] = { w0.y, w1.y, w2.y, w3.y };
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x)
            s += wx[x] * wy[y] * t[int2(clamp(i - 0.5 + float2(x - 1, y - 1), 0.0, c))];
    return s;
}

// T16.8: the height map at a place in metres from the corner (0 without one). Its outer texels lie on the world's border.
float MapAt(float2 metres)
{
    if (g_Gen.mapSrv == kInvalidIndex) return 0.0;
    Texture2D<float> map = ResourceDescriptorHeap[g_Gen.mapSrv];
    float2 side;
    map.GetDimensions(side.x, side.y);
    return SplineBed(map, metres / (0.5 * float(g_Gen.worldQuads)) * (side - 1.0) + 0.5, side.x) * g_Gen.maxHeight;
}

// State textures: A = bed height (m), B = water depth (m), suspended sediment (m), average discharge (m^2/s), deposits (m).
// push: [1] A out  [2] B out  [3] flux out
[numthreads(8, 8, 1)]
void TerrainBaseCS(uint3 id : SV_DispatchThreadID)
{
    RWTexture2D<float> outA  = ResourceDescriptorHeap[PushU(1)];
    RWTexture2D<float4> outB = ResourceDescriptorHeap[PushU(2)];
    RWTexture2D<float4> outF = ResourceDescriptorHeap[PushU(3)];
    if (any(id.xy >= g_Gen.grid)) return;
    const float2 p = (float2(id.xy) + 0.5) * g_Gen.cell / g_Gen.featureSize;
    const float2 warp = float2(Fbm(p * 0.9, 4, 100u), Fbm(p * 0.9 + 5.2, 4, 110u));
    const float2 q = p + warp * 0.55;
    const float mountains = smoothstep(-0.18, 0.42, Fbm(p * 0.42 + 3.1, 3, 120u) + 0.12 * warp.x);
    const float ridges = Ridged(q * 0.95, 9, 130u);
    const float plains = 0.045 + 0.07 * Fbm(p * 1.3, 6, 150u) + 0.012 * Fbm(p * 9.0, 4, 160u);
    const float peaks  = 0.08 + 0.95 * ridges * (0.75 + 0.5 * saturate(0.5 + Fbm(p * 0.8, 2, 170u)));
    const float h = lerp(plains, peaks, mountains * mountains * (3.0 - 2.0 * mountains));
    outA[id.xy] = g_Gen.mapSrv == kInvalidIndex ? h * g_Gen.maxHeight : MapAt((float2(id.xy) + 0.5) * g_Gen.cell);
    outB[id.xy] = 0.0;
    outF[id.xy] = 0.0;
}

static const float kGravity = 9.81;

float WaterIn(float depth) { return depth + g_Gen.dt * g_Gen.rain; }

// push: [1] A  [2] B  [3] flux  [4] flux out     flux: to -x, +x, -z, +z (m^3/s)
[numthreads(8, 8, 1)]
void TerrainFluxCS(uint3 id : SV_DispatchThreadID)
{
    const int2 p = int2(id.xy), last = int(g_Gen.grid) - 1;
    if (any(p > last)) return;
    Texture2D<float> A   = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float4> B  = ResourceDescriptorHeap[PushU(2)];
    Texture2D<float4> F  = ResourceDescriptorHeap[PushU(3)];
    RWTexture2D<float4> outF = ResourceDescriptorHeap[PushU(4)];
    const float bed = A[p], water = WaterIn(B[p].x);
    const float own = bed + water;
    float4 level;
    const int2 n[4] = { int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1) };
    for (uint i = 0; i < 4; ++i)
    {
        const int2 q = p + n[i];
        level[i] = any(q < 0) || any(q > last) ? bed : A[q] + WaterIn(B[q].x);  // water runs off the world's edge
    }
    float4 f = max(F[p] * 0.995 + g_Gen.dt * kGravity * (own - level), 0.0);
    const float leaving = dot(f, 1.0) * g_Gen.dt;
    f *= min(1.0, water * g_Gen.cell * g_Gen.cell / max(leaving, 1e-6));
    outF[p] = f;
}

float2 Velocity(Texture2D<float4> F, int2 p, int last, float depth)
{
    const float4 f = F[p];
    const float left  = p.x > 0 ? F[p - int2(1, 0)].y : 0.0, right = p.x < last ? F[p + int2(1, 0)].x : 0.0;
    const float up    = p.y > 0 ? F[p - int2(0, 1)].w : 0.0, down  = p.y < last ? F[p + int2(0, 1)].z : 0.0;
    const float2 through = 0.5 * float2(left - f.x + f.y - right, up - f.z + f.w - down);  // m^3/s
    return through / (g_Gen.cell * max(depth, 0.02));
}

// push: [1] A  [2] B  [3] flux  [4] A out  [5] B out
[numthreads(8, 8, 1)]
void TerrainErodeCS(uint3 id : SV_DispatchThreadID)
{
    const int2 p = int2(id.xy);
    const int last = int(g_Gen.grid) - 1;
    if (any(p > last)) return;
    Texture2D<float> A   = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float4> B  = ResourceDescriptorHeap[PushU(2)];
    Texture2D<float4> F  = ResourceDescriptorHeap[PushU(3)];
    RWTexture2D<float> outA  = ResourceDescriptorHeap[PushU(4)];
    RWTexture2D<float4> outB = ResourceDescriptorHeap[PushU(5)];
    float bed = A[p];
    float4 b = B[p];
    const float4 f = F[p];
    const float arriving = (p.x > 0 ? F[p - int2(1, 0)].y : 0.0) + (p.x < last ? F[p + int2(1, 0)].x : 0.0) +
                           (p.y > 0 ? F[p - int2(0, 1)].w : 0.0) + (p.y < last ? F[p + int2(0, 1)].z : 0.0);
    const float before = WaterIn(b.x);
    const float depth = max(before + g_Gen.dt * (arriving - dot(f, 1.0)) / (g_Gen.cell * g_Gen.cell), 0.0);
    const float mean = 0.5 * (before + depth);
    const float2 vel = Velocity(F, p, last, mean);
    const float speed = min(length(vel), 12.0);

    const float2 slope = float2(A[int2(min(p.x + 1, last), p.y)] - A[int2(max(p.x - 1, 0), p.y)],
                                A[int2(p.x, min(p.y + 1, last))] - A[int2(p.x, max(p.y - 1, 0))]) / (2.0 * g_Gen.cell);
    const float tilt = length(slope) / sqrt(1.0 + dot(slope, slope));
    // What the water can carry grows with slope, speed and depth.
    const float capacity = g_Gen.erode * clamp(tilt, 0.02, 0.6) * min(speed, 5.0) * saturate(mean * 0.8);
    const float gap = capacity - b.y;
    const float moved = gap > 0.0 ? min(gap * 0.10 * g_Gen.dt / 2.0, 0.02 * g_Gen.cell) : max(gap * 0.16 * g_Gen.dt / 2.0, -0.02 * g_Gen.cell);
    bed -= moved;
    b.y += moved;
    b.x = depth * (1.0 - 0.0006 * g_Gen.dt);
    b.z = lerp(b.z, speed * mean, 0.01);
    b.w = max(b.w * 0.9995 - moved, 0.0);
    outA[p] = bed;
    outB[p] = b;
}

// Carries the sediment along and lets slopes steeper than the talus angle slide.
// push: [1] A  [2] B  [3] flux  [4] A out  [5] B out
[numthreads(8, 8, 1)]
void TerrainMoveCS(uint3 id : SV_DispatchThreadID)
{
    const int2 p = int2(id.xy);
    const int last = int(g_Gen.grid) - 1;
    if (any(p > last)) return;
    Texture2D<float> A   = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float4> B  = ResourceDescriptorHeap[PushU(2)];
    Texture2D<float4> F  = ResourceDescriptorHeap[PushU(3)];
    RWTexture2D<float> outA  = ResourceDescriptorHeap[PushU(4)];
    RWTexture2D<float4> outB = ResourceDescriptorHeap[PushU(5)];
    const float bed = A[p];
    float4 b = B[p];
    const float2 travel = clamp(Velocity(F, p, last, b.x) * g_Gen.dt / g_Gen.cell, -2.0, 2.0);
    b.y = B.SampleLevel(g_LinearClamp, (float2(p) + 0.5 - travel) / float(g_Gen.grid), 0).y;

    float slide = 0.0;
    for (int z = -1; z <= 1; ++z)
        for (int x = -1; x <= 1; ++x)
        {
            if (x == 0 && z == 0) continue;
            const int2 q = clamp(p + int2(x, z), 0, last);
            const float d = A[q] - bed, limit = g_Gen.talus * g_Gen.cell * length(float2(x, z));
            slide += sign(d) * max(abs(d) - limit, 0.0);
        }
    slide *= 0.09;
    // Soil creep rounds banks and crests; rock keeps its shape.
    const float around = 0.25 * (A[int2(max(p.x - 1, 0), p.y)] + A[int2(min(p.x + 1, last), p.y)] + A[int2(p.x, max(p.y - 1, 0))] + A[int2(p.x, min(p.y + 1, last))]);
    slide += (around - bed) * 0.0022;
    b.w = max(b.w + max(slide, 0.0) * 0.5, 0.0);
    outA[p] = bed + slide;
    outB[p] = b;
}



// T16.8: A becomes what the erosion added to the height map.
// push: [1] A  [2] A out
[numthreads(8, 8, 1)]
void TerrainDeltaCS(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= g_Gen.grid)) return;
    Texture2D<float> A = ResourceDescriptorHeap[PushU(1)];
    RWTexture2D<float> outA = ResourceDescriptorHeap[PushU(2)];
    outA[id.xy] = A[id.xy] - MapAt((float2(id.xy) + 0.5) * g_Gen.cell);
}

// To the next grid (g_Gen.grid cells, twice as many as the source).
// push: [1] A  [2] B  [3] flux  [4] A out  [5] B out  [6] flux out
[numthreads(8, 8, 1)]
void TerrainRefineCS(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= g_Gen.grid)) return;
    Texture2D<float> A   = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float4> B  = ResourceDescriptorHeap[PushU(2)];
    Texture2D<float4> F  = ResourceDescriptorHeap[PushU(3)];
    RWTexture2D<float> outA  = ResourceDescriptorHeap[PushU(4)];
    RWTexture2D<float4> outB = ResourceDescriptorHeap[PushU(5)];
    RWTexture2D<float4> outF = ResourceDescriptorHeap[PushU(6)];
    const float2 at = (float2(id.xy) + 0.5) * 0.5;
    const float source = float(g_Gen.grid / 2u);
    const float bed = SplineBed(A, at, source);
    const float2 g = float2(SplineBed(A, at + float2(1, 0), source) - SplineBed(A, at - float2(1, 0), source),
                            SplineBed(A, at + float2(0, 1), source) - SplineBed(A, at - float2(0, 1), source)) / (4.0 * g_Gen.cell);
    // New relief for the finer grid: strong on slopes, faint on flats.
    const float2 p = (float2(id.xy) + 0.5) / 5.0;
    const float rough = (Ridged(p, 3, 200u + g_Gen.grid) - 0.45) * g_Gen.cell * (0.05 + 0.9 * saturate(length(g) - 0.10)) * 1.6;
    outA[id.xy] = bed + rough;
    outB[id.xy] = B.SampleLevel(g_LinearClamp, at / source, 0);
    outF[id.xy] = F.SampleLevel(g_LinearClamp, at / source, 0) * 0.5;
}

struct Ground { float height; float slope; };

// The surface at a level 0 sample.
Ground GroundAt(Texture2D<float> A, int2 sampleAt)
{
    const float grid = float(g_Gen.grid);
    const float2 at = float2(sampleAt) * (0.5 / g_Gen.cell);  // sample 0 = the corner of cell 0
    const float2 m = float2(sampleAt) * 0.5;
    const float e = 0.5 * g_Gen.cell;
    const float bed = SplineBed(A, at, grid) + MapAt(m);
    const float2 g = float2(SplineBed(A, at + float2(0.5, 0), grid) - SplineBed(A, at - float2(0.5, 0), grid) + MapAt(m + float2(e, 0)) - MapAt(m - float2(e, 0)),
                            SplineBed(A, at + float2(0, 0.5), grid) - SplineBed(A, at - float2(0, 0.5), grid) + MapAt(m + float2(0, e)) - MapAt(m - float2(0, e))) / g_Gen.cell;
    Ground o;
    o.slope = length(g);
    const float2 p = float2(sampleAt);
    const float rock = smoothstep(0.55, 1.1, o.slope + 0.25 * Noise(p / 90.0, 300u));
    // Rock: blocks and ledges 13 m to 1 m wide. Soil: soft lumps.
    const float2 warp = float2(Noise(p / 31.0, 310u), Noise(p / 31.0, 311u)) * 6.0;
    const float blocks = Ridged((p + warp) / 27.0, 5, 320u) - 0.5;
    // Buttresses and gullies about 90 m apart, on the steep faces only.
    const float2 bend = float2(Noise(p / 260.0, 312u), Noise(p / 260.0, 313u)) * 70.0;
    const float crags = Ridged((p + bend) / 185.0, 4, 350u) - 0.45;
    const float ledge  = Noise(float2(bed / 3.1 + Noise(p / 60.0, 330u) * 1.5, 0.5), 331u);
    const float soil   = Fbm(p / 19.0, 4, 340u);
    o.height = bed + g_Gen.detail * lerp(soil * 0.22, blocks * 2.2 + ledge * 0.5 + crags * 22.0 * smoothstep(0.7, 1.15, o.slope), rock);
    return o;
}

// push: [1] A  [2] heights out (int, 1/256 m)
[numthreads(8, 8, 1)]
void TerrainSamplesCS(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= g_Gen.regionSide)) return;
    Texture2D<float> A = ResourceDescriptorHeap[PushU(1)];
    RWStructuredBuffer<int> outHeights = ResourceDescriptorHeap[PushU(2)];
    const int2 s = clamp(int2(id.xy) + int2(g_Gen.regionX, g_Gen.regionZ), 0, int(g_Gen.worldQuads));
    outHeights[id.y * g_Gen.regionSide + id.x] = int(round(GroundAt(A, s).height * 256.0));
}

// push: [1] A  [2] B  [3] layers out (RGBA8: grass, rock, dirt, snow)
[numthreads(8, 8, 1)]
void TerrainLayersCS(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= g_Gen.splatSide)) return;
    Texture2D<float> A  = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float4> B = ResourceDescriptorHeap[PushU(2)];
    RWStructuredBuffer<uint> outLayers = ResourceDescriptorHeap[PushU(3)];
    const int2 s = clamp(int2(id.xy) + int2(g_Gen.splatX, g_Gen.splatZ), 0, int(g_Gen.worldQuads / 2u)) * 2;
    const Ground g = GroundAt(A, s);
    const float dx = GroundAt(A, s + int2(2, 0)).height - GroundAt(A, s - int2(2, 0)).height;
    const float dz = GroundAt(A, s + int2(0, 2)).height - GroundAt(A, s - int2(0, 2)).height;
    const float fine = length(float2(dx, dz)) * 0.5;  // over 2 m
    const float slope = lerp(g.slope, fine, 0.5);
    const float4 b = B.SampleLevel(g_LinearClamp, float2(s) * (0.5 / g_Gen.cell) / float(g_Gen.grid), 0);
    const float2 p = float2(s);
    const float patchy = Fbm(p / 260.0, 5, 400u), small = Fbm(p / 37.0, 4, 410u);
    const float high = g.height / max(g_Gen.snowLine, 1.0) + 0.16 * patchy + 0.05 * small;

    float rock = smoothstep(0.62, 0.95, slope + 0.22 * small + 0.18 * saturate(high - 0.6));
    float snow = (1.0 - rock) * smoothstep(0.94, 1.06, high - 0.22 * saturate(slope - 0.35));
    const float wet  = smoothstep(0.8, 3.5, b.z), scree = smoothstep(0.35, 0.6, slope + 0.35 * small) * smoothstep(0.3, 0.7, high + 0.1);
    const float barren = smoothstep(0.62, 0.86, high + 0.1 * small);
    float dirt = (1.0 - rock) * (1.0 - snow) * saturate(max(max(wet, scree), max(barren, 0.75 * smoothstep(0.12, 0.42, small + 0.3 * patchy))));
    if (g_Gen.layerSrv != kInvalidIndex)
    {
        Texture2D<float4> layers = ResourceDescriptorHeap[g_Gen.layerSrv];
        float2 side;
        layers.GetDimensions(side.x, side.y);
        const float4 l = layers.SampleLevel(g_LinearClamp, (float2(s) / float(g_Gen.worldQuads) * (side - 1.0) + 0.5) / side, 0);
        const float3 own = l.rgb / max(dot(l.rgb, 1.0), 1.0);
        rock = lerp(rock, own.r, l.a);
        dirt = lerp(dirt, own.g, l.a);
        snow = lerp(snow, own.b, l.a);
    }
    const uint3 w = uint3(float3(rock, dirt, snow) * 31.99) * 8u;  // steps of 8 compress well
    const uint sum = min(w.x + w.y + w.z, 255u);
    outLayers[id.y * g_Gen.splatSide + id.x] = (255u - sum) | (w.x << 8) | (w.y << 16) | (w.z << 24);
}
