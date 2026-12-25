#ifndef ACHERON_DDGI_COMMON_HLSLI
#define ACHERON_DDGI_COMMON_HLSLI
// =====================================================================================
// Shared DDGI octahedral encoding, probe addressing, and Chebyshev visibility sampling.
// Used by Ddgi.hlsl, RtReflections.hlsl, and Shading.hlsli.
// =====================================================================================
#include "WorldShared.hlsli"
#include "Terrain.hlsli"

static const uint kDdgiIrrInterior  = 8;
static const uint kDdgiIrrTile      = 10;  // 8x8 + 1px border each side
static const uint kDdgiVisInterior  = 16;
static const uint kDdgiVisTile      = 18;  // 16x16 + 1px border each side
static const uint kDdgiRaysPerProbe = 64;

// T9.5: nested camera-following cascades. Cascade 0 is the base volume; cascade k has the same probe
// dims at 3^k times the spacing. Atlases stack the cascades vertically (ddgiDims.z tile rows each),
// the probe-data and ray buffers one cascade after the other.
uint DdgiCascadeCount()
{
    return max(g_View.ddgiCascades, 1u);
}

float DdgiSpacing(uint c)
{
    return max(g_View.ddgiCascadeOrigin[c].w, 0.1);
}

uint DdgiProbeCount()  // per cascade
{
    return g_View.ddgiDims.x * g_View.ddgiDims.y * g_View.ddgiDims.z;
}

float3 DdgiProbePos(uint c, uint3 coord)
{
    return g_View.ddgiCascadeOrigin[c].xyz + float3(coord) * g_View.ddgiCascadeOrigin[c].w;
}

uint3 DdgiProbeCoord(uint index)
{
    const uint xy = g_View.ddgiDims.x * g_View.ddgiDims.y;
    const uint z  = index / xy;
    const uint r  = index - z * xy;
    const uint y  = r / g_View.ddgiDims.x;
    const uint x  = r - y * g_View.ddgiDims.x;
    return uint3(x, y, z);
}

// The probe grid scrolls with the camera; probes are stored toroidally, so a probe keeps
// its atlas tile while it stays inside the volume (only newly exposed planes are reset).
uint3 DdgiStorageCoord(uint c, uint3 coord)
{
    return (coord + uint3(g_View.ddgiCascadeScroll[c].xyz)) % max(g_View.ddgiDims.xyz, 1u);
}

// ---- T9.4 probe relocation and classification ------------------------------------------
// One float4 per probe, indexed by storage slot (so it scrolls with the atlases):
// xyz = relocation offset from the grid point (world units, each axis within +-0.45 spacing),
// w = state, plus kDdgiProbeFresh. With the buffer unbound (switch off) every probe is active
// at its grid point, i.e. the T4/T3 behaviour.
static const uint kDdgiProbeActive = 0;  // 64 rays, irradiance + visibility update, sampled
static const uint kDdgiProbeSleep  = 1;  // nothing within its cell box: 32 rays, irradiance only, sampled
static const uint kDdgiProbeOff    = 2;  // stuck inside geometry: 16 fixed rays (to wake up), irradiance alpha 0 = weight 0
static const uint kDdgiProbeFresh  = 4;  // flag: history is stale (just left Off), blend with hysteresis 0
static const uint kDdgiFixedRays   = 16; // rays 0..15: fixed directions, used for relocation / classification
static const uint kDdgiSleepRays   = 32; // sleeping probes: the 16 fixed + 16 rotated rays

uint DdgiStorageIndex(uint c, uint3 coord)
{
    const uint3 s = DdgiStorageCoord(c, coord);
    return c * DdgiProbeCount() + (s.z * g_View.ddgiDims.y + s.y) * g_View.ddgiDims.x + s.x;
}

float4 DdgiProbeData(uint c, uint3 coord)
{
    if (g_View.ddgiProbeSrv == kInvalidIndex) return float4(0.0, 0.0, 0.0, 0.0);
    StructuredBuffer<float4> probes = ResourceDescriptorHeap[g_View.ddgiProbeSrv];
    return probes[DdgiStorageIndex(c, coord)];
}

