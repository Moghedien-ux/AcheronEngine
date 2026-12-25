// =====================================================================================
// T9.7 many-light direct lighting: reservoir-based spatiotemporal importance resampling (Bitterli et
// al. 2020, "Spatiotemporal Reservoir Resampling for Real-Time Ray Tracing with Dynamic Direct
// Lighting"), one shadow ray per pixel at render resolution.
//   RestirTemporalCS   8 stratified light candidates from the light grid + last frame's reservoir
//   RestirSpatialCS    neighbours' reservoirs, the shadow ray, and the noisy diffuse / specular signals
//   RestirReferenceCS  debug: every light of the cell with its own shadow ray (ground truth)
//   RestirCompositeCS  denoised signals * material, added to the lit colour
// The material resolve writes the surface it shaded, so normal maps, layers and decals are included:
//   surface: RG32_UINT  x = octahedral shading normal 16+16, y = octahedral face normal 11+11, roughness 10
//   albedo:  RGBA8      sqrt(base colour), metallic
// Reservoir (RG32_UINT): x = light index 16, uv 8+8; y = W (half float) 16, M 6, view depth (log2) 10.
// =====================================================================================
#include "GiCommon.hlsli"
#include "RtHit.hlsli"
#include "ReStirCommon.hlsli"

static const uint kRsCandidates = 8u;
static const float kRsMaxM = 10.0;  // temporal history cap, in frames: longer reuse correlates into blotches
static const uint kRsNoLight = 0xFFFFu;

struct RsSurface
{
    float3 P;         // world position
    float z;          // view depth, 0 = sky
    float3 n, ng, v;  // shading normal, face normal, to the camera
    float roughness, metallic;
    float3 albedo, f0;
};

struct Reservoir
{
    uint light;
    float2 uv;
    float W, M, z;
};

uint2 RsPack(Reservoir r)
{
    const uint2 uv = uint2(saturate(r.uv) * 255.0 + 0.5);
    return uint2(r.light | (uv.x << 16) | (uv.y << 24), f32tof16(min(r.W, 65000.0)) | (uint(min(r.M, 63.0) + 0.5) << 16) | RsPackZ(r.z));
}

Reservoir RsUnpack(uint2 p)
{
    Reservoir r;
    r.light = p.x & 0xFFFFu;
    r.uv    = float2((p.x >> 16) & 0xFFu, p.x >> 24) / 255.0;
    r.W     = f16tof32(p.y & 0xFFFFu);
    r.M     = float((p.y >> 16) & 63u);
    r.z     = RsUnpackZ(p.y);
    return r;
}

RsSurface RsLoad(int2 px, Texture2D<uint2> surfTex, Texture2D<float4> albedoTex, Texture2D<float> depth)
{
    RsSurface s = (RsSurface)0;
    const float d = depth.Load(int3(px, 0));
    if (d <= 0.0) return s;
    s.z = GiViewZ(d);
    const float3 rel = GiRay(float2(px) + 0.5) * s.z;
    s.P = rel + g_View.cameraPos.xyz;
    s.v = -normalize(rel);
    const uint2 packed = surfTex.Load(int3(px, 0));
    s.n  = RsNormal(packed.x);
    s.ng = RsFaceNormal(packed.y);
    s.roughness = RsRoughness(packed.y);
    const float4 a = albedoTex.Load(int3(px, 0));
    s.albedo   = a.rgb * a.rgb;
    s.metallic = a.a;
    s.f0 = lerp(0.04.xxx, s.albedo, s.metallic);
    return s;
}

// Diffuse (without albedo) and specular response to unit radiance from l, n.l included. Same lobes as Brdf().
void RsBrdf(RsSurface s, float3 l, out float3 diffuse, out float3 specular)
{
    diffuse = 0.0;
    specular = 0.0;
    const float nl = dot(s.n, l);
    if (nl <= 0.0 || dot(s.ng, l) <= 0.0) return;
    const float3 h = normalize(s.v + l);
    const float nv = max(dot(s.n, s.v), 1e-4), nh = saturate(dot(s.n, h)), vh = saturate(dot(s.v, h));
    const float a = s.roughness * s.roughness, a2 = a * a;
    const float dd = nh * nh * (a2 - 1.0) + 1.0;
    const float D = a2 / (kPi * dd * dd);
    const float V = 0.5 / max(nl * sqrt(nv * nv * (1.0 - a2) + a2) + nv * sqrt(nl * nl * (1.0 - a2) + a2), 1e-5);
    const float3 F = s.f0 + (1.0 - s.f0) * pow(1.0 - vh, 5.0);
    diffuse  = (1.0 - F) * (nl / kPi);
    specular = D * V * F * nl;
}

