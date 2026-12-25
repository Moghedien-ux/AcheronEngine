#ifndef ACHERON_AREA_LIGHTS_HLSLI
#define ACHERON_AREA_LIGHTS_HLSLI
// =====================================================================================
// T9.9 rectangle and disk (ellipse) area lights with Linearly Transformed Cosines.
//   Heitz, Dupuy, Hill, Neubelt 2016: GGX as a cosine lobe under a linear map; the light's polygon goes through the
//   inverse map and the cosine integral over it has a closed form (Lambert's edge sum).
//   Hill, Heitz 2016: horizon clipping by a sphere light of the same form factor (table).
//   Heitz, Hill 2017: disks through the eigen form of the elliptical cone they span.
// Tables: Engine/Source/Content/LtcFit.cpp. Light layout: position = centre, direction = normal (emitting side),
//   color = candela along the normal, |spotScale| x |spotOffset| = half size, pad = octahedral width axis;
//   spotScale < 0 = emits on both sides, spotOffset < 0 = an emissive mesh shows the source (EmitterSpecular).
// =====================================================================================
#include "WorldShared.hlsli"

static const float kArPi = 3.14159265;
static const uint kLightTypeRect = 4u;
static const uint kLightTypeDisk = 5u;
static const uint kInstanceAreaSource = 2048u;  // Instance.flags bit11: the mesh shows an area light, GI rays must not add its emission again

bool AreaLight(Light L) { return L.type == kLightTypeRect || L.type == kLightTypeDisk; }

// An emitter with geometry shows up twice in a glossy surface: in its reflection and as a light's highlight. This is the
// highlight's share, the reflection keeps the rest (EmitterReflection). x = emissive triangles, y = meshes showing an area
// light: the LTC highlight is exact and free of noise, so it takes over early, unless ReSTIR samples it.
float2 EmitterSpecular(float roughness)
{
    if ((g_View.ddgiDims.w & 2u) == 0u) return 1.0;  // no reflections
    const float t = smoothstep(0.28, 0.55, roughness);
    return float2(t, (g_View.manyLightFlags & 2u) != 0u ? t : smoothstep(0.08, 0.2, roughness));
}
float LightSpecular(Light L, float roughness)
{
    if (L.type == 3u) return EmitterSpecular(roughness).x;
    return AreaLight(L) && L.spotOffset < 0.0 ? EmitterSpecular(roughness).y : 1.0;
}
float2 EmitterReflection(float roughness) { return 1.0 - EmitterSpecular(roughness); }

struct AreaShape
{
    float3 x, y;     // half axes
    float radiance;  // per unit of Light.color
};

AreaShape AreaShapeOf(Light L)
{
    AreaShape a;
    const float3 r = OctDecode(L.pad);
    const float hw = abs(L.spotScale), hh = abs(L.spotOffset);
    a.x = r * hw;
    a.y = cross(L.direction, r) * hh;
    a.radiance = 1.0 / ((L.type == kLightTypeDisk ? kArPi : 4.0) * hw * hh);
    return a;
}

// Cosine at the light towards P, both sides counted when the light has two; 0 = P gets nothing.
float AreaEmission(Light L, float3 dirToLight)
{
    const float c = -dot(dirToLight, L.direction);
    return L.spotScale < 0.0 ? abs(c) : max(c, 0.0);
}

// Range window of all local lights, from the centre.
float LightWindow(float d2, float range)
{
    const float w = saturate(1.0 - pow(d2 / (range * range), 2.0));
    return w * w;
}

// Lambert edge integral of the unit vectors a, b: theta / sin(theta) * cross(a, b). The rational fits
// acos(x) / sqrt(1 - x^2) on [0, 1] to 6e-7.
float3 AreaEdge(float3 a, float3 b)
{
    const float x = dot(a, b), y = abs(x);
    const float f = (5.436856854 + (3.131509690 + 0.089764690 * y) * y) / (3.461212628 + (4.196914111 + y) * y);
    return cross(a, b) * (x >= 0.0 ? f : kArPi * rsqrt(max(1.0 - x * x, 1e-7)) - f);
}

// Vector form factor (length = share of the hemisphere's cosine integral when faced head on) of the parallelogram c +- x +- y.
float3 AreaRectVector(float3 c, float3 x, float3 y)
{
    const float3 a = normalize(c - x - y), b = normalize(c + x - y), d = normalize(c + x + y), e = normalize(c - x + y);
    const float3 F = (AreaEdge(a, b) + AreaEdge(b, d) + AreaEdge(d, e) + AreaEdge(e, a)) / (2.0 * kArPi);
    return dot(F, c) < 0.0 ? -F : F;
}

