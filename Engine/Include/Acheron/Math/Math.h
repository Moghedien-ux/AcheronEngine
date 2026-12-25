#pragma once

#include <Acheron/Core/Types.h>
#include <DirectXMath.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>

namespace acheron
{
    constexpr f32 kPi       = std::numbers::pi_v<f32>;
    constexpr f32 kTwoPi    = 2.0f * kPi;
    constexpr f32 kHalfPi   = 0.5f * kPi;
    constexpr f32 kDegToRad = kPi / 180.0f;
    constexpr f32 kRadToDeg = 180.0f / kPi;
    constexpr f32 kEpsilon  = 1e-6f;

    struct Vec2
    {
        f32 x{ 0.0f }, y{ 0.0f };

        constexpr Vec2() = default;
        constexpr Vec2(f32 x_, f32 y_) : x(x_), y(y_) {}

        [[nodiscard]] constexpr Vec2 operator+(const Vec2& r) const noexcept { return { x + r.x, y + r.y }; }
        [[nodiscard]] constexpr Vec2 operator-(const Vec2& r) const noexcept { return { x - r.x, y - r.y }; }
        [[nodiscard]] constexpr Vec2 operator*(f32 s) const noexcept { return { x * s, y * s }; }
        [[nodiscard]] constexpr Vec2 operator/(f32 s) const noexcept { return { x / s, y / s }; }
        constexpr Vec2& operator+=(const Vec2& r) noexcept { x += r.x; y += r.y; return *this; }
        constexpr Vec2& operator-=(const Vec2& r) noexcept { x -= r.x; y -= r.y; return *this; }
        [[nodiscard]] f32 lengthSq() const noexcept { return x * x + y * y; }
        [[nodiscard]] f32 length() const noexcept { return std::sqrt(lengthSq()); }
    };

    struct Vec3
    {
        f32 x{ 0.0f }, y{ 0.0f }, z{ 0.0f };
        [[nodiscard]] constexpr bool operator==(const Vec3&) const noexcept = default;

        constexpr Vec3() = default;
        constexpr explicit Vec3(f32 s) : x(s), y(s), z(s) {}
        constexpr Vec3(f32 x_, f32 y_, f32 z_) : x(x_), y(y_), z(z_) {}
        explicit Vec3(DirectX::FXMVECTOR v) noexcept
        {
            DirectX::XMFLOAT3 tmp;
            DirectX::XMStoreFloat3(&tmp, v);
            x = tmp.x; y = tmp.y; z = tmp.z;
        }

        [[nodiscard]] DirectX::XMVECTOR toXM(f32 w = 0.0f) const noexcept
        {
            return DirectX::XMVectorSet(x, y, z, w);
        }

        [[nodiscard]] constexpr Vec3 operator-() const noexcept { return { -x, -y, -z }; }
        [[nodiscard]] constexpr Vec3 operator+(const Vec3& r) const noexcept { return { x + r.x, y + r.y, z + r.z }; }
        [[nodiscard]] constexpr Vec3 operator-(const Vec3& r) const noexcept { return { x - r.x, y - r.y, z - r.z }; }
        [[nodiscard]] constexpr Vec3 operator*(const Vec3& r) const noexcept { return { x * r.x, y * r.y, z * r.z }; }
        [[nodiscard]] constexpr Vec3 operator/(const Vec3& r) const noexcept { return { x / r.x, y / r.y, z / r.z }; }
        [[nodiscard]] constexpr Vec3 operator*(f32 s) const noexcept { return { x * s, y * s, z * s }; }
        [[nodiscard]] constexpr Vec3 operator/(f32 s) const noexcept { return { x / s, y / s, z / s }; }

        constexpr Vec3& operator+=(const Vec3& r) noexcept { x += r.x; y += r.y; z += r.z; return *this; }
        constexpr Vec3& operator-=(const Vec3& r) noexcept { x -= r.x; y -= r.y; z -= r.z; return *this; }
        constexpr Vec3& operator*=(f32 s) noexcept { x *= s; y *= s; z *= s; return *this; }
        constexpr Vec3& operator*=(const Vec3& r) noexcept { x *= r.x; y *= r.y; z *= r.z; return *this; }

