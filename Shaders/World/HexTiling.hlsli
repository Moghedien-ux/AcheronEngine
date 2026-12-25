#ifndef ACHERON_WORLD_HEXTILING_HLSLI
#define ACHERON_WORLD_HEXTILING_HLSLI
// =====================================================================================
// T19.3 stochastic anti-tiling for terrain material layers.
//
// The plane is cut into equilateral triangles (a triangular lattice) and every lattice
// point is the centre of a hexagon. A point lies in three hexagons at once; those are the
// three taps. Each hexagon carries a random offset and a random rotation, so the same
// texel of a repeating layer is never read at the same place twice (Mikkelsen, "Practical
// Real-Time Hex-Tiling", JCGT 2022, after Heitz & Neyret, "High-Performance By-Example
// Noise using a Histogram-Preserving Blending Operator", HPG 2018). The taps are blended
// with barycentric weights raised to a power, and weighted by the relief at each tap (the
// T8.5 height channel) so the highest layer keeps its own tap instead of washing out.
//
// A weighted average of shifted copies has less contrast than the original. The
// histogram-preserving operator puts it back: the mean of a layer comes from its last mip
// (exactly the average of the whole texture) and the variance is restored by
// 1 / sqrt(sum w^2), which is the factor by which averaging shrank it (the second-moment
// form of Heitz & Neyret's operator; theirs remaps the whole CDF, Mikkelsen's paper).
// =====================================================================================

struct HexTaps
{
    float2 uv[3];     // the point, seen from each hexagon
    float2 dx[3];     // its derivatives, turned with it (never use implicit ones: the taps rotate)
    float2 dy[3];
    float2 turn[3];   // cosine and sine of the rotation
    float3 w;         // barycentric shares before shaping
};

uint HexHash(int2 c, uint salt)
{
    uint h = uint(c.x) * 374761393u + uint(c.y) * 668265263u + salt * 2246822519u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

float2 HexRotate(float2 v, float cosA, float sinA) { return float2(v.x * cosA - v.y * sinA, v.x * sinA + v.y * cosA); }

// `size`: edge of a hexagon in uv units (about one layer repeat). `rotation` 0..1: how much of the
// per-hexagon random rotation to use (0 keeps a directional pattern - bricks, strata - aligned).
HexTaps HexTiling(float2 uv, float2 dx, float2 dy, float size, uint salt, float rotation)
{
    const float2 c = float2(uv.x - uv.y * 0.57735027, uv.y * 1.15470054) / size;
    const int2 cell = int2(floor(c));
    const float2 f = c - float2(cell);
    const bool upper = f.x + f.y > 1.0;
    const float3 bary = upper ? float3(f.x + f.y - 1.0, 1.0 - f.y, 1.0 - f.x) : float3(1.0 - f.x - f.y, f.x, f.y);
    const int2 v[3] = { cell + (upper ? 1 : 0), cell + int2(1, 0), cell + int2(0, 1) };
    HexTaps o;
    o.w = bary;
    for (uint k = 0; k < 3; ++k)
    {
        const float2 centre = float2(float(v[k].x) + 0.5 * float(v[k].y), 0.8660254 * float(v[k].y)) * size;
        const uint h = HexHash(v[k], salt);
        const float2 r = float2(h & 0xFFFFu, h >> 16) * (1.0 / 65535.0);
        float sinA, cosA;
        sincos((r.y * 2.0 - 1.0) * 3.14159265 * rotation, sinA, cosA);
        o.turn[k] = float2(cosA, sinA);
        const float2 local = uv - centre;
        o.uv[k] = HexRotate(local, cosA, sinA) + centre + (r - 0.5) * size;
        o.dx[k] = HexRotate(dx, cosA, sinA);
        o.dy[k] = HexRotate(dy, cosA, sinA);
    }
    return o;
}

// A direction read from tap k (a slope, a tangent-space normal), turned back to where the surface has it.
float2 HexUnturn(HexTaps h, uint k, float2 v) { return HexRotate(v, h.turn[k].x, -h.turn[k].y); }

// Shares of the three taps: weights to a power (one tap dominates, so the blend stays crisp),
// scaled by the relief at each tap and normalized. Near-zero taps drop out (they cost a fetch).
float3 HexShares(HexTaps h, float power, float3 relief)
{
    float3 w = pow(max(h.w, 1e-4), power) * (1.0 + relief);
    w = max(w - 0.004, 0.0);
    return w / max(dot(w, 1.0.xxx), 1e-6);
}

// Second-moment histogram preservation: mean and variance of the blended sample are put back to
// those of the source texture (mean from its last mip, variance by 1 / sqrt(sum w^2)).
float4 HexPreserve(float4 blend, float4 mean, float3 w)
{
    return mean + (blend - mean) * rsqrt(max(dot(w, w), 1e-4));
}

#endif
