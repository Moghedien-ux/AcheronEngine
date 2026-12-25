// =====================================================================================
// Forward translucent pass (Phase 8, T8.3). Runs after the opaque pass and the
// atmosphere/fog/cloud apply, one sorted draw per translucent instance (back to front).
// Each pixel: shades the surface with ShadeSurface (clustered lights, VSM/CSM, DDGI), applies
// aerial perspective + froxel fog at the surface's own depth, and composites over a refracted
// sample of the mip-chained opaque scene colour (offset by view normal * thickness, roughness
// picks the mip). No depth write; depth is tested in the shader against the opaque depth SRV.
// =====================================================================================
#include "Atmosphere.hlsl"
#include "Forward.hlsl"

// push: [0] draw id (instance)  [1] refraction colour SRV (mip chain)  [2] refraction mip count
//       [3] opaque depth SRV  [4] integrated fog SRV (3D, or invalid)
float4 FogAt(float2 uv, float3 p)
{
    float3 inscatter = 0.0;
    float tr = 1.0;
    const float3 toP = p - g_View.cameraPos.xyz;
    const float dist = length(toP);
    const float3 dir = toP / max(dist, 1e-4);
    const float viewZ = dot(toP, g_View.cameraForward.xyz);
    if ((g_View.atmoFlags & kAtmoAerial) != 0u && g_View.aerialSrv != kInvalidIndex)
    {
        const float4 a = SampleAerialAt(uv, dist);
        inscatter = a.rgb;
        tr = a.a;
    }
    if ((g_View.atmoFlags & kAtmoFogVolume) != 0u && PushU(4) != kInvalidIndex && g_View.fogParams.x > 0.0)
    {
        const float range = FogRange();
        const float cosF = max(dot(dir, g_View.cameraForward.xyz), 0.05);
        if (viewZ > AirStart() + range && (g_View.meshletFlags & 2u) == 0u)
        {
            float3 s;
            float t;
            AnalyticFog(g_View.cameraPos.xyz, dir, (AirStart() + range) / cosF, dist, s, t);
            inscatter = inscatter * t + s;
            tr *= t;
        }
        Texture3D<float4> fog = ResourceDescriptorHeap[PushU(4)];
        const float tz = sqrt(saturate((viewZ - AirStart()) / range));
        const float dimsZ = g_View.fogGrid.z;
        const float slice = tz * dimsZ - 1.0;
        float4 f = fog.SampleLevel(g_LinearClamp, float3(uv, (max(slice, 0.0) + 0.5) / dimsZ), 0);
        if (slice < 0.0)
        {
            const float k = saturate(tz * dimsZ);
            f = float4(f.rgb * k, lerp(1.0, f.a, k));
        }
        inscatter = inscatter * f.a + f.rgb;
        tr *= f.a;
    }
    return float4(inscatter, tr);
}

struct TranslucentOut
{
    float4 color    : SV_Target0;
    float  reactive : SV_Target1;  // T14.7: reactive mask for TAAU (refractive / glossy translucents)
};