uint DdgiProbeStateOf(float4 data)
{
    return uint(data.w) & 3u;
}

// Where a new or reset probe starts: 2% of the spacing above its grid point. The camera-following
// grid is cell-aligned, so over a y = 0 floor a whole probe layer lies exactly in the floor; its
// rays start on the plane and miss it. The nudge lets them see the floor and get pushed up.
float4 DdgiInitialProbeData(uint c)
{
    return float4(0.0, 0.02 * DdgiSpacing(c), 0.0, float(kDdgiProbeActive));
}

uint2 DdgiTileOrigin(uint c, uint3 coord, uint tile)
{
    const uint3 s = DdgiStorageCoord(c, coord);
    return uint2(s.y * g_View.ddgiDims.x + s.x, c * g_View.ddgiDims.z + s.z) * tile;
}

float2 DdgiAtlasUv(uint c, uint3 coord, float3 dir, uint interior, uint tile, float2 atlasSize)
{
    const float2 oct = OctEncode(normalize(dir)) * 0.5 + 0.5;
    const float2 origin = float2(DdgiTileOrigin(c, coord, tile)) + 1.0;
    const float2 texel  = origin + oct * float(interior);
    return texel / atlasSize;
}

float2 DdgiAtlasSize(uint tile)
{
    return float2(g_View.ddgiDims.x * g_View.ddgiDims.y, g_View.ddgiDims.z * DdgiCascadeCount()) * float(tile);
}

bool DdgiValid()
{
    return (g_View.ddgiDims.w & 1u) != 0u && g_View.ddgiIrradianceSrv != kInvalidIndex && g_View.ddgiVisibilitySrv != kInvalidIndex;
}

// 1 inside cascade c, fading to 0 over its outermost probe cell.
float DdgiCascadeWeight(uint c, float3 worldPos)
{
    const float3 rel = (worldPos - g_View.ddgiCascadeOrigin[c].xyz) / DdgiSpacing(c);
    const float3 hi = float3(g_View.ddgiDims.xyz) - 1.0 - rel;
    const float m = min(min(min(rel.x, rel.y), rel.z), min(min(hi.x, hi.y), hi.z));
    return saturate(m);
}

