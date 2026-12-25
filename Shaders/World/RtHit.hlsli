#ifndef ACHERON_RT_HIT_HLSLI
#define ACHERON_RT_HIT_HLSLI
// =====================================================================================
// Diffuse shading of an inline-ray hit: sun with a shadow ray, nearby local lights and the
// DDGI bounce. Shared by the DDGI probe rays (Ddgi.hlsl) and the short-range GI rays (Ssgi.hlsl).
// =====================================================================================
#include "TextureStreaming.hlsli"
#include "RtCutout.hlsli"
#include "DdgiCommon.hlsli"
#include "ManyLights.hlsli"
#include "Terrain.hlsli"
#include "FurCoat.hlsli"
#include "Weather.hlsli"

static const float kPi = 3.14159265;

static const uint kRtMaskShadow = 2u;  // T26.8: things that cast no shadow are not in it

bool TraceShadowRay(RaytracingAccelerationStructure tlas, float3 origin, float3 dir, float tMax)
{
    RayDesc ray;
    ray.Origin    = origin;
    ray.Direction = dir;
    ray.TMin      = 0.02;
    ray.TMax      = tMax;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(tlas, RAY_FLAG_NONE, kRtMaskShadow, ray);
    TRACE_RAY(q)
    return q.CommittedStatus() == COMMITTED_NOTHING;
}

// T9.7: irradiance from the light grid at a ray hit: 8 stratified candidates resampled to one light, one shadow
// ray. Unbiased over frames, and the cost does not depend on the number of lights.
float3 GridLightAtHit(RaytracingAccelerationStructure tlas, float3 P, float3 n, uint rng)
{
    const uint2 cell = LgLookup(P);
    if (cell.y == 0u) return 0.0;
    StructuredBuffer<Light> lights = ResourceDescriptorHeap[g_View.lightSrv];
    StructuredBuffer<uint> list    = ResourceDescriptorHeap[g_View.lightListSrv];
    const uint candidates = min(cell.y, 8u);
    const float stride = float(cell.y) / float(candidates);
    float wSum = 0.0, target = 0.0;
    float3 irradiance = 0.0, dir = 0.0;
    float rayLength = 0.0;
    for (uint i = 0; i < candidates; ++i)
    {
        const uint k = min(uint((float(i) + MlRand(rng)) * stride), cell.y - 1u);
        const Light L = lights[list[cell.x + k]];
        const LightSample ls = SampleLight(L, float2(MlRand(rng), MlRand(rng)), P);
        const float3 e = ls.radiance * saturate(dot(n, ls.dir));
        const float w = MlLuma(e) * stride;
        wSum += w;
        if (w > 0.0 && MlRand(rng) * wSum < w)
        {
            irradiance = e;
            target     = w / stride;
            dir        = ls.dir;
            rayLength  = max(LightRayLength(L, ls.dist) - 0.04 * saturate(dot(n, ls.dir)), 0.021);  // the origin moves 0.04 along n
        }
    }
    if (target <= 0.0 || !TraceShadowRay(tlas, P + n * 0.04, dir, rayLength)) return 0.0;
    return irradiance * (wSum / target);
}

uint HitSeed(uint primIdx, float2 bary, float hitT)
{
    return MlHash(primIdx + MlHash(asuint(bary.x) + MlHash(asuint(bary.y) + MlHash(asuint(hitT) + g_View.frameIndex))));
}

