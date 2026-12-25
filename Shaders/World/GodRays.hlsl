// =====================================================================================
// T20.1 God rays: a thin mist that only the sun lights, marched per half-resolution pixel through the sun's shadow
// maps. The froxel fog scatters the sun too, but one of its cells is about 16 pixels wide: gaps between leaves vanish in it.
//   GodRayMarchCS    a few jittered steps per ray: lit mist, all mist
//   GodRayFilterCS   3x3 by depth, last frame's result moved along
//   GodRayApplyCS    full resolution, by depth; phase and sun colour
// The pages of the virtual shadow map in mid-air are asked for by VsmMarkAirCS (Vsm.hlsl).
// After: Toth & Umenhoffer 2009 (interleaved sampling of single scattering), Vos 2014 (Killzone Shadow Fall).
// =====================================================================================
#include "Shading.hlsli"
#include "Atmosphere.hlsli"

static const uint kRaySteps = 12;

float3 RayDir(float2 uv)
{
    const float4 p = mul(float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), 1.0, 1.0), g_View.invViewProj);
    return normalize(p.xyz / p.w - g_View.cameraPos.xyz);
}

// Distance along the ray to the surface at this pixel, and its view depth.
float RayEnd(uint2 px, float depth, float3 dir, out float viewZ)
{
    if (depth <= 0.0) { viewZ = 1e5; return 1e5; }
    const float2 uv = (float2(px) + 0.5) * g_View.invViewport;
    const float4 p = mul(float4(uv * float2(2.0, -2.0) + float2(-1.0, 1.0), depth, 1.0), g_View.invViewProj);
    const float3 d = p.xyz / p.w - g_View.cameraPos.xyz;
    viewZ = dot(d, g_View.cameraForward.xyz);
    return length(d);
}

// 1 lit, 0 in shadow, below 0 unknown: its page has not been drawn yet.
float SunInAir(float3 p)
{
    if ((g_View.vsmFlags & 1) == 0) return SunShadowPoint(p);
    ByteAddressBuffer table = ResourceDescriptorHeap[g_View.vsmPageTableSrv];
    ByteAddressBuffer tags  = ResourceDescriptorHeap[g_View.vsmTagSrv];
    Texture2D<float> pool   = ResourceDescriptorHeap[g_View.vsmPoolSrv];
    const float range = g_View.vsmParams.z - g_View.vsmParams.y;
    for (uint level = kVsmAirLevel; level < min(kVsmAirLevel + 2u, VsmLevelCount()); ++level)
    {
        const float3 lp = VsmLightPos(p, level);
        const float texel = VsmPageWorld(level) / float(kVsmPageTexels);
        const int2 t = int2(floor(lp.xy / texel));
        const int2 page = int2(floor(float2(t) / float(kVsmPageTexels)));
        const uint entry = VsmEntry(level, page);
        const uint e = table.Load(entry * 4);
        // A page that waits for its turn after a caster moved is a few frames old: good enough for mist. kVsmStaticDirty: nothing usable in it.
        if ((e & (kVsmValid | kVsmStaticDirty)) != kVsmValid || tags.Load(entry * 4) != VsmTag(level, page)) continue;
        const int2 local = t - page * int(kVsmPageTexels);
        const uint2 phys = VsmPhysicalOrigin(e & kVsmPageMask) + uint2(local.x, kVsmPageTexels - 1 - local.y);
        return VsmDepth(lp.z) + texel * 2.0 / range >= pool.Load(int3(phys, 0)) ? 1.0 : 0.0;
    }
    return -1.0;
}

// push: [1] result UAV (x lit mist, y all mist, z view depth, w distance of the lit part)  [2] depth SRV
//       [3] integrated fog SRV (3D or invalid)  [4] extinction of the mist (1/m)  [5] range (m)  [6..7] size
[numthreads(8, 8, 1)]
void GodRayMarchCS(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= PushU(6) || id.y >= PushU(7)) return;
    RWTexture2D<float4> result = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float> depthTex  = ResourceDescriptorHeap[PushU(2)];
    const uint2 px = min(id.xy * 2 + uint2(g_View.frameIndex & 1u, (g_View.frameIndex >> 1) & 1u), uint2(g_View.viewport) - 1u);
    const float2 uv = (float2(px) + 0.5) * g_View.invViewport;
    const float3 dir = RayDir(uv);
    float viewZ;
    const float cosF = max(dot(dir, g_View.cameraForward.xyz), 0.05), start = AirStart() / cosF;  // T25.7
    const float end = clamp(RayEnd(px, depthTex.Load(int3(px, 0)), dir, viewZ) - start, 0.0, PushF(5));
    const float noise = frac(52.9829189 * frac(dot(float2(id.xy) + float(g_View.frameIndex & 63u) * 5.588238, float2(0.06711056, 0.00583715))));
    const float fogRange = max(g_View.fogAlbedo.w, 1.0);
    const float sigma = PushF(4);
    float lit = 0.0, all = 0.0, litDistance = 0.0, through = 1.0;
    for (uint i = 0; i < kRaySteps; ++i)
    {
        const float u  = (float(i) + noise) / float(kRaySteps);
        const float t  = end * u * sqrt(u);
        const float dt = end * 1.5 * sqrt(u) / float(kRaySteps);
        const float3 p = g_View.cameraPos.xyz + dir * (start + t);
        const float sun = SunInAir(p);
        if (sun < 0.0) continue;
        float air = 1.0;
        if (PushU(3) != kInvalidIndex)
        {
            Texture3D<float4> fog = ResourceDescriptorHeap[PushU(3)];
            air = fog.SampleLevel(g_LinearClamp, float3(uv, sqrt(saturate(t * cosF / fogRange))), 0).a;
        }
        const float m = through * air * sigma * dt * saturate((PushF(5) - t) / (0.3 * PushF(5)));
        through *= exp(-sigma * dt);
        all += m;
        lit += m * sun;
        litDistance += m * sun * t;
    }
    litDistance = lit > 1e-7 ? litDistance / lit : end * 0.5;
    const float cloud = CloudShadow(g_View.cameraPos.xyz + dir * (start + litDistance));
    result[id.xy] = float4(lit * cloud, all * cloud, viewZ, litDistance);
}

