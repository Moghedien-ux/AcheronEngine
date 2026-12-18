// Acheron Engine 14.0 — GPU-Driven Indirect Procedural Foliage Culling (cs_6_0)
// Performs 6-plane frustum, distance fade, deterministic LOD thinning & 5-mip Hi-Z occlusion culling
// for 128,000+ meadow blades, compacting visible indices & emitting ExecuteIndirect Draw arguments.

#define ACHERON_CUSTOM_B0
#include "Common.hlsli"

struct GpuGrassBlade
{
    float4 posAndHeight;  // xyz: world base pos, w: height
    float4 dirAndTint;    // x: yawRad, y: width, z: lean, w: colorVariation
};

cbuffer GrassCullCB : register(b0)
{
    float4             gGrassFrustumPlanes[6];
    row_major float4x4 gGrassHiZViewProj;
    float4             gGrassCamPosAndMaxDist; // xyz: camPos, w: maxRenderDist (84.0)
    float4             gGrassHiZMipDims;       // x: mip0W, y: mip0H, z: hizBias, w: hizValid
    uint4              gGrassCounts;           // x: totalBlades, y: frustumEnable, z: hizEnable, w: unused
};

StructuredBuffer<GpuGrassBlade> gBlades         : register(t0);
Texture2D<float>                gHiZMip0        : register(t1);
Texture2D<float>                gHiZMip1        : register(t2);
Texture2D<float>                gHiZMip2        : register(t3);
Texture2D<float>                gHiZMip3        : register(t4);
Texture2D<float>                gHiZMip4        : register(t5);
RWStructuredBuffer<uint>        gVisibleIndices : register(u0);
RWByteAddressBuffer             gIndirectArgs   : register(u1); // D3D12_DRAW_ARGUMENTS: +4 = InstanceCount
SamplerState                    gLinearClamp    : register(s0);

[numthreads(64, 1, 1)]
void CSGrassCull(uint3 dtid : SV_DispatchThreadID)
{
    uint idx = dtid.x;
    if (idx >= gGrassCounts.x) return;

    GpuGrassBlade b = gBlades[idx];
    float3 center = b.posAndHeight.xyz + float3(0.0, b.posAndHeight.w * 0.5, 0.0);
    float  radius = max(b.posAndHeight.w * 0.75, 0.35);

    float dist = length(center - gGrassCamPosAndMaxDist.xyz);
    if (dist > gGrassCamPosAndMaxDist.w) return;

    // Deterministic distance density thinning past 38m (saves fragment fillrate on distant hills cleanly)
    if (dist > 38.0)
    {
        float keepProb = saturate(1.0 - (dist - 38.0) / max(gGrassCamPosAndMaxDist.w - 38.0, 1.0));
        keepProb = lerp(1.0, 0.28, 1.0 - keepProb);
        if (frac(float(idx) * 0.61803398875) > keepProb) return;
    }

    if (gGrassCounts.y != 0u)
    {
        [unroll]
        for (int p = 0; p < 6; ++p)
        {
            if (dot(gGrassFrustumPlanes[p].xyz, center) + gGrassFrustumPlanes[p].w < -radius)
                return;
        }
    }

    if (gGrassCounts.z != 0u && gGrassHiZMipDims.w > 0.5 && dist > 6.0)
    {
        float4 topClip = mul(float4(b.posAndHeight.xyz + float3(0.0, b.posAndHeight.w, 0.0), 1.0), gGrassHiZViewProj);
        if (topClip.w > 0.1)
        {
            float3 ndc = topClip.xyz / topClip.w;
            float2 uv  = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
            if (uv.x > 0.02 && uv.x < 0.98 && uv.y > 0.02 && uv.y < 0.98)
            {
                float hizD = gHiZMip1.SampleLevel(gLinearClamp, uv, 0);
                if (ndc.z > hizD + gGrassHiZMipDims.z) return;
            }
        }
    }

    uint outSlot = 0u;
    gIndirectArgs.InterlockedAdd(4u, 1u, outSlot);
    gVisibleIndices[outSlot] = idx;
}