// Target function: luminance the light adds to this pixel when nothing blocks it.
float RsTarget(RsSurface s, uint light, float2 uv)
{
    StructuredBuffer<Light> lights = ResourceDescriptorHeap[g_View.lightSrv];
    const Light L = lights[light];
    const LightSample ls = SampleLight(L, uv, s.P);
    if (all(ls.radiance <= 0.0)) return 0.0;
    float3 d, sp;
    RsBrdf(s, ls.dir, d, sp);
    sp *= LightSpecular(L, s.roughness);
    return MlLuma((d * s.albedo * (1.0 - s.metallic) + sp) * ls.radiance);
}

// push: [1] surface SRV  [2] albedo SRV  [3] depth SRV  [4] velocity SRV  [5] previous reservoir SRV
//       [6] previous surface SRV  [7] reservoir UAV  [8] 1 = history valid
[numthreads(8, 8, 1)]
void RestirTemporalCS(uint3 id : SV_DispatchThreadID)
{
    const int2 px = int2(id.xy);
    if (any(px >= int2(g_View.viewport))) return;
    Texture2D<uint2> surfTex    = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float4> albedoTex = ResourceDescriptorHeap[PushU(2)];
    Texture2D<float> depth      = ResourceDescriptorHeap[PushU(3)];
    RWTexture2D<uint2> outRes   = ResourceDescriptorHeap[PushU(7)];
    Reservoir r = (Reservoir)0;
    r.light = kRsNoLight;
    const RsSurface s = RsLoad(px, surfTex, albedoTex, depth);
    if (s.z <= 0.0)
    {
        outRes[px] = RsPack(r);
        return;
    }
    r.z = s.z;
    uint rng = MlHash(uint(px.x) + MlHash(uint(px.y) + MlHash(g_View.frameIndex)));

    // Candidates: strata over the cell's list. A short list is taken whole.
    StructuredBuffer<uint> list = ResourceDescriptorHeap[g_View.lightListSrv];
    const uint2 cell = LgLookup(s.P);
    const uint candidates = min(cell.y, kRsCandidates);
    const float stride = float(cell.y) / float(max(candidates, 1u));
    float wSum = 0.0, target = 0.0;
    for (uint i = 0; i < candidates; ++i)
    {
        const uint k = cell.y <= kRsCandidates ? i : min(uint((float(i) + MlRand(rng)) * stride), cell.y - 1u);
        const uint li = list[cell.x + k];
        // The reservoir keeps 8 bits per coordinate: evaluate exactly the point it can store.
        const float2 uv = floor(float2(MlRand(rng), MlRand(rng)) * 255.99) / 255.0;
        const float p = RsTarget(s, li, uv);
        const float w = p * stride;
        wSum += w;
        if (w > 0.0 && MlRand(rng) * wSum < w)
        {
            r.light = li;
            r.uv    = uv;
            target  = p;
        }
    }
    float M = 1.0;

    // Last frame's reservoir at this surface, its shadow ray included (W = 0 when it was blocked).
    if (PushU(8) != 0u)
    {
        Texture2D<float2> velocity = ResourceDescriptorHeap[PushU(4)];
        Texture2D<uint2> prevRes   = ResourceDescriptorHeap[PushU(5)];
        Texture2D<uint2> prevSurf  = ResourceDescriptorHeap[PushU(6)];
        const float2 vel = velocity.Load(int3(px, 0));
        const int2 pp = int2(floor(float2(px) + 0.5 + vel * g_View.viewport));
        if (all(pp >= 0) && all(pp < int2(g_View.viewport)))
        {
            const Reservoir h = RsUnpack(prevRes.Load(int3(pp, 0)));
            const float zPrev = mul(float4(s.P, 1.0), g_View.prevViewProj).w;
            if (h.z > 0.0 && abs(h.z - zPrev) < 0.1 * zPrev && dot(RsFaceNormal(prevSurf.Load(int3(pp, 0)).y), s.ng) > 0.8)
            {
                const float hm = min(h.M, kRsMaxM);
                M += hm;
                if (h.light < g_View.manyLightCount && h.W > 0.0)
                {
                    const float p = RsTarget(s, h.light, h.uv);
                    const float w = p * h.W * hm;
                    wSum += w;
                    if (w > 0.0 && MlRand(rng) * wSum < w)
                    {
                        r.light = h.light;
                        r.uv    = h.uv;
                        target  = p;
                    }
                }
            }
        }
    }
    r.M = M;
    r.W = target > 0.0 ? wSum / (M * target) : 0.0;
    outRes[px] = RsPack(r);
}

