#ifndef ACHERON_WORLD_HAIR_HLSLI
#define ACHERON_WORLD_HAIR_HLSLI
// =====================================================================================
// T13.3 light on a hair fibre.
//
// A fibre is a rough, coloured glass cylinder (Marschner et al., "Light Scattering from Human Hair Fibers", SIGGRAPH 2003).
// Three paths matter: R reflects off the surface, TT goes through, TRT reflects once inside and comes back coloured. The
// lobes along the fibre are Gaussians, shifted by the tilt of the scales; the lobes around it use the fits of Karis,
// physically based hair shading (SIGGRAPH 2016, Physically Based Shading course).
//
// In fur most light has met other fibres before. `crossed` counts them on the way to the light. What passed none keeps the
// three lobes; the rest has become soft and takes the colour of the fur, more so the more fibres it met (the idea of dual
// scattering, Zinke et al., SIGGRAPH 2008, with the diffuse stand-in of Karis for the scattered part).
// =====================================================================================

float HairLobe(float x, float width) { return exp(-0.5 * x * x / (width * width)) / (2.5066283 * width); }
float HairFresnel(float c) { const float f0 = 0.0465; return f0 + (1.0 - f0) * pow(1.0 - saturate(c), 5.0); }   // IOR 1.55

// Reflected light per incident light for one direction l, all unit vectors; t points to the tip.
float3 HairFibre(float3 t, float3 v, float3 l, float3 color, float roughness, float through)
{
    const float sinL = clamp(dot(t, l), -1.0, 1.0), sinV = clamp(dot(t, v), -1.0, 1.0);
    const float cosD = cos(0.5 * abs(asin(sinV) - asin(sinL)));
    const float3 lp = l - sinL * t, vp = v - sinV * t;
    const float cosPhi = dot(lp, vp) * rsqrt(dot(lp, lp) * dot(vp, vp) + 1e-4);
    const float cosHalf = sqrt(saturate(0.5 + 0.5 * cosPhi));
    const float n = 1.19 / cosD + 0.36 * cosD;          // IOR seen in the plane across the fibre
    const float tilt = 0.035, b = max(roughness * roughness, 0.02);
    const float3 c = max(color, 1e-3);

    // R
    float3 s = HairLobe(sinL + sinV + 2.0 * tilt, b) * 0.25 * cosHalf * HairFresnel(sqrt(saturate(0.5 + 0.5 * dot(v, l))));
    // TT
    {
        const float a = 1.0 / n, h = cosHalf * (1.0 + a * (0.6 - 0.8 * cosPhi));
        const float f = HairFresnel(cosD * sqrt(saturate(1.0 - h * h)));
        const float3 absorbed = pow(c, 0.5 * sqrt(saturate(1.0 - h * h * a * a)) / cosD);
        s += HairLobe(sinL + sinV - tilt, 0.5 * b + 0.02) * exp(-3.65 * cosPhi - 3.98) * (1.0 - f) * (1.0 - f) * absorbed * through;
    }
    // TRT
    {
        const float f = HairFresnel(cosD * 0.5);
        s += HairLobe(sinL + sinV - 4.0 * tilt, 2.0 * b) * exp(17.0 * cosPhi - 16.78) * (1.0 - f) * (1.0 - f) * f * pow(c, 0.8 / cosD);
    }
    return s;
}

// The same inside fur: `crossed` fibres between here and the light, n = the skin's normal.
float3 HairLight(float3 t, float3 n, float3 v, float3 l, float3 color, float roughness, float crossed)
{
    const float direct = exp(-crossed);
    const float3 single = HairFibre(t, v, l, color, roughness, direct) * direct;
    // Scattered: a soft light on the side of the fibre and of the fur that faces it.
    const float3 across = v - t * dot(v, t);
    const float3 facing = normalize(across * rsqrt(max(dot(across, across), 1e-5)) + n * 0.9);
    const float wrap = 0.25, soft = saturate((dot(facing, l) + wrap) / ((1.0 + wrap) * (1.0 + wrap)));
    const float luma = max(dot(color, float3(0.2126, 0.7152, 0.0722)), 1e-3);
    const float3 tint = pow(max(color / luma, 0.05), 1.0 - direct);
    const float3 scattered = sqrt(color * luma) * tint * (soft * 0.3183099) * exp(-0.30 * crossed);
    return single + scattered;
}
#endif