// Same for the ellipse c + x cos t + y sin t (x, y may be skewed). A direction d = N p with N = [x y c] hits it when
// p.x^2 + p.y^2 <= p.z^2: a cone whose dual quadric is R = c c^T - x x^T - y y^T, with one positive eigenvalue m0 (the cone's
// axis) and two negative ones, -m1 and -m2. Its half extents are sqrt(m1 / m0), sqrt(m2 / m0) and its vector form factor is
// axis * a b / sqrt((1 + a^2)(1 + b^2)). Trace and determinant give m1 + m2 and m1 m2, so only m0, which is well separated,
// has to be solved for (the cone's own quadric has the axis as its smallest eigenvalue: noise on long thin highlights).
float3 AreaDiskVector(float3 c, float3 x, float3 y)
{
    const float s = rsqrt(max(dot(c, c), max(dot(x, x), dot(y, y))));
    c *= s; x *= s; y *= s;
    const float3 dg = c * c - x * x - y * y;                          // xx yy zz
    const float3 od = c.xxy * c.yzz - x.xxy * x.yzz - y.xxy * y.yzz;  // xy xz yz
    const float tr = dg.x + dg.y + dg.z;
    const float3 e = dg - tr / 3.0;
    const float p = sqrt((dot(e, e) + 2.0 * dot(od, od)) / 6.0);
    const float det = e.x * (e.y * e.z - od.z * od.z) - od.x * (od.x * e.z - od.z * od.y) + od.y * (od.x * od.z - e.y * od.y);
    const float m0 = tr / 3.0 + 2.0 * p * cos(acos(clamp(det / max(2.0 * p * p * p, 1e-30), -1.0, 1.0)) / 3.0);
    const float t = dot(c, cross(x, y)), t2 = t * t;                  // t^2 = det R = m0 m1 m2
    // (R + m1)(R + m2) c lies on the axis, on the disk's side.
    const float3 g  = c * dot(c, c) - x * dot(x, c) - y * dot(y, c);
    const float3 gg = c * dot(c, g) - x * dot(x, g) - y * dot(y, g);
    const float3 axis = gg + g * (m0 - tr) + c * (t2 / m0);
    return axis * (rsqrt(max(dot(axis, axis), 1e-37)) * abs(t) * rsqrt(m0 * m0 * (2.0 * m0 - tr) + t2));
}

float4 AreaTable(uint srv, float2 uv)
{
    Texture2D<float4> t = ResourceDescriptorHeap[srv];
    return t.SampleLevel(g_LinearClamp, saturate(uv) * (63.0 / 64.0) + 0.5 / 64.0, 0);
}

// Cosine integral over the light, clipped at the horizon. F in a frame whose z is the lobe axis.
float AreaClipped(float3 F)
{
    const float len = length(F);
    return len > 1e-9 ? len * AreaTable(g_View.ltcMagnitudeSrv, float2(F.z / len * 0.5 + 0.5, len)).a : 0.0;
}

float3 AreaVector(uint type, float3 c, float3 x, float3 y)
{
    return type == kLightTypeDisk ? AreaDiskVector(c, x, y) : AreaRectVector(c, x, y);
}

// World-space form factor vector of the light at P (no horizon).
float3 AreaFormFactor(Light L, AreaShape a, float3 P) { return AreaVector(L.type, L.position - P, a.x, a.y); }

// Cosine-weighted share of the hemisphere around n that the form factor vector F covers (irradiance / pi per unit radiance).
float AreaDiffuse(float3 F, float3 n)
{
    const float len = length(F);
    return len > 1e-9 ? len * AreaTable(g_View.ltcMagnitudeSrv, float2(dot(F, n) / len * 0.5 + 0.5, len)).a : 0.0;
}

// GGX response (the lobe of Brdf()) to the light at unit radiance.
float3 AreaSpecular(Light L, AreaShape a, float3 P, float3 n, float3 v, float3 f0, float roughness)
{
    const float nv = clamp(dot(n, v), 1e-3, 1.0);
    const float2 uv = float2(roughness, sqrt(1.0 - nv));
    const float4 m = AreaTable(g_View.ltcMatrixSrv, uv);
    float3 t1 = v - n * dot(n, v);
    const float tl = dot(t1, t1);
    t1 = tl > 1e-10 ? t1 * rsqrt(tl) : normalize(cross(n, abs(n.x) < 0.9 ? float3(1, 0, 0) : float3(0, 1, 0)));
    const float3x3 toLocal = float3x3(t1, cross(n, t1), n);
    const float3x3 inv = mul(float3x3(m.x, 0.0, m.y, 0.0, 1.0, 0.0, m.z, 0.0, m.w), toLocal);
    const float f = AreaClipped(AreaVector(L.type, mul(inv, L.position - P), mul(inv, a.x), mul(inv, a.y)));
    const float2 mag = AreaTable(g_View.ltcMagnitudeSrv, uv).rg;
    return (f0 * (mag.x - mag.y) + mag.y) * f;
}

#endif