        [[nodiscard]] constexpr f32 operator[](i32 i) const noexcept { return i == 0 ? x : (i == 1 ? y : z); }
        [[nodiscard]] constexpr f32& operator[](i32 i) noexcept { return i == 0 ? x : (i == 1 ? y : z); }

        [[nodiscard]] constexpr f32 lengthSq() const noexcept { return x * x + y * y + z * z; }
        [[nodiscard]] f32 length() const noexcept { return std::sqrt(lengthSq()); }

        [[nodiscard]] Vec3 normalized() const noexcept
        {
            const f32 len = length();
            return (len > kEpsilon) ? (*this / len) : Vec3{ 0.0f, 0.0f, 0.0f };
        }

        [[nodiscard]] static constexpr f32 dot(const Vec3& a, const Vec3& b) noexcept
        {
            return a.x * b.x + a.y * b.y + a.z * b.z;
        }

        [[nodiscard]] static constexpr Vec3 cross(const Vec3& a, const Vec3& b) noexcept
        {
            return {
                a.y * b.z - a.z * b.y,
                a.z * b.x - a.x * b.z,
                a.x * b.y - a.y * b.x
            };
        }

        [[nodiscard]] static constexpr Vec3 lerp(const Vec3& a, const Vec3& b, f32 t) noexcept
        {
            return a + (b - a) * t;
        }

        [[nodiscard]] static Vec3 min(const Vec3& a, const Vec3& b) noexcept
        {
            return { (std::min)(a.x, b.x), (std::min)(a.y, b.y), (std::min)(a.z, b.z) };
        }

        [[nodiscard]] static Vec3 max(const Vec3& a, const Vec3& b) noexcept
        {
            return { (std::max)(a.x, b.x), (std::max)(a.y, b.y), (std::max)(a.z, b.z) };
        }

        [[nodiscard]] static constexpr Vec3 zero() noexcept    { return { 0.0f, 0.0f, 0.0f }; }
        [[nodiscard]] static constexpr Vec3 one() noexcept     { return { 1.0f, 1.0f, 1.0f }; }
        [[nodiscard]] static constexpr Vec3 unitX() noexcept   { return { 1.0f, 0.0f, 0.0f }; }
        [[nodiscard]] static constexpr Vec3 unitY() noexcept   { return { 0.0f, 1.0f, 0.0f }; }
        [[nodiscard]] static constexpr Vec3 unitZ() noexcept   { return { 0.0f, 0.0f, 1.0f }; }
    };

    [[nodiscard]] constexpr Vec3 operator*(f32 s, const Vec3& v) noexcept { return v * s; }

    // T10.1 large-world coordinates: double-precision position (entity transforms, cameras, physics).
    // Widens from Vec3 implicitly; narrowing back (toFloat) is explicit, since a float position keeps only
    // millimetres at 100 km. The renderer subtracts its render origin in double first.
    struct DVec3
    {
        f64 x{ 0.0 }, y{ 0.0 }, z{ 0.0 };

        constexpr DVec3() = default;
        constexpr DVec3(f64 x_, f64 y_, f64 z_) : x(x_), y(y_), z(z_) {}
        constexpr DVec3(const Vec3& v) : x(v.x), y(v.y), z(v.z) {}  // NOLINT: implicit widening is intended

        [[nodiscard]] constexpr Vec3 toFloat() const noexcept { return { static_cast<f32>(x), static_cast<f32>(y), static_cast<f32>(z) }; }
        constexpr explicit operator Vec3() const noexcept { return toFloat(); }  // explicit: narrowing loses large-world precision

        [[nodiscard]] constexpr DVec3 operator-() const noexcept { return { -x, -y, -z }; }
        [[nodiscard]] constexpr DVec3 operator+(const DVec3& r) const noexcept { return { x + r.x, y + r.y, z + r.z }; }
        [[nodiscard]] constexpr DVec3 operator-(const DVec3& r) const noexcept { return { x - r.x, y - r.y, z - r.z }; }
        [[nodiscard]] constexpr DVec3 operator*(f64 s) const noexcept { return { x * s, y * s, z * s }; }
        [[nodiscard]] constexpr DVec3 operator/(f64 s) const noexcept { return { x / s, y / s, z / s }; }
        constexpr DVec3& operator+=(const DVec3& r) noexcept { x += r.x; y += r.y; z += r.z; return *this; }
        constexpr DVec3& operator-=(const DVec3& r) noexcept { x -= r.x; y -= r.y; z -= r.z; return *this; }
        constexpr DVec3& operator*=(f64 s) noexcept { x *= s; y *= s; z *= s; return *this; }
        constexpr bool operator==(const DVec3&) const = default;

