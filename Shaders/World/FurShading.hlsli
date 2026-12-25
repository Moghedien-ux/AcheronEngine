#ifndef ACHERON_WORLD_FUR_SHADING_HLSLI
#define ACHERON_WORLD_FUR_SHADING_HLSLI
// T13.3: light on one pixel of fur, in the material resolve (Meshlet.hlsl). Every light is shadowed by the scene (virtual
// shadow maps, which hold the skin) and by the fur itself (FurBetween). Needs Shading.hlsli, Fur.hlsli and Hair.hlsli.

static float s_CoatDepth = -1.0;     // T13.8: a coat has no density volume; hair above this place, straight up

float FurOnWay(FurView f, float3 p, float3 l, float3 n, float reach, uint steps, float noise)
{
#if FUR_CODE
    if (s_CoatDepth < 0.0) return FurBetween(f, p, l, reach, steps, noise);
#endif
    return s_CoatDepth * f.shadow / max(dot(n, l), 0.15);
}

float3 ShadeFur(FurView f, FurCurve c, float t, float3 p, float2 pixel, float3 color, uint seed)
{
    const float3 v = normalize(g_View.cameraPos.xyz - p), along = FurTangent(c, t), n = c.normal;
    const float roughness = clamp(f.roughness, 0.12, 1.0);
    const float noise = frac(52.9829189 * frac(dot(floor(pixel) + float(g_View.frameIndex & 63u) * 5.588238, float2(0.06711056, 0.00583715))));
    const float3 lifted = p + n * 0.006;      // the shadow maps hold the skin, a few millimetres below
    float3 light = 0.0;

    if (g_View.sunDirection.w > 0.0)
    {
        const float3 l = g_View.sunDirection.xyz;
        uint level;
        const float lit = SunShadow(lifted, n, level) * CloudShadow(p) * TerrainShadow(p);
        if (lit > 0.0) light += HairLight(along, n, v, l, color, roughness, FurOnWay(f, p, l, n, 0.35, 8u, noise)) * g_View.sunColor.rgb * lit;
    }
    if (g_View.moonDirection.w > 0.0 && any(g_View.moonColor.rgb > 0.0))
        light += HairLight(along, n, v, g_View.moonDirection.xyz, color, roughness, FurOnWay(f, p, g_View.moonDirection.xyz, n, 0.35, 5u, noise)) *
                 g_View.moonColor.rgb * (1.0 - g_View.moonColor.w);

    // The clustered lights, also where the ReSTIR passes light the other surfaces: those know no fibres.
    if (g_View.clusterGridSrv != kInvalidIndex)
    {
        StructuredBuffer<Light> lights = ResourceDescriptorHeap[g_View.lightSrv];
        StructuredBuffer<uint2> grid   = ResourceDescriptorHeap[g_View.clusterGridSrv];
        StructuredBuffer<uint> list    = ResourceDescriptorHeap[g_View.clusterIndexSrv];
        const uint2 cell = grid[ClusterIndex(pixel, mul(float4(p, 1.0), g_View.view).z)];
        for (uint k = 0; k < cell.y; ++k)
        {
            const Light L = lights[list[cell.x + k]];
            const float3 toL = L.position - p;
            const float dist2 = max(dot(toL, toL), 1e-4);
            float3 l = toL * rsqrt(dist2), e = 0.0;
#if AREA_LIGHTS
            if (AreaLight(L))
            {
                // One direction with the solid angle of the light (as the lobes without a fit in AddAreaLight).
                const float window = LightWindow(dist2, L.range), side = -dot(toL, L.direction);
                if (window <= 0.0 || abs(side) < 1e-4 || (side < 0.0 && L.spotScale > 0.0)) continue;
                const AreaShape a = AreaShapeOf(L);
                const float3 F = AreaFormFactor(L, a, p);
                const float len = length(F);
                if (len < 1e-8) continue;
                l = F / len;
                const float vis = LocalShadowArea(L, a, lifted, n, pixel);
                e = L.color * (a.radiance * window * vis * kPi * len);
            }
            else
#endif
            {
                const float window = saturate(1.0 - pow(dist2 / (L.range * L.range), 2.0));
                float atten = window * window / dist2;
                const float3 beam = L.color * LightBeam(L, p, -l);
                if (all(beam <= 0.0)) atten = 0.0;
                if (atten > 0.0) atten *= LocalShadow(L, lifted, n);
                e = beam * atten;
            }
            if (any(e > 0.0)) light += HairLight(along, n, v, l, color, roughness, FurOnWay(f, p, l, n, min(0.35, sqrt(dist2)), 5u, noise)) * e;
        }
    }

    // Light from everywhere: probes or sky, less of it deep in the fur.
    const float crossed = FurOnWay(f, p, n, n, 0.12, 4u, noise);
    const float3 across = v - along * dot(v, along);
    const float3 facing = normalize(n + 0.6 * across * rsqrt(max(dot(across, across), 1e-5)));
    float known;
    const float4 ddgi = SampleDdgi(p + n * 0.01, facing, v, false, known);
    const float3 around = ddgi.rgb + (ddgi.a < 0.999 ? SkyIrradianceAt(p, facing) * (g_View.skyZenith.w * (1.0 - ddgi.a) * known) : 0.0);
    const float3 open = pow(max(exp(-0.55 * crossed), 1e-3).xxx, 1.0 - 0.45 * color);   // pale fur passes light on
    light += around * color * open;
    const float3 mirror = reflect(-v, normalize(across + n * 1e-3));
    light += lerp(SkyColorLod(mirror, 0.65) * (g_View.skyZenith.w * known), around, 0.6) * (0.045 * exp(-1.2 * crossed));
    return light;
}