// push: [1] raw SRV  [2] history SRV (or invalid)  [3] result UAV  [4..5] size
[numthreads(8, 8, 1)]
void GodRayFilterCS(uint3 id : SV_DispatchThreadID)
{
    const int2 size = int2(PushU(4), PushU(5));
    if (any(int2(id.xy) >= size)) return;
    Texture2D<float4> raw = ResourceDescriptorHeap[PushU(1)];
    RWTexture2D<float4> result = ResourceDescriptorHeap[PushU(3)];
    const float4 c = raw.Load(int3(id.xy, 0));
    float2 sum = 0.0, m1 = 0.0, m2 = 0.0;
    float weight = 0.0, w1 = 0.0;
    for (int y = -2; y <= 2; ++y)
        for (int x = -2; x <= 2; ++x)
        {
            const float4 s = raw.Load(int3(clamp(int2(id.xy) + int2(x, y), 0, size - 1), 0));
            const float w = exp(-0.35 * float(x * x + y * y)) * exp(-8.0 * abs(s.z - c.z) / max(min(s.z, c.z), 0.1));
            sum += s.xy * w; weight += w;
            m1 += s.xy; m2 += s.xy * s.xy; w1 += 1.0;
        }
    float2 v = sum / weight;
    if (PushU(2) != kInvalidIndex)
    {
        Texture2D<float4> history = ResourceDescriptorHeap[PushU(2)];
        const float3 p = g_View.cameraPos.xyz + RayDir((float2(id.xy) + 0.5) / float2(size)) * max(c.w, 0.1);
        const float4 clip = mul(float4(p, 1.0), g_View.prevViewProj);
        const float2 uv = clip.xy / max(clip.w, 1e-4) * float2(0.5, -0.5) + 0.5;
        if (clip.w > 0.05 && all(uv > 0.0) && all(uv < 1.0))
        {
            m1 /= w1; m2 /= w1;
            const float2 sd = sqrt(max(m2 - m1 * m1, 0.0));
            const float4 h = history.SampleLevel(g_LinearClamp, uv, 0);
            const float2 hc = clamp(h.xy, min(m1 - sd, v), max(m1 + sd, v));
            // Behind an edge that has moved away there is nothing to reuse.
            const float same = exp(-4.0 * max(abs(h.z - c.z) / max(min(h.z, c.z), 0.1) - 0.1, 0.0));
            v = lerp(v, hc, 0.92 * same);
        }
    }
    result[id.xy] = float4(v, c.zw);
}

// push: [1] colour UAV  [2] rays SRV  [3] depth SRV  [4..5] size of the rays  [6] SRV of the pixels under water (or invalid)
[numthreads(8, 8, 1)]
void GodRayApplyCS(uint3 id : SV_DispatchThreadID)
{
    if (any(float2(id.xy) >= g_View.viewport)) return;
    if (PushU(6) != kInvalidIndex)
    {
        Texture2D<float> wet = ResourceDescriptorHeap[PushU(6)];
        if (wet[id.xy] > 0.0) return;
    }
    RWTexture2D<float4> color = ResourceDescriptorHeap[PushU(1)];
    Texture2D<float4> rays    = ResourceDescriptorHeap[PushU(2)];
    Texture2D<float> depthTex = ResourceDescriptorHeap[PushU(3)];
    const float3 dir = RayDir((float2(id.xy) + 0.5) * g_View.invViewport);
    float viewZ;
    RayEnd(id.xy, depthTex.Load(int3(id.xy, 0)), dir, viewZ);
    const int2 size = int2(PushU(4), PushU(5));
    const float2 hp = (float2(id.xy) + 0.5) * 0.5 - 0.5;
    const int2 b0 = int2(floor(hp));
    const float2 f = hp - float2(b0);
    float2 v = 0.0;
    float weight = 0.0;
    [unroll] for (int i = 0; i < 4; ++i)
    {
        const int2 o = int2(i & 1, i >> 1);
        const float4 s = rays.Load(int3(clamp(b0 + o, 0, size - 1), 0));
        const float w = (o.x ? f.x : 1.0 - f.x) * (o.y ? f.y : 1.0 - f.y) * (exp(-8.0 * abs(s.z - viewZ) / max(min(s.z, viewZ), 0.1)) + 1e-3) + 1e-6;
        v += s.xy * w; weight += w;
    }
    v /= weight;
    if (v.x <= 0.0) return;
    // A ray is seen by the shade beside it. Air that is lit all along stays as clear as the fog left it.
    const float shade = saturate(1.5 * (1.0 - v.x / max(v.y, 1e-7)));
    const float phase = HenyeyGreenstein(dot(dir, g_View.sunDirection.xyz), g_View.fogParams.w);
    color[id.xy] = float4(color[id.xy].rgb + v.x * shade * phase * g_View.sunColor.rgb * g_View.fogAlbedo.rgb, 1.0);
}
