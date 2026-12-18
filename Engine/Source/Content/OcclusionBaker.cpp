#include <Acheron/Content/OcclusionBaker.h>

#include <algorithm>
#include <cmath>
#include <limits>

namespace acheron
{
    namespace
    {
        struct Tri
        {
            Vec3 a, b, c, centroid;
        };

        struct Node
        {
            AABB bounds{};
            i32  left{ -1 };
            i32  right{ -1 };
            u32  start{ 0 };
            u32  count{ 0 };
        };

        class OccluderBvh
        {
        public:
            void build(const std::vector<Vertex>& vertices, const std::vector<u32>& indices)
            {
                m_tris.clear();
                m_nodes.clear();
                const u32 n = static_cast<u32>(indices.size() / 3);
                m_tris.reserve(n);
                for (u32 t = 0; t < n; ++t)
                {
                    const Vec3 a = vertices[indices[3 * t]].position;
                    const Vec3 b = vertices[indices[3 * t + 1]].position;
                    const Vec3 c = vertices[indices[3 * t + 2]].position;
                    m_tris.push_back(Tri{ a, b, c, (a + b + c) / 3.0f });
                }
                if (m_tris.empty()) return;
                m_nodes.reserve(m_tris.size() * 2 + 1);
                buildNode(0, static_cast<i32>(m_tris.size()));
            }

            [[nodiscard]] bool blocked(const Vec3& o, const Vec3& d, f32 maxT) const
            {
                return !m_nodes.empty() && hitNode(0, o, d, maxT);
            }

        private:
            i32 buildNode(i32 lo, i32 hi)
            {
                const i32 idx = static_cast<i32>(m_nodes.size());
                m_nodes.push_back(Node{});
                AABB cb;
                for (i32 i = lo; i < hi; ++i) cb.expand(m_tris[i].centroid);

                if (hi - lo <= 4)
                {
                    Node& n = m_nodes[idx];
                    n.start = static_cast<u32>(lo);
                    n.count = static_cast<u32>(hi - lo);
                    for (i32 i = lo; i < hi; ++i)
                    {
                        n.bounds.expand(m_tris[i].a);
                        n.bounds.expand(m_tris[i].b);
                        n.bounds.expand(m_tris[i].c);
                    }
                    return idx;
                }

                const Vec3 ext = cb.extents();
                i32 axis = 0;
                if (ext.y > ext.x && ext.y >= ext.z) axis = 1;
                else if (ext.z > ext.x && ext.z >= ext.y) axis = 2;
                const i32 mid = lo + (hi - lo) / 2;
                std::nth_element(m_tris.begin() + lo, m_tris.begin() + mid, m_tris.begin() + hi,
                    [&](const Tri& a, const Tri& b) { return a.centroid[axis] < b.centroid[axis]; });

                const i32 l = buildNode(lo, mid);
                const i32 r = buildNode(mid, hi);
                Node& n = m_nodes[idx];
                n.left = l;
                n.right = r;
                n.count = 0;
                n.bounds = m_nodes[l].bounds;
                n.bounds.expand(m_nodes[r].bounds);
                return idx;
            }

            [[nodiscard]] static bool rayTri(const Vec3& o, const Vec3& d,
                const Vec3& a, const Vec3& b, const Vec3& c, f32& outT) noexcept
            {
                const Vec3 e1 = b - a, e2 = c - a;
                const Vec3 p = Vec3::cross(d, e2);
                const f32 det = Vec3::dot(e1, p);
                if (std::abs(det) < 1e-12f) return false;
                const f32 inv = 1.0f / det;
                const Vec3 tv = o - a;
                const f32 u = Vec3::dot(tv, p) * inv;
                if (u < 0.0f || u > 1.0f) return false;
                const Vec3 q = Vec3::cross(tv, e1);
                const f32 v = Vec3::dot(d, q) * inv;
                if (v < 0.0f || u + v > 1.0f) return false;
                const f32 t = Vec3::dot(e2, q) * inv;
                if (t <= 1e-6f) return false;
                outT = t;
                return true;
            }

            [[nodiscard]] bool hitNode(i32 idx, const Vec3& o, const Vec3& d, f32 maxT) const
            {
                const Node& n = m_nodes[idx];
                f32 tA = 0.0f;
                if (!Ray{ o, d }.intersectAABB(n.bounds, tA) || tA > maxT) return false;
                if (n.count > 0)
                {
                    for (u32 i = 0; i < n.count; ++i)
                    {
                        const Tri& t = m_tris[n.start + i];
                        f32 tH = 0.0f;
                        if (rayTri(o, d, t.a, t.b, t.c, tH) && tH <= maxT) return true;
                    }
                    return false;
                }
                return hitNode(n.left, o, d, maxT) || hitNode(n.right, o, d, maxT);
            }

            std::vector<Tri>  m_tris;
            std::vector<Node> m_nodes;
        };
    }

    bool OcclusionBaker::isVisible(
        const Vec3& from,
        const Vec3& to,
        const std::vector<Vertex>& occluderVertices,
        const std::vector<u32>&    occluderIndices,
        const OcclusionBakeOptions& options)
    {
        if (occluderVertices.empty() || occluderIndices.empty())
            return true;
        const Vec3 delta = to - from;
        const f32 dist = delta.length();
        if (dist < 1e-6f) return true;
        const Vec3 dir = delta / dist;
        OccluderBvh bvh;
        bvh.build(occluderVertices, occluderIndices);
        return !bvh.blocked(from, dir, dist - options.rayEpsilon);
    }

    std::vector<std::vector<u32>> OcclusionBaker::bakePvs(
        const std::vector<OcclusionCell>& cells,
        const std::vector<Vertex>&        occluderVertices,
        const std::vector<u32>&           occluderIndices,
        const OcclusionBakeOptions&       options)
    {
        const usize n = cells.size();
        std::vector<std::vector<u32>> pvs(n);
        if (n == 0) return pvs;

        OccluderBvh bvh;
        const bool hasOccluders = !occluderVertices.empty() && !occluderIndices.empty();
        if (hasOccluders) bvh.build(occluderVertices, occluderIndices);

        for (usize i = 0; i < n; ++i)
        {
            const Vec3 from = cells[i].center();
            if (options.includeSelf) pvs[i].push_back(static_cast<u32>(i));
            for (usize j = 0; j < n; ++j)
            {
                if (i == j) continue;
                const Vec3 to = cells[j].center();
                const Vec3 delta = to - from;
                const f32 dist = delta.length();
                if (dist > options.maxVisibilityDistance) continue;
                if (!hasOccluders)
                {
                    pvs[i].push_back(static_cast<u32>(j));
                    continue;
                }
                const Vec3 dir = delta / dist;
                if (!bvh.blocked(from, dir, dist - options.rayEpsilon))
                    pvs[i].push_back(static_cast<u32>(j));
            }
            std::sort(pvs[i].begin(), pvs[i].end());
        }
        return pvs;
    }
}