float RsShadow(RsSurface s, Light L, LightSample ls)
{
    RaytracingAccelerationStructure tlas = ResourceDescriptorHeap[g_View.tlasSrv];
    const float offset = 0.01 + 0.0015 * s.z;  // the error of a position from depth grows with distance
    // The offset moves the ray towards the light: without shortening it by as much it ends behind the light's own surface.
    return TraceShadowRay(tlas, s.P + s.ng * offset, ls.dir, max(LightRayLength(L, ls.dist) - offset * saturate(dot(s.ng, ls.dir)), 0.021)) ? 1.0 : 0.0;
}

// push: [1] surface SRV  [2] albedo SRV  [3] depth SRV  [4] reservoir SRV  [5] final reservoir UAV
//       [6] diffuse UAV  [7] specular UAV  [8] spatial neighbours  [9] 1 = shadow rays for the neighbours' weights
[numthreads(8, 8, 1)]
void RestirSpatialCS(uint3 id : SV_DispatchThreadID)
{
    const int2 px = int2(id.xy);
    const int2 size = int2(g_View.viewport);
    if (any(px >= size)) return;
    Texture2D<uint2> surfTex    = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float4> albedoTex = ResourceDescriptorHeap[PushU(2)];
    Texture2D<float> depth      = ResourceDescriptorHeap[PushU(3)];
    Texture2D<uint2> resTex     = ResourceDescriptorHeap[PushU(4)];
    RWTexture2D<uint2> outRes   = ResourceDescriptorHeap[PushU(5)];
    RWTexture2D<float4> outDiff = ResourceDescriptorHeap[PushU(6)];
    RWTexture2D<float4> outSpec = ResourceDescriptorHeap[PushU(7)];
    Reservoir r = RsUnpack(resTex.Load(int3(px, 0)));
    const RsSurface s = RsLoad(px, surfTex, albedoTex, depth);
    if (s.z <= 0.0)
    {
        outRes[px]  = RsPack(r);
        outDiff[px] = 0.0;
        outSpec[px] = 0.0;
        return;
    }
    r.z = s.z;
    uint rng = MlHash(uint(px.x) + MlHash(uint(px.y) + MlHash(g_View.frameIndex ^ 0x5bd1e995u)));

    float target = r.light < g_View.manyLightCount && r.W > 0.0 ? RsTarget(s, r.light, r.uv) : 0.0;
    float wSum = target * r.W * r.M;
    const float ownM = r.M;
    int2 used[3];
    float usedM[3];
    uint usedCount = 0;
    const uint neighbours = min(PushU(8), 3u);
    const float angle0 = MlRand(rng) * 6.2831853;
    for (uint i = 0; i < neighbours; ++i)
    {
        const float a = angle0 + 2.3999632 * float(i);
        const float radius = 3.0 + 21.0 * sqrt(MlRand(rng));
        const int2 q = px + int2(round(float2(cos(a), sin(a)) * radius));
        if (any(q < 0) || any(q >= size)) continue;
        const Reservoir n = RsUnpack(resTex.Load(int3(q, 0)));
        if (n.z <= 0.0 || abs(n.z - s.z) > 0.1 * s.z || dot(RsFaceNormal(surfTex.Load(int3(q, 0)).y), s.ng) < 0.9) continue;
        used[usedCount]  = q;
        usedM[usedCount] = n.M;
        ++usedCount;
        if (n.light >= g_View.manyLightCount || n.W <= 0.0) continue;
        const float p = RsTarget(s, n.light, n.uv);
        const float w = p * n.W * n.M;
        wSum += w;
        if (w > 0.0 && MlRand(rng) * wSum < w)
        {
            r.light = n.light;
            r.uv    = n.uv;
            target  = p;
        }
    }
    r.M = ownM;
    for (uint k = 0; k < usedCount; ++k) r.M += usedM[k];
    r.M = min(r.M, kRsMaxM);

    float3 diffuse = 0.0, specular = 0.0;
    r.W = 0.0;
    if (target > 0.0)
    {
        StructuredBuffer<Light> lights = ResourceDescriptorHeap[g_View.lightSrv];
        const Light L = lights[r.light];
        const LightSample ls = SampleLight(L, r.uv, s.P);
        if (RsShadow(s, L, ls) > 0.0)
        {
            // Only pixels that could have produced this sample count towards its weight (Bitterli 2020, algorithm 6).
            // Reservoirs carry visibility, so "could have" includes an unblocked light: without these rays the lit
            // side of every shadow edge goes dark.
            float Z = ownM;
            for (uint j = 0; j < usedCount; ++j)
            {
                const RsSurface q = RsLoad(used[j], surfTex, albedoTex, depth);
                if (RsTarget(q, r.light, r.uv) > 0.0 && (PushU(9) == 0u || RsShadow(q, L, SampleLight(L, r.uv, q.P)) > 0.0)) Z += usedM[j];
            }
            r.W = wSum / (Z * target);
            RsBrdf(s, ls.dir, diffuse, specular);
            specular *= LightSpecular(L, s.roughness);
            diffuse  *= ls.radiance * r.W;
            specular *= ls.radiance * r.W;
        }
    }
    outRes[px]  = RsPack(r);
    outDiff[px] = float4(diffuse, 0.0);
    outSpec[px] = float4(specular / RsSpecularAlbedo(s.f0, s.roughness, saturate(dot(s.n, s.v))), 0.0);
}

