#pragma once
// Shapes that bodies touch each other with (T25.1). Docs/Gameplay/Phase25.md, section T25.1.
//   * ConvexHull: the wrap around a mesh, with flat faces of any number of corners; also what a moving body uses for a mesh.
//   * CollisionMesh: all triangles, one-sided, for what does not move by physics.
//   * BoxTree: finds boxes; the triangles of a mesh, and the colliders of a scene.
#include <Acheron/Math/Math.h>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace acheron::content { struct MeshAsset; }

namespace acheron::physics
{
    class BoxTree
    {
    public:
        void build(std::span<const AABB> boxes);
        void refit(std::span<const AABB> boxes);  // the same number of them, moved a little
        void clear() { m_nodes.clear(); m_items.clear(); }
        [[nodiscard]] bool empty() const noexcept { return m_nodes.empty(); }
        [[nodiscard]] usize size() const noexcept { return m_items.size(); }

        template <typename Fn>  // fn(index of a box in a leaf that meets `box`): the box itself may not
        void query(const AABB& box, Fn&& fn) const
        {
            if (m_nodes.empty()) return;
            u32 stack[64], top = 0;
            stack[top++] = 0;
            while (top)
            {
                const Node& n = m_nodes[stack[--top]];
                if (n.low.x > box.max.x || n.high.x < box.min.x || n.low.y > box.max.y || n.high.y < box.min.y || n.low.z > box.max.z || n.high.z < box.min.z) continue;
                if (n.count) { for (u32 i = 0; i < n.count; ++i) fn(m_items[n.first + i]); }
                else if (top + 2 <= 64) { stack[top++] = n.first; stack[top++] = n.first + 1; }
            }
        }

        // fn(index, reach): boxes in the way, near ones first; it shortens `reach` when it was hit. `fat`: a thick ray.
        template <typename Fn>
        void ray(const Vec3& from, const Vec3& way, f32& reach, f32 fat, Fn&& fn) const
        {
            if (m_nodes.empty()) return;
            const auto over = [](f32 v) { return std::abs(v) > 1e-12f ? 1.0f / v : (v < 0.0f ? -1e12f : 1e12f); };
            const Vec3 inv{ over(way.x), over(way.y), over(way.z) };
            const auto enter = [&](const Node& n) {
                f32 a = 0.0f, b = reach;
                for (i32 i = 0; i < 3; ++i)
                {
                    const f32 s = (n.low[i] - fat - from[i]) * inv[i], t = (n.high[i] + fat - from[i]) * inv[i];
                    a = (std::max)(a, (std::min)(s, t));
                    b = (std::min)(b, (std::max)(s, t));
                }
                return a <= b ? a : 1e30f;
            };
            struct Open { u32 node; f32 at; };
            Open stack[64];
            u32 top = 0;
            if (const f32 a = enter(m_nodes[0]); a < 1e30f) stack[top++] = { 0, a };
            while (top)
            {
                const Open o = stack[--top];
                if (o.at > reach) continue;
                const Node& n = m_nodes[o.node];
                if (n.count) { for (u32 i = 0; i < n.count; ++i) fn(m_items[n.first + i], reach); continue; }
                const f32 a = enter(m_nodes[n.first]), b = enter(m_nodes[n.first + 1]);
                const bool aFirst = a <= b;
                const Open far_{ n.first + (aFirst ? 1u : 0u), (std::max)(a, b) }, near_{ n.first + (aFirst ? 0u : 1u), (std::min)(a, b) };
                if (far_.at < 1e30f && top < 63) stack[top++] = far_;
                if (near_.at < 1e30f && top < 64) stack[top++] = near_;
            }
        }

    private:
        struct Node { Vec3 low; u32 first; Vec3 high; u32 count; };  // count 0: two children, first and first + 1
        std::vector<Node> m_nodes;  // a child comes after its parent
        std::vector<u32> m_items;
    };

    struct ConvexHull
    {
        struct Face { Vec3 normal; f32 offset; u16 first, count; };  // inside: dot(normal, p) <= offset; its corners in `loops`
        struct Edge { u16 a, b, faceA, faceB; };
        std::vector<Vec3> points;
        std::vector<Face> faces;
        std::vector<u16> loops;  // anticlockwise around the normal: outwards of a side is cross(next - corner, normal)
        std::vector<Edge> edges;
        Vec3 center{};           // of mass
        f32 volume{ 0.0f };
        f32 inertia[6]{};        // of 1 kg around `center`: xx, yy, zz, xy, xz, yz
        AABB bounds{};
    };
    inline constexpr u32 kHullPoints = 32;
    // The hull of at most `most` of the points, those that stand out most. Flat or tiny things become a thin box.
    [[nodiscard]] std::shared_ptr<const ConvexHull> buildConvexHull(std::span<const Vec3> points, u32 most = kHullPoints);
    [[nodiscard]] std::shared_ptr<const ConvexHull> scaledHull(const ConvexHull& hull, const Vec3& scale);

    struct CollisionMesh
    {
        std::vector<Vec3> points;
        std::vector<u32> indices;      // three for a triangle, outwards by the winding of the engine (clockwise)
        std::vector<Vec3> normals;     // one for a triangle
        std::vector<u8> sharp;         // one for a triangle, bit i: side i can be hit. Not set where the ground goes on: a box slides over it. Bit 3: fromAbove
        bool fromAbove{ false };       // some of them are
        BoxTree tree;                  // over the triangles
        AABB bounds{};
        [[nodiscard]] usize triangles() const noexcept { return indices.size() / 3; }
    };
    // `fromAbove`, one for a triangle: it holds only what comes down on it (T25.7). Empty: none.
    [[nodiscard]] std::shared_ptr<const CollisionMesh> buildCollisionMesh(std::span<const Vec3> points, std::span<const u32> indices, std::span<const u8> fromAbove = {});
    inline constexpr f32 kFromAboveMark = 2.0f;  // in Vertex::tangent.w of all three corners says the same

    // Of a mesh of the project; kept until the mesh changes. Any thread. Meshes with more triangles use a coarser level.
    inline constexpr u32 kMostCollisionTriangles = 60000;
    [[nodiscard]] std::shared_ptr<const ConvexHull> hullOf(const content::MeshAsset& mesh, const Vec3& scale = { 1, 1, 1 });
    [[nodiscard]] std::shared_ptr<const CollisionMesh> collisionMeshOf(const content::MeshAsset& mesh);
}