// Multi-bounce diffuse indirect irradiance from one cascade: rgb = irradiance, a = 0 when all
// probes are off (T9.4: stuck inside geometry), else 1. `four` (T19.1): the cell is cut into six tetrahedra and only the four probes
// at the corners of the one around the point count (as in colour tables): half the reads, just as continuous, a little less even.
float4 SampleDdgiCascade(uint c, float3 worldPos, float3 normal, float3 viewDir, bool four)
{
    const float spacing = DdgiSpacing(c);
    const float3 biasPos = worldPos + normal * (spacing * 0.12) + viewDir * (spacing * 0.04);
    const float3 rel = (biasPos - g_View.ddgiCascadeOrigin[c].xyz) / spacing;
    const int3 maxBase = int3(g_View.ddgiDims.xyz) - 2;
    const int3 base = clamp(int3(floor(rel)), int3(0, 0, 0), max(maxBase, int3(0, 0, 0)));
    const float3 alpha = saturate(rel - float3(base));

    Texture2D<float4> irrTex = ResourceDescriptorHeap[g_View.ddgiIrradianceSrv];
    Texture2D<float2> visTex = ResourceDescriptorHeap[g_View.ddgiVisibilitySrv];
    const float2 irrSize = DdgiAtlasSize(kDdgiIrrTile);
    const float2 visSize = DdgiAtlasSize(kDdgiVisTile);

    float3 sumIrr = 0.0;
    float sumWeight = 0.0;

    // The axis the point is furthest along first, then the next one, then the last: 000, that axis, both, 111.
    const float most = max(alpha.x, max(alpha.y, alpha.z)), least = min(alpha.x, min(alpha.y, alpha.z));
    const uint3 first  = alpha.x == most ? uint3(1, 0, 0) : alpha.y == most ? uint3(0, 1, 0) : uint3(0, 0, 1);
    const uint3 second = 1u - (alpha.z == least ? uint3(0, 0, 1) : alpha.y == least ? uint3(0, 1, 0) : uint3(1, 0, 0));
    const float between = alpha.x + alpha.y + alpha.z - most - least;

    [unroll]
    for (uint i = 0; i < 8; ++i)
    {
        [branch] if (four && i >= 4u) break;
        const uint3 corner = uint3(i & 1u, (i >> 1u) & 1u, (i >> 2u) & 1u);
        const uint3 tetra  = i == 0u ? 0u.xxx : i == 1u ? first : i == 2u ? second : 1u.xxx;
        const uint3 offset = four ? tetra : corner;
        const uint3 pCoord = min(uint3(base) + offset, g_View.ddgiDims.xyz - 1u);
        // T9.4: relocated position (trilinear weights stay on the grid); Off probes have irradiance alpha 0.
        const float3 probePos = DdgiProbePos(c, pCoord) + DdgiProbeData(c, pCoord).xyz;

        const float3 trilinear = lerp(1.0 - alpha, alpha, float3(corner));
        const float tetraWeight = i == 0u ? 1.0 - most : i == 1u ? most - between : i == 2u ? between - least : least;
        float weight = four ? tetraWeight : trilinear.x * trilinear.y * trilinear.z;

        const float3 toProbe = probePos - biasPos;
        const float dist = length(toProbe);
        const float3 dirToProbe = toProbe / max(dist, 1e-4);

        // Smooth backface weight (prevents light leaking from behind thin walls).
        const float wrap = (dot(dirToProbe, normal) + 1.0) * 0.5;
        weight *= wrap * wrap + 0.15;

        // Chebyshev visibility test from the probe's radial distance moments.
        const float2 visUv = DdgiAtlasUv(c, pCoord, -dirToProbe, kDdgiVisInterior, kDdgiVisTile, visSize);
        const float2 moments = visTex.SampleLevel(g_LinearClamp, visUv, 0).xy;
        if (dist > moments.x)
        {
            const float variance = max(abs(moments.y - moments.x * moments.x), 0.001);
            const float d = dist - moments.x;
            float cheb = variance / (variance + d * d);
            cheb = max(cheb * cheb * cheb, 0.05);
            weight *= cheb;
        }

        const float2 irrUv = DdgiAtlasUv(c, pCoord, normal, kDdgiIrrInterior, kDdgiIrrTile, irrSize);
        // Stored with perceptual gamma 2.0 (sqrt) for smooth bilinear blending.
        const float4 irrSample = irrTex.SampleLevel(g_LinearClamp, irrUv, 0);
        const float3 irr = irrSample.rgb * irrSample.rgb;

        weight = max(weight, 1e-5) * irrSample.a;  // T9.4: alpha 0 = probe stuck inside geometry (would leak dark)
        sumIrr += irr * weight;
        sumWeight += weight;
    }

    return float4((sumIrr / max(sumWeight, 1e-5)) * g_View.ddgiIntensity, sumWeight > 0.0 ? 1.0 : 0.0);
}