        [[nodiscard]] constexpr f64 operator[](i32 i) const noexcept { return i == 0 ? x : (i == 1 ? y : z); }
        [[nodiscard]] constexpr f64& operator[](i32 i) noexcept { return i == 0 ? x : (i == 1 ? y : z); }
        [[nodiscard]] constexpr f64 lengthSq() const noexcept { return x * x + y * y + z * z; }
        [[nodiscard]] f64 length() const noexcept { return std::sqrt(lengthSq()); }
    };
    [[nodiscard]] constexpr DVec3 operator+(const Vec3& a, const DVec3& b) noexcept { return DVec3(a) + b; }
    [[nodiscard]] constexpr DVec3 operator-(const Vec3& a, const DVec3& b) noexcept { return DVec3(a) - b; }

    struct Vec4
    {
        f32 x{ 0.0f }, y{ 0.0f }, z{ 0.0f }, w{ 1.0f };

        constexpr Vec4() = default;
        constexpr Vec4(f32 s) : x(s), y(s), z(s), w(s) {}
        constexpr Vec4(f32 x_, f32 y_, f32 z_, f32 w_) : x(x_), y(y_), z(z_), w(w_) {}
        constexpr Vec4(const Vec3& v, f32 w_) : x(v.x), y(v.y), z(v.z), w(w_) {}

        [[nodiscard]] constexpr Vec4 operator*(f32 s) const noexcept { return { x * s, y * s, z * s, w * s }; }
        [[nodiscard]] constexpr Vec3 xyz() const noexcept { return { x, y, z }; }
        [[nodiscard]] DirectX::XMVECTOR toXM() const noexcept { return DirectX::XMVectorSet(x, y, z, w); }
    };

    struct Quat
    {
        f32 x{ 0.0f }, y{ 0.0f }, z{ 0.0f }, w{ 1.0f };

        constexpr Quat() = default;
        constexpr Quat(f32 x_, f32 y_, f32 z_, f32 w_) : x(x_), y(y_), z(z_), w(w_) {}
        explicit Quat(DirectX::FXMVECTOR v) noexcept
        {
            DirectX::XMFLOAT4 tmp;
            DirectX::XMStoreFloat4(&tmp, v);
            x = tmp.x; y = tmp.y; z = tmp.z; w = tmp.w;
        }

        [[nodiscard]] DirectX::XMVECTOR toXM() const noexcept { return DirectX::XMVectorSet(x, y, z, w); }

        [[nodiscard]] static constexpr Quat identity() noexcept { return { 0.0f, 0.0f, 0.0f, 1.0f }; }

        [[nodiscard]] static Quat fromEulerRadians(const Vec3& pitchYawRoll) noexcept
        {
            return Quat(DirectX::XMQuaternionRotationRollPitchYaw(pitchYawRoll.x, pitchYawRoll.y, pitchYawRoll.z));
        }

        [[nodiscard]] static Quat fromEulerDegrees(const Vec3& deg) noexcept
        {
            return fromEulerRadians(deg * kDegToRad);
        }

        [[nodiscard]] static Quat fromEulerDeg(const Vec3& deg) noexcept
        {
            return fromEulerDegrees(deg);
        }

        [[nodiscard]] static Quat fromAxisAngle(const Vec3& axis, f32 angleRad) noexcept
        {
            if (axis.lengthSq() < kEpsilon * kEpsilon) return identity();
            return Quat(DirectX::XMQuaternionRotationAxis(axis.normalized().toXM(), angleRad));
        }

