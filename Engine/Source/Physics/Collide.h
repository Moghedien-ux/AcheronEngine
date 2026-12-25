#pragma once
// How two shapes touch (T25.1). Everything here is in float, relative to an anchor near the bodies.
#include <Acheron/Physics/CollisionShapes.h>

namespace acheron::physics
{
    struct Shape
    {
        enum class Kind : u8 { Ball, Capsule, Box, Hull, Mesh };
        Kind kind{ Kind::Box };
        Vec3 center{};                                          // of ball, capsule and box; of a hull its middle of mass
        Vec3 axes[3]{ { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };  // a capsule stands along axes[1]
        Vec3 half{ 0.5f, 0.5f, 0.5f };
        f32 radius{ 0.5f }, halfHeight{ 0.0f };
        Vec3 origin{};                                          // of hull and mesh: where their 0, 0, 0 is
        Vec3 scale{ 1, 1, 1 };                                  // of a mesh; a hull is scaled already
        const ConvexHull* hull{ nullptr };
        const CollisionMesh* mesh{ nullptr };
        AABB bounds{};
        bool fromAbove{ false };                                // T25.7: all of it holds only what comes down on it
        [[nodiscard]] bool letsThrough() const noexcept { return fromAbove || (mesh && mesh->fromAbove); }

        [[nodiscard]] Vec3 out(const Vec3& local) const noexcept { return axes[0] * local.x + axes[1] * local.y + axes[2] * local.z; }  // a direction
        [[nodiscard]] Vec3 in(const Vec3& v) const noexcept { return { Vec3::dot(v, axes[0]), Vec3::dot(v, axes[1]), Vec3::dot(v, axes[2]) }; }
        void measure();                                         // bounds, from the rest
        [[nodiscard]] f32 thinnest() const noexcept;            // radius of a ball that fits inside, about
    };

    struct HeldShape { Shape shape; std::shared_ptr<const ConvexHull> hull; std::shared_ptr<const CollisionMesh> mesh; };

    struct Manifold
    {
        Vec3 normal{ 0, 1, 0 };  // pushes A away from B
        u32 count{ 0 };
        Vec3 points[4];
        f32 gaps[4];             // below 0: that deep in each other
        bool fromAbove{ false };
    };
    inline constexpr u32 kMostManifolds = 4;  // of one pair; more than one only with a mesh

    // Where they touch or come nearer than `margin`. The number of manifolds. `sink`: what holds only from above holds what is no deeper in it;
    // below 0: nothing.
    inline constexpr f32 kSink = 0.05f;
    u32 collide(const Shape& a, const Shape& b, f32 margin, Manifold (&out)[kMostManifolds], f32 sink = kSink);
    // The same points as a plane would see them, for grounds that are no shape: 4 of `n` points with their own normals, joined by direction.
    u32 gather(const Vec3* points, const Vec3* normals, const f32* gaps, u32 n, Manifold (&out)[kMostManifolds]);

    // The nearest point of a shape; `normal` from there to `from`, `distance` below 0 inside (of a mesh: behind the triangle).
    struct Nearest { Vec3 point{}, normal{ 0, 1, 0 }; f32 distance{ 1e30f }; };
    [[nodiscard]] Nearest nearest(const Shape& s, const Vec3& from, f32 reach = 1e30f);

    // A ray, or a ball of `radius` on its way: how far it gets, below `reach`. Not from inside.
    bool cast(const Shape& s, const Vec3& from, const Vec3& way, f32 radius, f32& reach, Vec3& normal);

    // Any two shapes (`moving` no mesh), one on its way: share of the way 0 .. 1 where they touch. For questions, not for every frame.
    bool castShape(const Shape& moving, const Vec3& way, const Shape& other, f32& share, Vec3& point, Vec3& normal);
}