// Fetches hit surface attributes and evaluates direct + multi-bounce diffuse radiance.
// diffuseMetal: share of a metal's base colour that still counts as diffuse (hits have no specular of their own).
// envSpecular: the probe light also feeds the surface's ambient highlight (metals live on it).
// ambientScale: weight of the probe bounce. emitterScale: EmitterScale.
float3 ShadeHit(RaytracingAccelerationStructure tlas, uint instanceId, uint primIdx, float2 bary, bool frontFace, float3 rayOrigin, float3 rayDir, float hitT,
                float diffuseMetal, bool envSpecular, float ambientScale, float2 emitterScale)
{
    StructuredBuffer<Instance> instances = ResourceDescriptorHeap[g_View.instanceSrv];
    StructuredBuffer<MeshInfo> meshes    = ResourceDescriptorHeap[g_View.meshSrv];
    StructuredBuffer<Material> materials = ResourceDescriptorHeap[g_View.materialSrv];
    StructuredBuffer<Vertex> vertices    = ResourceDescriptorHeap[g_View.vertexSrv];
    ByteAddressBuffer indices            = ResourceDescriptorHeap[g_View.indexSrv];

    const Instance inst = instances[instanceId];
    const MeshInfo mesh = meshes[RayMesh(inst)];
    const uint baseIdx = (mesh.firstIndex + primIdx * 3u) * 4u;
    const uint i0 = indices.Load(baseIdx);
    const uint i1 = indices.Load(baseIdx + 4u);
    const uint i2 = indices.Load(baseIdx + 8u);
    const uint vBase = uint(int(mesh.baseVertex) + SkinVertexDelta(inst));
    const Vertex v0 = vertices[vBase + i0];
    const Vertex v1 = vertices[vBase + i1];
    const Vertex v2 = vertices[vBase + i2];

    const float w0 = 1.0 - bary.x - bary.y;
    const float3 localN = v0.normal * w0 + v1.normal * bary.x + v2.normal * bary.y;
    float3 n = normalize(TransformNormal(inst, localN));
    if (!frontFace) n = -n;
    const float2 uv = v0.uv * w0 + v1.uv * bary.x + v2.uv * bary.y;
    const float3 hitPos = rayOrigin + rayDir * hitT;

    const Material mat = materials[inst.material];
    float3 albedo = mat.baseColor.rgb;
    if ((inst.flags & kInstanceTerrain) != 0u) albedo *= TerrainMeanAlbedo(v0.tangent * w0 + v1.tangent * bary.x + v2.tangent * bary.y);
    else if ((mat.flags & 1u) != 0u)
    {
        float4 sp = float4(0.6, 0.2, 0.15, 0.05);
        if (mat.baseColorTex != kInvalidIndex)
        {
            Texture2D<float4> tex = ResourceDescriptorHeap[NonUniformResourceIndex(mat.baseColorTex)];
            const float finest = StreamCoarseClamp(mat.baseColorSlot);
            if (finest >= 0.0) sp = tex.SampleLevel(g_LinearWrap, uv, max(2.0, finest));
        }
        const float wSum = max(sp.r + sp.g + sp.b + sp.a, 1e-4);
        albedo = (float3(0.18, 0.42, 0.12) * sp.r + float3(0.38, 0.35, 0.31) * sp.g +
                  float3(0.34, 0.23, 0.14) * sp.b + float3(0.88, 0.92, 0.97) * sp.a) / wSum;
    }
    else if (mat.baseColorTex != kInvalidIndex)
    {
        Texture2D<float4> tex = ResourceDescriptorHeap[NonUniformResourceIndex(mat.baseColorTex)];
        const float finest = StreamCoarseClamp(mat.baseColorSlot);
        if (finest >= 0.0) albedo *= tex.SampleLevel(g_LinearWrap, uv * mat.uvScale, max(3.0, finest)).rgb;
    }

    CoatAtHit(inst, uint3(i0, i1, i2), float3(w0, bary), albedo);
    if (g_View.weatherParams.x > 0.0)
        ApplyWetnessDarkening(hitPos, n, ((inst.flags & kInstanceTerrain) != 0u || (mat.flags & 1u) != 0u) ? 0.72 : mat.porosity, albedo);

    ApplyCoverAtHit(hitPos, n, (inst.flags & 512u) != 0u ? mat.layerWeight * 0.4 : mat.layerWeight, albedo);

    // Emissive surfaces in the light list are sampled directly at the receiver: their glow must not arrive twice.
    float3 rad = mat.emissive * EmitterScale(inst.flags, emitterScale);
    const float3 diffuseBrdf = albedo * (1.0 - mat.metallic * (1.0 - diffuseMetal)) / kPi;

    // Direct sun with hardware RT shadow ray
    if (g_View.sunDirection.w > 0.0)
    {
        const float nl = saturate(dot(n, g_View.sunDirection.xyz));
        if (nl > 0.0)
        {
            const bool lit = TraceShadowRay(tlas, hitPos + n * 0.04, g_View.sunDirection.xyz, 1000.0);
            if (lit) rad += diffuseBrdf * g_View.sunColor.rgb * nl * CloudShadow(hitPos);
        }
    }

    // Local lights: one resampled from the grid (many lights), else a bounded loop
    if (g_View.lightGridSrv != kInvalidIndex)
    {
        rad += diffuseBrdf * GridLightAtHit(tlas, hitPos, n, HitSeed(primIdx, bary, hitT));
    }
    else if (g_View.lightCount > 0 && g_View.lightSrv != kInvalidIndex)
    {
        StructuredBuffer<Light> lights = ResourceDescriptorHeap[g_View.lightSrv];
        const uint count = min(g_View.lightCount, 16u);
        for (uint k = 0; k < count; ++k)
        {
            const Light L = lights[k];
            if (IsStrike(L)) continue;
            const float3 toL = L.position - hitPos;
            const float d2 = max(dot(toL, toL), 1e-4);
            if (d2 >= L.range * L.range) continue;
            if (AreaLight(L))
            {
                const float side = -dot(toL, L.direction);
                if (side <= 0.0 && L.spotScale > 0.0) continue;
                const AreaShape a = AreaShapeOf(L);
                rad += diffuseBrdf * L.color * (kPi * AreaDiffuse(AreaFormFactor(L, a, hitPos), n) * a.radiance * LightWindow(d2, L.range));
                continue;
            }
            const float3 l = toL * rsqrt(d2);
            const float nl = saturate(dot(n, l));
            if (nl <= 0.0) continue;
            const float win = saturate(1.0 - pow(d2 / (L.range * L.range), 2.0));
            float atten = win * win / d2;
            rad += diffuseBrdf * L.color * LightBeam(L, hitPos, -l) * (nl * atten);
        }
    }

    // Infinite-bounce diffuse feedback from previous frame's DDGI probes
    const float3 bounce = DiffuseAmbient(hitPos, n, -rayDir);
    float3 ambientAlbedo = albedo * (1.0 - mat.metallic);
    if (envSpecular)
    {
        const float3 f0 = lerp(0.04.xxx, albedo, mat.metallic);
        ambientAlbedo += f0 + (max(1.0 - mat.roughness, f0) - f0) * pow(1.0 - saturate(-dot(n, rayDir)), 5.0);
    }
    rad += bounce * ambientAlbedo * ambientScale;
    return min(rad, 40.0.xxx);  // clamp fireflies
}

float3 ShadeRayHit(RaytracingAccelerationStructure tlas, uint instanceId, uint primIdx, float2 bary, bool frontFace, float3 rayOrigin, float3 rayDir, float hitT)
{
    return ShadeHit(tlas, instanceId, primIdx, bary, frontFace, rayOrigin, rayDir, hitT, 0.0, false, 0.72, 0.0);
}

// T9.8: a surface seen in a reflection. Metals there get a diffuse stand-in for what they reflect themselves.
float3 ShadeReflectionHit(RaytracingAccelerationStructure tlas, uint instanceId, uint primIdx, float2 bary, bool frontFace, float3 rayOrigin, float3 rayDir, float hitT, float2 emitterScale)
{
    return ShadeHit(tlas, instanceId, primIdx, bary, frontFace, rayOrigin, rayDir, hitT, 0.5, true, 1.0, emitterScale);
}

#endif
