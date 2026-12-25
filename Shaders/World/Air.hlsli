// =====================================================================================
// T26.3 - One air for everything: the same as Engine/Source/World/Air.cpp, line for line.
// Gusts are two octaves of value noise that travel downwind faster than the wind they carry; between them the air swirls.
// The lattice of the noise repeats after kAirTile, so positions modulo that tile are enough (T10.1).
// =====================================================================================
#ifndef ACH_AIR_HLSLI
#define ACH_AIR_HLSLI

static const float kAirTile = 4096.0;
static const uint  kAirWind = 0u, kAirPull = 1u, kAirWhirl = 2u, kAirBlast = 3u;

struct AirPush  // 96 bytes
{
    float3 center; float radius;
    float3 way;    float speed;
    float  falloff, front; uint kind, box;
    float4 side[3];
};

float AirHash(int2 c, int cells)
{
    const uint2 u = uint2(c & (cells - 1));
    uint h = u.x * 747796405u + u.y * 2891336453u + 277803737u;
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    return float(((h >> 22u) ^ h) >> 8u) * (1.0 / 16777216.0);
}
float AirNoise(float2 p, float cell)  // cell: m, a power of two
{
    const float2 q = p / cell, f0 = floor(q), f = q - f0, u = f * f * (3.0 - 2.0 * f);
    const int2 c = int2(f0);
    const int cells = int(kAirTile / cell);
    return lerp(lerp(AirHash(c, cells), AirHash(c + int2(1, 0), cells), u.x), lerp(AirHash(c + int2(0, 1), cells), AirHash(c + 1, cells), u.x), u.y);
}
float AirGust(float2 p, float2 way)
{
    return saturate(0.05 + 0.70 * AirNoise(p - way, 32.0) + 0.32 * AirNoise(p - way * 1.25, 8.0));
}

float3 AirPushAt(AirPush a, float3 p)
{
    const float3 to = a.center - p;
    const float l = length(to);
    if (l >= a.radius) return 0.0;
    float share = 1.0 - a.falloff * l / a.radius;
    if (a.box != 0u)
    {
        const float3 q = abs(float3(dot(to, a.side[0].xyz), dot(to, a.side[1].xyz), dot(to, a.side[2].xyz)));
        const float most = max(q.x, max(q.y, q.z));
        if (most >= 1.0) return 0.0;
        share = 1.0 - a.falloff * most;
    }
    float3 dir = a.way;
    if (a.kind == kAirPull) dir = to / max(l, 0.05);
    else if (a.kind == kAirWhirl) { const float3 around = cross(a.way, -to); const float r = length(around); dir = r > 1e-4 ? around / r : 0.0; }
    else if (a.kind == kAirBlast)
    {
        dir = -to / max(l, 0.05);
        const float behind = a.front - l;  // the wave is over a place for a few metres
        share *= saturate(behind / 1.5) * saturate(1.0 - behind / 12.0);
    }
    return dir * (a.speed * share);
}

// How far the air turns aside of the wind.
float AirSwirl(float2 p, float2 way) { return 0.6 * (AirNoise(p - way * 0.75, 16.0) - 0.5); }
// tile: what makes p absolute, modulo kAirTile.
float3 AirWind(float3 p, float2 tile, float3 wind, float2 way)
{
    const float speed = length(wind.xz);
    if (speed < 1e-3) return wind;
    const float2 d = wind.xz / speed, at = p.xz + tile;
    const float gust = AirGust(at, way);
    const float swirl = AirSwirl(at, way);
    const float2 xz = (d * (0.35 + 1.15 * gust) + float2(-d.y, d.x) * swirl) * speed;
    return float3(xz.x, wind.y, xz.y);
}
#endif