TranslucentOut TranslucentPS(VSOut i, bool frontFace : SV_IsFrontFace)
{
    Texture2D<float> depthTex = ResourceDescriptorHeap[PushU(3)];
    const int2 pix = int2(i.position.xy);
    if (depthTex.Load(int3(pix, 0)) > i.position.z) discard;  // reversed-Z: opaque surface in front

    SurfaceInput s;
    s.toRest = 0.0;
    s.worldPos  = i.worldPos;
    s.normal    = i.normal;
    s.tangent   = i.tangent;
    s.uv        = i.uv;
    s.uvDdx     = ddx(i.uv);
    s.uvDdy     = ddy(i.uv);
    s.pixel     = i.position.xy;
    s.velocity  = MotionVector(i.curClip, i.prevClip);
    s.material  = i.material;
    s.debugId   = i.entity * 65536u;
    s.lod       = 0;
    s.frontFace = frontFace;
    {
        const float3 fn = cross(ddx(i.worldPos), ddy(i.worldPos));  // T9.2: triangle normal from screen derivatives
        s.faceNormal = dot(fn, fn) > 1e-20 ? normalize(fn) : normalize(i.normal);
        if (dot(s.faceNormal, g_View.cameraPos.xyz - i.worldPos) < 0.0) s.faceNormal = -s.faceNormal;
    }
    s.instFlags = 256u;  // translucent: decals never apply (T8.4)
    s.baked     = false;
    s.bakedColor = 0.0;
    s.bakedMetallic = 0.0;
    s.terrain   = false;
    s.terrainSplat = 0.0;
    s.footprint = 0.0;
    s.terrainDdx = s.terrainDdy = 0.0;
    s.normalDdx = s.normalDdy = 0.0;
    if ((g_View.meshletFlags & kMeshletFlagSpecularAa) != 0u)  // T17.2: geometric specular AA
    {
        s.normalDdx = ddx(i.normal);
        s.normalDdy = ddy(i.normal);
    }
    const float3 surface = ShadeSurface(s);

    StructuredBuffer<Material> materials = ResourceDescriptorHeap[g_View.materialSrv];
    const Material m = materials[i.material];
    const float opacity = saturate(m.baseColor.a);
    const float3 n = normalize(frontFace ? i.normal : -i.normal);
    const float3 v = normalize(g_View.cameraPos.xyz - i.worldPos);
    const float fresnel = 0.04 + 0.96 * pow(1.0 - saturate(dot(n, v)), 5.0);
    const float coverage = lerp(opacity, 1.0, fresnel);  // grazing angles reflect, the rest transmits

    // Refraction: view-space normal * thickness (subsurfaceRadius slot, metres) shifts the
    // background lookup; perspective-scaled so the offset shrinks with distance.
    const float2 uv = i.position.xy * g_View.invViewport;
    const float viewZ = max(dot(i.worldPos - g_View.cameraPos.xyz, g_View.cameraForward.xyz), 0.05);
    const float3 vn = mul(float4(n, 0.0), g_View.view).xyz;
    float2 ruv = uv - vn.xy * float2(1.0, -1.0) * (m.subsurfaceRadius / viewZ);
    ruv = clamp(ruv, 0.0, 1.0);
    // Don't pull in geometry that is in front of the glass: fall back to the straight lookup.
    if (depthTex.SampleLevel(g_PointClamp, ruv, 0) > i.position.z) ruv = uv;
    Texture2D<float4> sceneMips = ResourceDescriptorHeap[PushU(1)];
    const float mip = saturate(m.roughness) * float(max(PushU(2), 1u) - 1u);
    const float3 background = sceneMips.SampleLevel(g_LinearClamp, ruv, mip).rgb;

    // The background already carries the fog in front of the glass; only the surface's own
    // radiance is fogged here (its in-scatter weighted by how much the surface covers).
    const float4 fog = FogAt(uv, i.worldPos);
    const float3 transmitTint = lerp(1.0.xxx, saturate(m.baseColor.rgb), opacity > 0.0 ? 1.0 : 0.0);
    const float3 c = background * transmitTint * (1.0 - coverage) + (surface * fog.a + fog.rgb) * coverage;

    const float refrPx = length((ruv - uv) * g_View.viewport);
    TranslucentOut o;
    o.color    = float4(c, 1.0);
    o.reactive = saturate(coverage * 0.65 + saturate(refrPx * 0.25) * 0.55);
    return o;
}

// push: [1] scene colour SRV  [2] mip 0 UAV  [3] width  [4] height
[numthreads(8, 8, 1)]
void RefractionCopyCS(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= PushU(3) || id.y >= PushU(4)) return;
    Texture2D<float4> src = ResourceDescriptorHeap[PushU(1)];
    RWTexture2D<float4> dst = ResourceDescriptorHeap[PushU(2)];
    dst[id.xy] = float4(src.Load(int3(id.xy, 0)).rgb, 1.0);
}

// push: [1] source mip UAV  [2] destination mip UAV  [3] src width  [4] src height  [5] dst width  [6] dst height
[numthreads(8, 8, 1)]
void RefractionDownCS(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= PushU(5) || id.y >= PushU(6)) return;
    RWTexture2D<float4> src = ResourceDescriptorHeap[PushU(1)];
    RWTexture2D<float4> dst = ResourceDescriptorHeap[PushU(2)];
    const int2 mx = int2(PushU(3), PushU(4)) - 1;
    const int2 p = int2(id.xy) * 2;
    const float4 c = src[min(p, mx)] + src[min(p + int2(1, 0), mx)] + src[min(p + int2(0, 1), mx)] + src[min(p + int2(1, 1), mx)];
    dst[id.xy] = c * 0.25;
}
