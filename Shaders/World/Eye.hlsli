// T13.2 eyes (shading model Eye): what lies behind the cornea, found per pixel. The eyeball is a sphere; everything is
// computed on the unit sphere, so the material needs no size. Vertex data (see makeCreatureEyes): the normal points away
// from the centre, the tangent away from the front pole, tangent.w = -1 mirrors the texture, and
// uv = 0.5 + 0.5 * angle from the front / pi * direction.
#ifndef ACH_EYE_HLSLI
#define ACH_EYE_HLSLI

struct EyeSurface
{
    float  iris;     // 1 = seen through the cornea
    float  rim;      // darkening at the limbus, 0 .. 1
    float3 n;        // surface of the cornea / the white
    float3 irisN;    // the iris below
    float2 across;   // position on the iris, 1 = its edge ...
    float3 x, y;     // ... along these world directions
};
static EyeSurface s_Eye = (EyeSurface)0;

// m.anisotropy = half angle of the iris (rad), m.anisotropyRotation = its depth (eye radii), m.clearCoat = limbal darkening
EyeSurface EyeAt(Material m, float4 tangent, float3 N, float3 v, inout float2 uv)
{
    EyeSurface o = (EyeSurface)0;
    o.n = N;
    o.irisN = N;
    const float2 q = (uv - 0.5) * 2.0;
    const float len = length(q), polar = len * kPi, edge = m.anisotropy;
    const float2 e = len > 1e-5 ? q / len : float2(1.0, 0.0);
    const float3 T = tangent.xyz - N * dot(N, tangent.xyz);
    if (polar > edge * 1.5 || dot(T, T) < 1e-8) return o;
    const float3 P = normalize(T);
    float sp, cp;
    sincos(polar, sp, cp);
    const float3 front = cp * N - sp * P, side = sp * N + cp * P, turn = cross(front, side) * sign(tangent.w);

    // The cornea is a smaller sphere (7.8 mm of radius against 12 mm) that meets the eyeball around the iris.
    const float kCornea = 0.65, meet = edge * 1.12;
    const float centre = cos(meet) - sqrt(max(kCornea * kCornea - sin(meet) * sin(meet), 0.0));
    const float in_ = 1.0 - smoothstep(edge * 0.96, edge * 1.30, polar);
    o.n = normalize(lerp(N, normalize(N - front * centre), in_));
    o.iris = 1.0 - smoothstep(edge * 0.94, edge * 1.10, polar);

    // Snell into the aqueous humour (IOR 1.336), then down to the plane of the iris.
    const float3 p = N * lerp(1.0, (centre + kCornea), in_ * in_);
    const float3 r = refract(-v, o.n, 1.0 / 1.336);
    const float down = min(dot(r, front), -0.15);
    const float3 hit = p + r * max((cos(edge) - m.anisotropyRotation - dot(p, front)) / down, 0.0);
    float2 at = float2(dot(hit, side), dot(hit, turn)) / sin(edge);
    const float rho = length(at);
    at *= min(rho, 1.04) / max(rho, 1e-5);
    o.across = at;
    o.x = side;
    o.y = turn;
    o.irisN = normalize(front - (side * at.x + turn * at.y) * 0.45);  // the iris dips towards the pupil
    const float2 dir = e * at.x + float2(-e.y, e.x) * at.y;
    uv = lerp(uv, 0.5 + dir * (0.5 * edge / kPi), o.iris);
    o.rim = saturate(m.clearCoat) * max(smoothstep(0.72, 1.02, min(rho, 1.04)) * o.iris, (1.0 - smoothstep(edge, edge * 1.35, polar)) * (1.0 - o.iris) * 0.6);
    return o;
}

// The cornea is a lens: light from one side gathers on the opposite side of the iris.
float EyeCaustic(float3 l)
{
    const float across = dot(float2(dot(l, s_Eye.x), dot(l, s_Eye.y)), s_Eye.across);  // < 0: far side
    return 0.55 + 1.9 * pow(saturate(0.5 - 0.5 * across), 2.0);
}

float EyeDiffuse(float3 n, float3 l)
{
    return lerp(saturate(dot(n, l)), saturate(dot(s_Eye.irisN, l)) * EyeCaustic(l), s_Eye.iris);
}
#endif