        [[nodiscard]] Vec3 toEulerRadians() const noexcept
        {
            // Extracts (pitch X, yaw Y, roll Z) matching XMQuaternionRotationRollPitchYaw (Z * X * Y intrinsic)
            const f32 sinp = 2.0f * (w * x - y * z);
            Vec3 out;
            if (std::abs(sinp) >= 0.99999f)
            {
                out.x = std::copysign(kHalfPi, sinp);
                out.y = std::atan2(2.0f * (x * z + w * y), 1.0f - 2.0f * (x * x + y * y));
                out.z = 0.0f;
            }
            else
            {
                out.x = std::asin(sinp);
                out.y = std::atan2(2.0f * (x * z + w * y), 1.0f - 2.0f * (x * x + y * y));
                out.z = std::atan2(2.0f * (x * y + w * z), 1.0f - 2.0f * (x * x + z * z));
            }
            return out;
        }

        [[nodiscard]] Vec3 toEulerDegrees() const noexcept { return toEulerRadians() * kRadToDeg; }

        [[nodiscard]] Quat normalized() const noexcept
        {
            const f32 lenSq = x * x + y * y + z * z + w * w;
            if (lenSq < kEpsilon * kEpsilon) return identity();
            const f32 inv = 1.0f / std::sqrt(lenSq);
            return { x * inv, y * inv, z * inv, w * inv };
        }

        [[nodiscard]] Quat conjugate() const noexcept { return { -x, -y, -z, w }; }

        [[nodiscard]] Quat operator*(const Quat& r) const noexcept
        {
            // Standard Hamilton product (first apply r, then *this -> matches q_parent * q_child)
            return Quat{
                w * r.x + x * r.w + y * r.z - z * r.y,
                w * r.y - x * r.z + y * r.w + z * r.x,
                w * r.z + x * r.y - y * r.x + z * r.w,
                w * r.w - x * r.x - y * r.y - z * r.z
            };
        }

        [[nodiscard]] Vec3 rotate(const Vec3& v) const noexcept
        {
            const Vec3 u{ x, y, z };
            const Vec3 t = 2.0f * Vec3::cross(u, v);
            return v + w * t + Vec3::cross(u, t);
        }

        [[nodiscard]] static Quat slerp(const Quat& a, const Quat& b, f32 t) noexcept
        {
            return Quat(DirectX::XMQuaternionSlerp(a.toXM(), b.toXM(), t)).normalized();
        }
    };

    // Row-major 4x4 matrix (DirectXMath LH row-vector convention: p' = p * M)
    struct Mat4
    {
        DirectX::XMFLOAT4X4 m{};

        Mat4() noexcept { DirectX::XMStoreFloat4x4(&m, DirectX::XMMatrixIdentity()); }
        explicit Mat4(DirectX::FXMMATRIX xm) noexcept { DirectX::XMStoreFloat4x4(&m, xm); }

        [[nodiscard]] DirectX::XMMATRIX toXM() const noexcept { return DirectX::XMLoadFloat4x4(&m); }

        [[nodiscard]] static Mat4 identity() noexcept { return Mat4(); }

        [[nodiscard]] static Mat4 translation(const Vec3& t) noexcept
        {
            return Mat4(DirectX::XMMatrixTranslation(t.x, t.y, t.z));
        }

        [[nodiscard]] static Mat4 scale(const Vec3& s) noexcept
        {
            return Mat4(DirectX::XMMatrixScaling(s.x, s.y, s.z));
        }

        [[nodiscard]] static Mat4 rotation(const Quat& q) noexcept
        {
            return Mat4(DirectX::XMMatrixRotationQuaternion(q.normalized().toXM()));
        }

        [[nodiscard]] static Mat4 trs(const Vec3& pos, const Quat& rot, const Vec3& scl) noexcept
        {
            const auto S = DirectX::XMMatrixScaling(scl.x, scl.y, scl.z);
            const auto R = DirectX::XMMatrixRotationQuaternion(rot.normalized().toXM());
            const auto T = DirectX::XMMatrixTranslation(pos.x, pos.y, pos.z);
            return Mat4(S * R * T);
        }

        [[nodiscard]] static Mat4 perspectiveLH(f32 fovYRad, f32 aspect, f32 nearZ, f32 farZ) noexcept
        {
            return Mat4(DirectX::XMMatrixPerspectiveFovLH(fovYRad, aspect, nearZ, farZ));
        }

        [[nodiscard]] static Mat4 orthographicLH(f32 width, f32 height, f32 nearZ, f32 farZ) noexcept
        {
            return Mat4(DirectX::XMMatrixOrthographicLH(width, height, nearZ, farZ));
        }