// Ground truth for verification: same bindings as RestirSpatialCS, every light of the cell, one ray each.
[numthreads(8, 8, 1)]
void RestirReferenceCS(uint3 id : SV_DispatchThreadID)
{
    const int2 px = int2(id.xy);
    if (any(px >= int2(g_View.viewport))) return;
    Texture2D<uint2> surfTex    = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float4> albedoTex = ResourceDescriptorHeap[PushU(2)];
    Texture2D<float> depth      = ResourceDescriptorHeap[PushU(3)];
    Texture2D<uint2> resTex     = ResourceDescriptorHeap[PushU(4)];
    RWTexture2D<uint2> outRes   = ResourceDescriptorHeap[PushU(5)];
    RWTexture2D<float4> outDiff = ResourceDescriptorHeap[PushU(6)];
    RWTexture2D<float4> outSpec = ResourceDescriptorHeap[PushU(7)];
    outRes[px] = resTex.Load(int3(px, 0));
    const RsSurface s = RsLoad(px, surfTex, albedoTex, depth);
    float3 diffuse = 0.0, specular = 0.0;
    if (s.z > 0.0)
    {
        StructuredBuffer<Light> lights = ResourceDescriptorHeap[g_View.lightSrv];
        StructuredBuffer<uint> list    = ResourceDescriptorHeap[g_View.lightListSrv];
        uint rng = MlHash(uint(px.x) + MlHash(uint(px.y) + MlHash(g_View.frameIndex)));
        const uint2 cell = LgLookup(s.P);
        for (uint k = 0; k < cell.y; ++k)
        {
            const Light L = lights[list[cell.x + k]];
            const LightSample ls = SampleLight(L, float2(MlRand(rng), MlRand(rng)), s.P);
            float3 d, sp;
            RsBrdf(s, ls.dir, d, sp);
            if (all(ls.radiance <= 0.0) || all(d + sp <= 0.0) || RsShadow(s, L, ls) <= 0.0) continue;
            sp *= LightSpecular(L, s.roughness);
            diffuse  += d * ls.radiance;
            specular += sp * ls.radiance;
        }
        specular /= RsSpecularAlbedo(s.f0, s.roughness, saturate(dot(s.n, s.v)));
    }
    outDiff[px] = float4(diffuse, 0.0);
    outSpec[px] = float4(specular, 0.0);
}

// push: [1] surface SRV  [2] albedo SRV  [3] depth SRV  [4] diffuse SRV  [5] specular SRV  [6] scene colour UAV
[numthreads(8, 8, 1)]
void RestirCompositeCS(uint3 id : SV_DispatchThreadID)
{
    const int2 px = int2(id.xy);
    if (any(px >= int2(g_View.viewport))) return;
    Texture2D<uint2> surfTex    = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float4> albedoTex = ResourceDescriptorHeap[PushU(2)];
    Texture2D<float> depth      = ResourceDescriptorHeap[PushU(3)];
    const RsSurface s = RsLoad(px, surfTex, albedoTex, depth);
    if (s.z <= 0.0) return;
    Texture2D<float4> diffuse  = ResourceDescriptorHeap[PushU(4)];
    Texture2D<float4> specular = ResourceDescriptorHeap[PushU(5)];
    RWTexture2D<float4> color  = ResourceDescriptorHeap[PushU(6)];
    const float3 lit = diffuse.Load(int3(px, 0)).rgb * s.albedo * (1.0 - s.metallic) +
                       specular.Load(int3(px, 0)).rgb * RsSpecularAlbedo(s.f0, s.roughness, saturate(dot(s.n, s.v)));
    const float4 c = color[px];
    color[px] = float4(c.rgb + max(lit, 0.0), c.a);
}