// T9.5: the finest cascade containing the point, cross-faded into the next one over its outermost
// cell. rgb is premultiplied by a; a < 1 past the last cascade (the caller adds sky * (1 - a)).
// In a cave (T26.10) the probes of the wider cascades stand outside of it: `known` is what remains of their light, and of the sky.
static const float kDdgiCaveLight = 0.03;
float4 SampleDdgi(float3 worldPos, float3 normal, float3 viewDir, bool four, out float known)
{
    known = lerp(1.0, kDdgiCaveLight, TerrainUnderLand(worldPos));
    float4 acc = 0.0;
    if (!DdgiValid()) return acc;
    const uint count = DdgiCascadeCount();
    [loop]
    for (uint c = 0; c < count && acc.a < 0.999; ++c)
    {
        const float w = DdgiCascadeWeight(c, worldPos);
        if (w <= 0.0) continue;
        const float4 s = SampleDdgiCascade(c, worldPos, normal, viewDir, four);
        const float k = (1.0 - acc.a) * w * s.a;  // all 8 probes off: fall through to the coarser cascade / sky
        acc += float4(s.rgb * (c > 0u ? k * known : k), k);
    }
    return acc;
}
float4 SampleDdgi(float3 worldPos, float3 normal, float3 viewDir)
{
    float known;
    return SampleDdgi(worldPos, normal, viewDir, false, known);
}

// Approximate isotropic irradiance for participating media: trilinear over the 8 surrounding
// probes, averaging the up and down directions, no visibility test (fog has no surface to
// leak through). About a third of the cost of two SampleDdgiCascade calls. Same rgb / a as SampleDdgi.
float4 SampleDdgiIsotropic(float3 worldPos, out float known)
{
    known = lerp(1.0, kDdgiCaveLight, TerrainUnderLand(worldPos));
    float4 acc = 0.0;
    if (!DdgiValid()) return acc;
    Texture2D<float4> irrTex = ResourceDescriptorHeap[g_View.ddgiIrradianceSrv];
    const float2 irrSize = DdgiAtlasSize(kDdgiIrrTile);
    const uint count = DdgiCascadeCount();
    [loop]
    for (uint c = 0; c < count && acc.a < 0.999; ++c)
    {
        const float cw = DdgiCascadeWeight(c, worldPos);
        if (cw <= 0.0) continue;
        const float3 rel = (worldPos - g_View.ddgiCascadeOrigin[c].xyz) / DdgiSpacing(c);
        const int3 maxBase = max(int3(g_View.ddgiDims.xyz) - 2, int3(0, 0, 0));
        const int3 base = clamp(int3(floor(rel)), int3(0, 0, 0), maxBase);
        const float3 alpha = saturate(rel - float3(base));
        float3 sum = 0.0;
        float wSum = 0.0;
        [unroll]
        for (uint i = 0; i < 8; ++i)
        {
            const uint3 offset = uint3(i & 1u, (i >> 1u) & 1u, (i >> 2u) & 1u);
            const uint3 pCoord = min(uint3(base) + offset, g_View.ddgiDims.xyz - 1u);
            const float3 tri = lerp(1.0 - alpha, alpha, float3(offset));
            const float4 up = irrTex.SampleLevel(g_LinearClamp, DdgiAtlasUv(c, pCoord, float3(0, 1, 0), kDdgiIrrInterior, kDdgiIrrTile, irrSize), 0);
            const float4 dn = irrTex.SampleLevel(g_LinearClamp, DdgiAtlasUv(c, pCoord, float3(0, -1, 0), kDdgiIrrInterior, kDdgiIrrTile, irrSize), 0);
            const float w = tri.x * tri.y * tri.z * up.a;  // T9.4: alpha 0 = Off probe
            sum += (up.rgb * up.rgb + dn.rgb * dn.rgb) * (0.5 * w);
            wSum += w;
        }
        const float k = wSum > 1e-5 ? (1.0 - acc.a) * cw : 0.0;
        acc += float4(sum / max(wSum, 1e-5) * (g_View.ddgiIntensity * (c > 0u ? k * known : k)), k);
    }
    return acc;
}

// Diffuse ambient (irradiance / pi): DDGI inside the cascades, sky light outside.
float3 DiffuseAmbient(float3 worldPos, float3 n, float3 v)
{
    float known;
    const float4 gi = SampleDdgi(worldPos, n, v, false, known);
    return gi.a < 0.999 ? gi.rgb + SkyIrradianceAt(worldPos, n) * (g_View.skyZenith.w * (1.0 - gi.a) * known) : gi.rgb;
}

#endif