        [[nodiscard]] static Mat4 lookAtLH(const Vec3& eye, const Vec3& target, const Vec3& up) noexcept
        {
            return Mat4(DirectX::XMMatrixLookAtLH(eye.toXM(1.0f), target.toXM(1.0f), up.toXM(0.0f)));
        }

        [[nodiscard]] Mat4 operator*(const Mat4& rhs) const noexcept
        {
            return Mat4(DirectX::XMMatrixMultiply(toXM(), rhs.toXM()));
        }

        [[nodiscard]] Mat4 transposed() const noexcept
        {
            return Mat4(DirectX::XMMatrixTranspose(toXM()));
        }

        [[nodiscard]] Mat4 inverse() const noexcept
        {
            DirectX::XMVECTOR det;
            return Mat4(DirectX::XMMatrixInverse(&det, toXM()));
        }

        [[nodiscard]] Vec3 transformPoint(const Vec3& p) const noexcept
        {
            return Vec3(DirectX::XMVector3TransformCoord(p.toXM(1.0f), toXM()));
        }

        [[nodiscard]] Vec3 transformVector(const Vec3& v) const noexcept
        {
            return Vec3(DirectX::XMVector3TransformNormal(v.toXM(0.0f), toXM()));
        }

        [[nodiscard]] Vec4 transformVec4(const Vec4& v) const noexcept
        {
            const DirectX::XMVECTOR res = DirectX::XMVector4Transform(DirectX::XMVectorSet(v.x, v.y, v.z, v.w), toXM());
            DirectX::XMFLOAT4 f{};
            DirectX::XMStoreFloat4(&f, res);
            return { f.x, f.y, f.z, f.w };
        }

        [[nodiscard]] Vec3 getTranslation() const noexcept
        {
            return { m._41, m._42, m._43 };
        }

        // T10.1: same rotation and scale, translation replaced (camera-relative upload of a double position).
        [[nodiscard]] Mat4 withTranslation(const Vec3& t) const noexcept
        {
            Mat4 r = *this;
            r.m._41 = t.x; r.m._42 = t.y; r.m._43 = t.z;
            return r;
        }

        // T10.1: the 3x3 part applied to a double vector, in double (child offsets far from the origin).
        [[nodiscard]] DVec3 transformVectorD(const DVec3& v) const noexcept
        {
            return { v.x * m._11 + v.y * m._21 + v.z * m._31,
                     v.x * m._12 + v.y * m._22 + v.z * m._32,
                     v.x * m._13 + v.y * m._23 + v.z * m._33 };
        }
    };

    struct AABB
    {
        Vec3 min{  std::numeric_limits<f32>::max() };
        Vec3 max{ -std::numeric_limits<f32>::max() };

        [[nodiscard]] bool isValid() const noexcept
        {
            return min.x <= max.x && min.y <= max.y && min.z <= max.z;
        }

        void expand(const Vec3& p) noexcept
        {
            min = Vec3::min(min, p);
            max = Vec3::max(max, p);
        }

        void expand(const AABB& b) noexcept
        {
            if (!b.isValid()) return;
            min = Vec3::min(min, b.min);
            max = Vec3::max(max, b.max);
        }

        [[nodiscard]] Vec3 center() const noexcept { return (min + max) * 0.5f; }
        [[nodiscard]] Vec3 extents() const noexcept { return (max - min) * 0.5f; }

        [[nodiscard]] AABB transformed(const Mat4& world) const noexcept
        {
            if (!isValid()) return {};
            const Vec3 c = center();
            const Vec3 e = extents();
            const Vec3 wc = world.transformPoint(c);
            Vec3 we{ 0.0f };
            we.x = std::abs(world.m._11) * e.x + std::abs(world.m._21) * e.y + std::abs(world.m._31) * e.z;
            we.y = std::abs(world.m._12) * e.x + std::abs(world.m._22) * e.y + std::abs(world.m._32) * e.z;
            we.z = std::abs(world.m._13) * e.x + std::abs(world.m._23) * e.y + std::abs(world.m._33) * e.z;
            return { wc - we, wc + we };
        }
    };

    struct Plane
    {
        Vec3 normal{ 0.0f, 1.0f, 0.0f };
        f32 d{ 0.0f };

