#ifndef ACHERON_MANY_LIGHTS_HLSLI
#define ACHERON_MANY_LIGHTS_HLSLI
// =====================================================================================
// T9.7 many lights: the world-space light grid and light sampling, shared by the ReSTIR passes
// (ReStir.hlsl) and by everything that shades a ray hit (RtHit.hlsli, RtReflections.hlsl).
// Grid: 4 nested levels of 32 x 12 x 32 cells centred on the camera, cells of 8 / 16 / 32 / 64 m.
// Each cell lists every light whose range touches it (built by LightGrid.hlsl); a point uses the
// finest level that contains it. Lights: local point / spot / area lights, then emissive triangles.
// =====================================================================================
#include "WorldShared.hlsli"
#include "AreaLights.hlsli"

static const int3 kLgDim           = int3(32, 12, 32);
static const uint kLgLevels        = 4u;
static const uint kLgCellsPerLevel = 32u * 12u * 32u;
static const uint kLgCells         = kLgCellsPerLevel * kLgLevels;  // == kLightGridCells in ManyLights.cpp
static const float kLgCellSize     = 8.0;
static const uint kLgListCapacity  = 1u << 21;                      // == kLightListCapacity in ManyLights.cpp

static const uint kLightTypeTriangle = 3u;         // emissive triangle: position = centroid, edges in direction / spot fields
static const uint kInstanceEmissiveLight = 1024u;  // Instance.flags bit10: its triangles are in the light list, GI rays must not add its emission again

// This instance's glow already arrives as a sampled light.
bool SampledEmitter(uint instanceFlags)
{
    return (instanceFlags & kInstanceAreaSource) != 0u || ((instanceFlags & kInstanceEmissiveLight) != 0u && g_View.lightGridSrv != kInvalidIndex);
}

// Share of its glow that a reflection or GI ray keeps. scale: x = in the light list as triangles, y = shows an area light.
float EmitterScale(uint instanceFlags, float2 scale)
{
    return !SampledEmitter(instanceFlags) ? 1.0 : (instanceFlags & kInstanceAreaSource) != 0u ? scale.y : scale.x;
}

float LgCell(uint level) { return kLgCellSize * float(1u << level); }

int3 LgOrigin(uint level)  // lowest cell of the level, in world cell units
{
    return int3(floor(g_View.cameraPos.xyz / LgCell(level))) - kLgDim / 2;
}

uint LgIndex(uint level, int3 c)
{
    return level * kLgCellsPerLevel + uint(c.x + kLgDim.x * (c.y + kLgDim.y * c.z));
}

// (first, count) of the light list around a world position; count 0 outside the grid.
uint2 LgLookup(float3 p)
{
    StructuredBuffer<uint2> grid = ResourceDescriptorHeap[g_View.lightGridSrv];
    for (uint level = 0; level < kLgLevels; ++level)
    {
        const int3 c = int3(floor(p / LgCell(level))) - LgOrigin(level);
        if (all(c >= 0) && all(c < kLgDim)) return grid[LgIndex(level, c)];
    }
    return 0;
}

// ---- random numbers (PCG; Jarzynski & Olano 2020) -------------------------------------------
uint MlHash(uint v)
{
    const uint s = v * 747796405u + 2891336453u;
    const uint w = ((s >> ((s >> 28u) + 4u)) ^ s) * 277803737u;
    return (w >> 22u) ^ w;
}

float MlRand(inout uint state)
{
    state = state * 747796405u + 2891336453u;
    const uint w = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return float(((w >> 22u) ^ w) >> 8) * (1.0 / 16777216.0);
}

// ---- light sampling -------------------------------------------------------------------------
struct LightSample
{
    float3 dir;       // towards the light
    float dist;
    float3 radiance;  // incoming, all geometry and pdf terms included: outgoing = brdf * nl * radiance
};

// A point on the light seen from P. uv picks the point on a triangle / area light (ignored by point / spot lights).
LightSample SampleLight(Light L, float2 uv, float3 P)
{
    LightSample s;
    const float3 e1 = L.direction, e2 = float3(L.spotScale, L.spotOffset, L.pad.x);
    float3 target = L.position;
    if (L.type == kLightTypeTriangle)
    {
        const float su = sqrt(uv.x);
        target += e1 * (su * (1.0 - uv.y) - 1.0 / 3.0) + e2 * (su * uv.y - 1.0 / 3.0);
    }
    const bool area = AreaLight(L);
    if (area)
    {
        const AreaShape a = AreaShapeOf(L);
        const float r = sqrt(uv.x), phi = 2.0 * kArPi * uv.y;
        const float2 q = L.type == kLightTypeDisk ? r * float2(cos(phi), sin(phi)) : uv * 2.0 - 1.0;
        target += a.x * q.x + a.y * q.y;
    }
    const float3 toL = target - P;
    const float d2 = max(dot(toL, toL), 1e-4);
    s.dist = sqrt(d2);
    s.dir  = toL / s.dist;
    const float3 toC = L.position - P;
    const float w2 = (L.type == kLightTypeTriangle || area ? dot(toC, toC) : d2) / (L.range * L.range);
    const float window = saturate(1.0 - w2 * w2);
    float atten = window * window;
    float3 beam = 1.0;
    if (L.type == kLightTypeTriangle)
    {
        const float3 c = cross(e1, e2);  // 2 * area * normal, pointing out of the emitting side
        atten *= 0.5 * max(-dot(s.dir, c), 0.0) / max(d2, 1e-3);
    }
    else if (area) atten *= AreaEmission(L, s.dir) / max(d2, 1e-3);
    else
    {
        atten /= d2;
        beam = LightBeam(L, P, -s.dir);
    }
    s.radiance = L.color * beam * atten;
    return s;
}

// Shadow ray length: stop short of the light's own geometry.
float LightRayLength(Light L, float dist)
{
    return max(L.type >= kLightTypeTriangle ? dist * 0.998 - 0.01 : dist - 0.05, 0.021);
}

float MlLuma(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }

#endif
