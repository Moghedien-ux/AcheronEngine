#pragma once
// Rays against the lines and planes of gizmos.
#include <Acheron/Math/Math.h>
#include <algorithm>
#include <cmath>

namespace acheron::editor
{
    inline f32 distToSegment(Vec2 p, Vec2 a, Vec2 b)
    {
        const Vec2 ab = b - a, ap = p - a;
        const f32 len2 = ab.lengthSq();
        const f32 t = len2 > 1e-6f ? std::clamp((ap.x * ab.x + ap.y * ab.y) / len2, 0.0f, 1.0f) : 0.0f;
        return (p - (a + ab * t)).length();
    }

    // Parameter t of the point on line (p + t*a) closest to the ray (o + s*d).
    inline bool closestOnAxis(const Vec3& p, const Vec3& a, const Vec3& o, const Vec3& d, f32& t)
    {
        const Vec3 w0 = p - o;
        const f32 aa = Vec3::dot(a, a), b = Vec3::dot(a, d), c = Vec3::dot(d, d);
        const f32 dd = Vec3::dot(a, w0), e = Vec3::dot(d, w0);
        const f32 denom = aa * c - b * b;
        if (std::abs(denom) < 1e-6f) return false;
        t = (b * e - c * dd) / denom;
        return true;
    }

    inline bool rayPlane(const Vec3& o, const Vec3& d, const Vec3& c, const Vec3& n, Vec3& hit)
    {
        const f32 den = Vec3::dot(d, n);
        if (std::abs(den) < 1e-6f) return false;
        const f32 t = Vec3::dot(c - o, n) / den;
        if (t < 0) return false;
        hit = o + d * t;
        return true;
    }

    inline Vec3 rowAxis(const Mat4& m, int i)
    {
        const auto& x = m.m;
        const Vec3 v = i == 0 ? Vec3{ x._11, x._12, x._13 } : (i == 1 ? Vec3{ x._21, x._22, x._23 } : Vec3{ x._31, x._32, x._33 });
        const f32 l = v.length();
        return l > 1e-8f ? v / l : Vec3{ i == 0 ? 1.0f : 0.0f, i == 1 ? 1.0f : 0.0f, i == 2 ? 1.0f : 0.0f };
    }
}
