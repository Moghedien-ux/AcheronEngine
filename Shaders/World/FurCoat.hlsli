#ifndef ACHERON_WORLD_FUR_COAT_HLSLI
#define ACHERON_WORLD_FUR_COAT_HLSLI
// =====================================================================================
// T13.8: fur without strands, for characters further away than the ones with strands, and for rays. The skinning pass lifts
// the skin by the height of the fur (Skinning.hlsl), so shadows, rays and outlines need nothing else. Colour, direction and
// length come from the fur style, baked per vertex (world::furCoat). The light is that of the strands (FurShading.hlsli).
//
// The FurView of a coat: strands = its vertices, material = the skin below, width = side area of the hair per area of skin and
// metre of length, density = share of the coat (the rest shows as strands), volumeSrv = none.
// =====================================================================================
#include "Fur.hlsli"

static const uint kFurCoats = 8u;             // FurViews of coats follow those with strands (FurSystem::kMaxFurs)

struct FurCoat { float3 color; float density; float3 lie; float len; };     // lie: along tangent, bitangent and normal

// Number of the coat + 1, 0 = none. The bits belong to skinned instances only.
uint CoatOf(Instance inst) { return SkinVertexDelta(inst) != 0 ? inst.flags >> 20 : 0u; }

FurCoat DecodeCoat(uint2 v)
{
    FurCoat c;
    c.color   = FurColor(v.x);
    c.density = float(v.x >> 24) / 255.0;
    const float2 along = (float2(v.y & 1023u, (v.y >> 10) & 1023u) - 511.0) / 511.0;
    c.lie     = float3(along, sqrt(saturate(1.0 - dot(along, along))));
    c.len     = float(v.y >> 20) / 4095.0 * kFurMaxLength;
    return c;
}
float CoatHeight(FurCoat c) { return 0.30 * c.len * saturate(2.0 * c.density); }    // most of a strand lies

FurCoat CoatAt(FurView f, uint3 v, float3 l)
{
    StructuredBuffer<uint2> coat = ResourceDescriptorHeap[NonUniformResourceIndex(f.strands)];
    const FurCoat a = DecodeCoat(coat[v.x]), b = DecodeCoat(coat[v.y]), c = DecodeCoat(coat[v.z]);
    FurCoat o;
    o.color   = a.color * l.x + b.color * l.y + c.color * l.z;
    o.density = a.density * l.x + b.density * l.y + c.density * l.z;
    o.lie     = a.lie * l.x + b.lie * l.y + c.lie * l.z;
    o.len     = (a.len * l.x + b.len * l.y + c.len * l.z) * f.lengthScale;
    return o;
}

// Rays meet the coat of every furry thing, also of those with strands.
void CoatAtHit(Instance inst, uint3 v, float3 l, inout float3 albedo)
{
    const uint k = CoatOf(inst);
    [branch] if (k == 0u) return;
    const FurView f = LoadFur(kFurCoats + k - 1u);
    const FurCoat c = CoatAt(f, v, l);
    albedo = lerp(albedo, min(c.color * f.tint * 0.85, 0.92), smoothstep(0.02, 0.35, c.density));
}

float CoatHash(int3 c) { return FurHash(uint(c.x) * 73856093u ^ uint(c.y) * 19349663u ^ uint(c.z) * 83492791u); }
float CoatNoise(float3 q)
{
    const int3 i = int3(floor(q));
    float3 t = q - float3(i);
    t = t * t * (3.0 - 2.0 * t);
    const float4 a = float4(CoatHash(i), CoatHash(i + int3(1, 0, 0)), CoatHash(i + int3(0, 1, 0)), CoatHash(i + int3(1, 1, 0)));
    const float4 b = float4(CoatHash(i + int3(0, 0, 1)), CoatHash(i + int3(1, 0, 1)), CoatHash(i + int3(0, 1, 1)), CoatHash(i + int3(1, 1, 1)));
    const float4 z = lerp(a, b, t.z);
    return lerp(lerp(z.x, z.y, t.x), lerp(z.z, z.w, t.x), t.y);
}
// Noise drawn out along the hair, 0..1.
float CoatStreaks(float3 q, float3 d, float cell)
{
    const float3 at = q / cell;
    const float n = (CoatNoise(at - d * 1.0) + CoatNoise(at) + CoatNoise(at + d * 1.0)) / 3.0;
    return saturate((n - 0.5) * 2.4 + 0.5);
}
#endif