// T13.8: one pixel of a coat. v: the corners in the mesh, rest: the same in the pool, l: weights. False: skin shows here.
bool ShadeCoat(FurView f, uint3 v, uint3 rest, float3 l, float3 p, float3 n, float3 tangent, float2 pixel, uint seed,
               out float3 lit, out float3 color, out FurCurve curve, out float t)
{
    lit = color = 0.0;
    curve = (FurCurve)0;
    t = 0.5;
    const FurCoat c = CoatAt(f, v, l);
    const float dice = frac(52.9829189 * frac(dot(floor(pixel) + float((g_View.frameIndex + 17u) & 63u) * 5.588238, float2(0.00583715, 0.06711056))));
    if (smoothstep(0.02, 0.35, c.density) * f.density <= dice) return false;

    // Locks of hair: noise in the rest pose, drawn out along the hair, never finer than the pixels.
    StructuredBuffer<Vertex> vertices = ResourceDescriptorHeap[g_View.vertexSrv];
    const Vertex a = vertices[rest.x], b = vertices[rest.y], d = vertices[rest.z];
    const float3 q  = a.position * l.x + b.position * l.y + d.position * l.z, qn = normalize(a.normal * l.x + b.normal * l.y + d.normal * l.z);
    float3 qt = a.tangent.xyz * l.x + b.tangent.xyz * l.y + d.tangent.xyz * l.z;
    qt = normalize(qt - qn * dot(qn, qt));
    const float3 qd = normalize(qt * c.lie.x + cross(qn, qt) * c.lie.y + qn * 0.2 * c.lie.z);
    const float dist = distance(p, g_View.cameraPos.xyz), finest = 0.0022;
    const float octave = max(log2(dist * f.pixel * 0.55 / finest), 0.0), cell = finest * exp2(floor(octave));
    const float lock = saturate((lerp(CoatStreaks(q, qd, cell), CoatStreaks(q + 7.31, qd, cell * 2.0), frac(octave)) - 0.5) * 1.15 * saturate(0.011 / (finest * exp2(octave))) + 0.5);
    const float swirl = CoatStreaks(q + 3.17, qd, cell * 2.0) - 0.5;

    // The hair as it lies in this pose, with its droop (as FurRest).
    const float3 tg = normalize(tangent - n * dot(n, tangent)), bt = cross(n, tg);
    const float3 lie = normalize(tg * c.lie.x + bt * c.lie.y + n * c.lie.z);
    float3 fall = normalize(lie + f.gravity * (0.6 + 0.8 * c.len / 0.05));
    fall += n * max(0.06 - dot(fall, n), 0.0);
    float3 along = normalize(lie + n * 0.55) * 0.42 + fall * 0.58;
    along = normalize(along + cross(n, along) * (swirl * 0.9));

    // How deep one sees into it: as far as the hair above lets one.
    const float3 view = normalize(g_View.cameraPos.xyz - p);
    const float whole = f.width * c.len * c.density;
    const float depth = min(-log(lerp(0.10, 0.72, lock)) * max(dot(n, view), 0.35) * 1.35, 1.5 * whole + 0.3);
    t = lock;
    curve.p0 = p;
    curve.p1 = p + along * (0.5 * c.len);
    curve.p2 = p + along * c.len;
    curve.normal = n;
    color = min(c.color * f.tint * lerp(0.52, 1.12, smoothstep(0.05, 0.95, t)), 0.92);
    color = lerp(color, dot(color, float3(0.2126, 0.7152, 0.0722)), 0.12);    // single hairs shine white, which the flat coat has less of
    s_CoatDepth = depth;
    lit = ShadeFur(f, curve, t, p, pixel, color, seed);
    return true;
}
#endif