        void normalize() noexcept
        {
            const f32 len = normal.length();
            if (len > kEpsilon)
            {
                normal = normal / len;
                d /= len;
            }
        }

        [[nodiscard]] f32 distanceTo(const Vec3& p) const noexcept
        {
            return Vec3::dot(normal, p) + d;
        }
    };

    struct Frustum
    {
        std::array<Plane, 6> planes{}; // Left, Right, Bottom, Top, Near, Far

        static Frustum fromViewProj(const Mat4& vp) noexcept
        {
            Frustum f;
            const auto& m = vp.m;
            // Left:   col3 + col0
            f.planes[0] = { { m._14 + m._11, m._24 + m._21, m._34 + m._31 }, m._44 + m._41 };
            // Right:  col3 - col0
            f.planes[1] = { { m._14 - m._11, m._24 - m._21, m._34 - m._31 }, m._44 - m._41 };
            // Bottom: col3 + col1
            f.planes[2] = { { m._14 + m._12, m._24 + m._22, m._34 + m._32 }, m._44 + m._42 };
            // Top:    col3 - col1
            f.planes[3] = { { m._14 - m._12, m._24 - m._22, m._34 - m._32 }, m._44 - m._42 };
            // Near:   col2 (DX Z in [0, 1])
            f.planes[4] = { { m._13,         m._23,         m._33         }, m._43         };
            // Far:    col3 - col2
            f.planes[5] = { { m._14 - m._13, m._24 - m._23, m._34 - m._33 }, m._44 - m._43 };
            for (auto& p : f.planes) p.normalize();
            return f;
        }

        [[nodiscard]] bool intersects(const AABB& box) const noexcept
        {
            if (!box.isValid()) return true;
            const Vec3 c = box.center();
            const Vec3 e = box.extents();
            for (const auto& plane : planes)
            {
                const f32 r = e.x * std::abs(plane.normal.x)
                            + e.y * std::abs(plane.normal.y)
                            + e.z * std::abs(plane.normal.z);
                if (plane.distanceTo(c) + r < 0.0f) return false;
            }
            return true;
        }
    };

    struct Ray
    {
        Vec3 origin{ 0.0f };
        Vec3 direction{ 0.0f, 0.0f, 1.0f };

        [[nodiscard]] Vec3 at(f32 t) const noexcept { return origin + direction * t; }

        [[nodiscard]] bool intersectAABB(const AABB& box, f32& outT) const noexcept
        {
            f32 tMin = 0.0f;
            f32 tMax = std::numeric_limits<f32>::max();
            for (i32 axis = 0; axis < 3; ++axis)
            {
                const f32 o = origin[axis];
                const f32 d = direction[axis];
                const f32 bMin = box.min[axis];
                const f32 bMax = box.max[axis];
                if (std::abs(d) < 1e-8f)
                {
                    if (o < bMin || o > bMax) return false;
                }
                else
                {
                    f32 invD = 1.0f / d;
                    f32 t1 = (bMin - o) * invD;
                    f32 t2 = (bMax - o) * invD;
                    if (t1 > t2) std::swap(t1, t2);
                    tMin = (std::max)(tMin, t1);
                    tMax = (std::min)(tMax, t2);
                    if (tMin > tMax) return false;
                }
            }
            outT = tMin;
            return true;
        }

        [[nodiscard]] bool intersectSphere(const Vec3& center, f32 radius, f32& outT) const noexcept
        {
            const Vec3 oc = origin - center;
            const f32 b = Vec3::dot(oc, direction);
            const f32 c = Vec3::dot(oc, oc) - radius * radius;
            const f32 disc = b * b - c;
            if (disc < 0.0f) return false;
            const f32 sqrtD = std::sqrt(disc);
            f32 t = -b - sqrtD;
            if (t < 0.0f) t = -b + sqrtD;
            if (t < 0.0f) return false;
            outT = t;
            return true;
        }

        [[nodiscard]] bool intersectPlane(const Vec3& planePoint, const Vec3& planeNormal, f32& outT) const noexcept
        {
            const f32 denom = Vec3::dot(planeNormal, direction);
            if (std::abs(denom) < 1e-6f) return false;
            const f32 t = Vec3::dot(planePoint - origin, planeNormal) / denom;
            if (t < 0.0f) return false;
            outT = t;
            return true;
        }
    };
}
