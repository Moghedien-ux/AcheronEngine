#include <Acheron/Content/MeshOptimizer.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <queue>
#include <unordered_map>
#include <unordered_set>

namespace acheron
{
    namespace
    {
        // Symmetric 4x4 quadric error metric.
        struct Quadric
        {
            f32 m[4][4]{};

            void addOuter(const f32 v[4]) noexcept
            {
                for (int i = 0; i < 4; ++i)
                    for (int j = 0; j < 4; ++j)
                        m[i][j] += v[i] * v[j];
            }

            void add(const Quadric& o) noexcept
            {
                for (int i = 0; i < 4; ++i)
                    for (int j = 0; j < 4; ++j)
                        m[i][j] += o.m[i][j];
            }

            [[nodiscard]] f32 evaluate(const Vec3& p) const noexcept
            {
                const f32 v[4] = { p.x, p.y, p.z, 1.0f };
                f32 e = 0.0f;
                for (int i = 0; i < 4; ++i)
                    for (int j = 0; j < 4; ++j)
                        e += v[i] * m[i][j] * v[j];
                return e;
            }

            // Optimal point minimizing the quadric; falls back to midpoint when
            // the matrix is (near) singular (boundary / non-manifold edges).
            [[nodiscard]] Vec3 optimal(const Vec3& a, const Vec3& b) const noexcept
            {
                const f32 A00 = m[0][0], A01 = m[0][1], A02 = m[0][2];
                const f32 A10 = m[1][0], A11 = m[1][1], A12 = m[1][2];
                const f32 A20 = m[2][0], A21 = m[2][1], A22 = m[2][2];
                const f32 b0 = m[0][3], b1 = m[1][3], b2 = m[2][3];

                const f32 det =
                    A00 * (A11 * A22 - A12 * A21) -
                    A01 * (A10 * A22 - A12 * A20) +
                    A02 * (A10 * A21 - A11 * A20);

                if (std::abs(det) < 1e-12f)
                    return (a + b) * 0.5f;

                const f32 invDet = 1.0f / det;
                // x = A^-1 * (-b)
                const f32 x = -(A11 * A22 - A12 * A21) * b0 * invDet
                              + (A01 * A22 - A02 * A21) * b1 * invDet
                              - (A01 * A12 - A02 * A11) * b2 * invDet;
                const f32 y = -(A02 * A20 - A00 * A22) * b0 * invDet
                              + (A00 * A22 - A02 * A20) * b1 * invDet
                              - (A00 * A12 - A02 * A10) * b2 * invDet;
                const f32 z = -(A01 * A20 - A00 * A21) * b0 * invDet
                              + (A00 * A21 - A01 * A20) * b1 * invDet
                              - (A00 * A11 - A01 * A10) * b2 * invDet;

                // Guard against wild solutions from ill-conditioned matrices.
                const Vec3 mid = (a + b) * 0.5f;
                const Vec3 opt{ x, y, z };
                const f32 maxExtent = (a - b).length();
                if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) ||
                    (opt - mid).length() > maxExtent * 4.0f + 1.0f)
                    return mid;
                return opt;
            }
        };

        struct WeldKey
        {
            i32 x{ 0 }, y{ 0 }, z{ 0 };
            bool operator==(const WeldKey& o) const noexcept { return x == o.x && y == o.y && z == o.z; }
        };

        struct WeldKeyHash
        {
            [[nodiscard]] usize operator()(const WeldKey& k) const noexcept
            {
                u64 h = 1469598103934665603ull;
                auto mix = [&](u64 v) { h ^= v; h *= 1099511628211ull; };
                mix(static_cast<u32>(k.x));
                mix(static_cast<u32>(k.y));
                mix(static_cast<u32>(k.z));
                return static_cast<usize>(h);
            }
        };

        struct Tri
        {
            u32 a{ 0 }, b{ 0 }, c{ 0 };
        };

        struct EdgeCost
        {
            f32 cost{ 0.0f };
            u32 a{ 0 }, b{ 0 };
            u32 va{ 0 }, vb{ 0 };
        };

        struct EdgeCostCompare
        {
            [[nodiscard]] bool operator()(const EdgeCost& l, const EdgeCost& r) const noexcept
            {
                return l.cost > r.cost; // min-heap
            }
        };

        [[nodiscard]] bool triContains(const Tri& t, u32 v) noexcept
        {
            return t.a == v || t.b == v || t.c == v;
        }

        void planeFromTri(const Vec3& p0, const Vec3& p1, const Vec3& p2, f32 out[4]) noexcept
        {
            Vec3 n = Vec3::cross(p1 - p0, p2 - p0);
            const f32 len = n.length();
            if (len < 1e-12f)
            {
                out[0] = out[1] = out[2] = out[3] = 0.0f;
                return;
            }
            n = n / len;
            out[0] = n.x;
            out[1] = n.y;
            out[2] = n.z;
            out[3] = -Vec3::dot(n, p0);
        }
    }

    SimplifiedMesh MeshOptimizer::simplify(
        const std::vector<Vertex>& vertices,
        const std::vector<u32>&    indices,
        const MeshLodOptions&      options)
    {
        SimplifiedMesh result;
        result.sourceTriangleCount = static_cast<u32>(indices.size() / 3);
        if (vertices.empty() || indices.size() < 3)
            return result;

        const f32 ratio = std::clamp(options.targetTriangleRatio, 0.0f, 1.0f);
        if (ratio >= 0.999f)
        {
            result.vertices = vertices;
            result.indices  = indices;
            result.normalizedError = 0.0f;
            return result;
        }

        // ---- Weld coincident vertices (optional) ----
        std::vector<Vertex> W;
        std::vector<u32> remap(vertices.size());
        if (options.weldByPosition)
        {
            W.reserve(vertices.size());
            std::unordered_map<WeldKey, u32, WeldKeyHash> weld;
            weld.reserve(vertices.size() * 2);
            for (usize i = 0; i < vertices.size(); ++i)
            {
                const Vec3& p = vertices[i].position;
                const WeldKey key{
                    static_cast<i32>(std::llround(p.x * 100000.0f)),
                    static_cast<i32>(std::llround(p.y * 100000.0f)),
                    static_cast<i32>(std::llround(p.z * 100000.0f))
                };
                auto it = weld.find(key);
                if (it == weld.end())
                {
                    const u32 id = static_cast<u32>(W.size());
                    weld.emplace(key, id);
                    W.push_back(vertices[i]);
                    remap[i] = id;
                }
                else
                {
                    remap[i] = it->second;
                }
            }
        }
        else
        {
            W = vertices;
            for (usize i = 0; i < remap.size(); ++i) remap[i] = static_cast<u32>(i);
        }

        // ---- Build triangle list ----
        std::vector<Tri> tris;
        tris.reserve(indices.size() / 3);
        for (usize t = 0; t + 2 < indices.size(); t += 3)
        {
            const u32 a = remap[indices[t]];
            const u32 b = remap[indices[t + 1]];
            const u32 c = remap[indices[t + 2]];
            if (a == b || b == c || a == c) continue;
            tris.push_back(Tri{ a, b, c });
        }

        const u32 nV       = static_cast<u32>(W.size());
        const u32 origTri  = static_cast<u32>(tris.size());
        result.sourceTriangleCount = origTri;
        if (nV == 0 || origTri == 0)
        {
            result.vertices = std::move(W);
            result.indices = indices;
            return result;
        }

        // ---- Vertex -> incident triangles ----
        std::vector<std::vector<u32>> vertTris(nV);
        for (u32 ti = 0; ti < origTri; ++ti)
        {
            vertTris[tris[ti].a].push_back(ti);
            vertTris[tris[ti].b].push_back(ti);
            vertTris[tris[ti].c].push_back(ti);
        }

        // ---- Per-vertex quadrics ----
        std::vector<Quadric> Q(nV);
        AABB posBounds;
        for (const auto& v : W) posBounds.expand(v.position);
        const Vec3 diagV = posBounds.extents() * 2.0f;
        const f32 diagSq = std::max(diagV.lengthSq(), 1e-12f);

        for (u32 ti = 0; ti < origTri; ++ti)
        {
            const Tri& t = tris[ti];
            f32 pl[4];
            planeFromTri(W[t.a].position, W[t.b].position, W[t.c].position, pl);
            Q[t.a].addOuter(pl);
            Q[t.b].addOuter(pl);
            Q[t.c].addOuter(pl);
        }

        std::vector<char> activeV(nV, 1);
        std::vector<char> triAlive(tris.size(), 1);
        std::vector<u32>  ver(nV, 0);

        std::priority_queue<EdgeCost, std::vector<EdgeCost>, EdgeCostCompare> queue;
        std::unordered_set<u64> queuedEdges;

        auto edgeKey = [](u32 a, u32 b) -> u64 {
            if (a > b) std::swap(a, b);
            return (static_cast<u64>(a) << 32) | b;
        };

        auto computeCost = [&](u32 a, u32 b) -> f32 {
            Quadric qab = Q[a];
            qab.add(Q[b]);
            const Vec3 p = qab.optimal(W[a].position, W[b].position);
            return qab.evaluate(p) / diagSq;
        };

        auto pushEdge = [&](u32 a, u32 b) {
            if (a == b || !activeV[a] || !activeV[b]) return;
            const u64 key = edgeKey(a, b);
            if (!queuedEdges.insert(key).second) return;
            queue.push(EdgeCost{ computeCost(a, b), a, b, ver[a], ver[b] });
        };

        for (u32 ti = 0; ti < origTri; ++ti)
        {
            const Tri& t = tris[ti];
            pushEdge(t.a, t.b);
            pushEdge(t.b, t.c);
            pushEdge(t.c, t.a);
        }

        auto edgeExists = [&](u32 a, u32 b) -> bool {
            for (const u32 ti : vertTris[a])
                if (triAlive[ti] && triContains(tris[ti], b)) return true;
            return false;
        };

        u32 target = static_cast<u32>(std::floor(origTri * ratio));
        target = std::clamp(target, std::min<u32>(4u, origTri), origTri);

        u32 aliveCount = origTri;
        u32 iterations = 0;
        f32 maxError   = 0.0f;

        while (aliveCount > target && !queue.empty() && iterations < options.maxIterations)
        {
            const EdgeCost e = queue.top();
            queue.pop();
            ++iterations;

            if (e.va != ver[e.a] || e.vb != ver[e.b]) continue;
            if (!activeV[e.a] || !activeV[e.b] || e.a == e.b) continue;
            if (!edgeExists(e.a, e.b)) continue;
            if (e.cost > options.maxCollapseError) break;

            const u32 a = e.a;
            const u32 b = e.b;

            Quadric qab = Q[a];
            qab.add(Q[b]);
            const Vec3 p = qab.optimal(W[a].position, W[b].position);
            maxError = (std::max)(maxError, qab.evaluate(p) / diagSq);

            // Redirect triangles incident to b -> a.
            for (const u32 ti : vertTris[b])
            {
                if (!triAlive[ti]) continue;
                Tri& t = tris[ti];
                if (t.a == b) t.a = a;
                if (t.b == b) t.b = a;
                if (t.c == b) t.c = a;
                if (t.a == t.b || t.b == t.c || t.a == t.c)
                {
                    triAlive[ti] = 0;
                    --aliveCount;
                }
                else
                {
                    vertTris[a].push_back(ti);
                }
            }
            vertTris[b].clear();
            activeV[b] = 0;
            ++ver[b];

            W[a].position = p;
            Q[a] = qab;
            ++ver[a];
            queuedEdges.clear();

            for (const u32 ti : vertTris[a])
            {
                if (!triAlive[ti]) continue;
                const Tri& t = tris[ti];
                pushEdge(a, t.b);
                pushEdge(a, t.c);
            }
        }

        // ---- Compact output ----
        std::vector<u32> newIndex;
        newIndex.reserve(aliveCount * 3);
        for (usize ti = 0; ti < tris.size(); ++ti)
        {
            if (!triAlive[ti]) continue;
            const Tri& t = tris[ti];
            newIndex.push_back(t.a);
            newIndex.push_back(t.b);
            newIndex.push_back(t.c);
        }

        result.vertices.resize(nV);
        for (u32 i = 0; i < nV; ++i)
        {
            result.vertices[i] = W[i];
            result.vertices[i].position = W[i].position;
        }
        result.indices = std::move(newIndex);
        result.normalizedError = std::sqrt(maxError);
        return result;
    }

    std::vector<SimplifiedMesh> MeshOptimizer::buildLodChain(
        const std::vector<Vertex>& vertices,
        const std::vector<u32>&    indices,
        const std::vector<f32>&    ratios)
    {
        std::vector<SimplifiedMesh> chain;
        chain.reserve(ratios.size());
        for (const f32 r : ratios)
        {
            MeshLodOptions opt{};
            opt.targetTriangleRatio = r;
            chain.push_back(simplify(vertices, indices, opt));
        }
        return chain;
    }

    MeshClusterSet MeshOptimizer::buildClusters(
        const std::vector<Vertex>& vertices,
        const std::vector<u32>&    indices,
        u32                        maxTrianglesPerCluster)
    {
        MeshClusterSet set;
        const u32 triCount = static_cast<u32>(indices.size() / 3);
        set.sourceTriangleCount = triCount;
        if (vertices.empty() || triCount == 0)
            return set;

        maxTrianglesPerCluster = std::max<u32>(1u, maxTrianglesPerCluster);

        struct TriRef
        {
            Tri  tri;
            u32  original;
            Vec3 centroid;
        };

        std::vector<TriRef> refs;
        refs.reserve(triCount);
        AABB overall;
        for (u32 t = 0; t < triCount; ++t)
        {
            const Vec3 p0 = vertices[indices[3 * t]].position;
            const Vec3 p1 = vertices[indices[3 * t + 1]].position;
            const Vec3 p2 = vertices[indices[3 * t + 2]].position;
            const Vec3 c = (p0 + p1 + p2) / 3.0f;
            refs.push_back(TriRef{ Tri{ indices[3 * t], indices[3 * t + 1], indices[3 * t + 2] }, t, c });
            overall.expand(p0);
            overall.expand(p1);
            overall.expand(p2);
        }
        set.bounds = overall;

        set.clusters.reserve(triCount / maxTrianglesPerCluster + 1);
        set.clusterBvh.reserve(triCount / maxTrianglesPerCluster + 1);
        set.triangleRemap.reserve(triCount);

        std::function<u32(i32, i32, u32)> buildNode = [&](i32 lo, i32 hi, u32 depth) -> u32 {
            const u32 nodeIndex = static_cast<u32>(set.clusterBvh.size());
            set.clusterBvh.push_back(TriangleBvhNode{});

            AABB centroidBounds;
            for (i32 i = lo; i < hi; ++i) centroidBounds.expand(refs[i].centroid);

            const bool isLeaf = (hi - lo) <= static_cast<i32>(maxTrianglesPerCluster) || depth >= 24u;
            if (isLeaf)
            {
                MeshCluster cluster{};
                cluster.triangleStart = static_cast<u32>(set.triangleRemap.size());
                cluster.triangleCount = static_cast<u32>(hi - lo);
                for (i32 i = lo; i < hi; ++i)
                {
                    const TriRef& r = refs[i];
                    cluster.bounds.expand(vertices[r.tri.a].position);
                    cluster.bounds.expand(vertices[r.tri.b].position);
                    cluster.bounds.expand(vertices[r.tri.c].position);
                    set.triangleRemap.push_back(r.original);
                }
                const u32 clusterIndex = static_cast<u32>(set.clusters.size());
                set.clusters.push_back(std::move(cluster));

                TriangleBvhNode& node = set.clusterBvh[nodeIndex];
                node.bounds    = set.clusters.back().bounds;
                node.leftFirst = clusterIndex;
                node.triCount  = 1; // one cluster at this leaf
                return nodeIndex;
            }

            const Vec3 ext = centroidBounds.extents();
            i32 axis = 0;
            if (ext.y > ext.x && ext.y >= ext.z) axis = 1;
            else if (ext.z > ext.x && ext.z >= ext.y) axis = 2;

            const i32 mid = lo + (hi - lo) / 2;
            auto cmp = [&](const TriRef& a, const TriRef& b) { return a.centroid[axis] < b.centroid[axis]; };
            std::nth_element(refs.begin() + lo, refs.begin() + mid, refs.begin() + hi, cmp);

            const u32 left = buildNode(lo, mid, depth + 1);
            const u32 right = buildNode(mid, hi, depth + 1);

            TriangleBvhNode& node = set.clusterBvh[nodeIndex];
            node.bounds    = set.clusterBvh[left].bounds;
            node.bounds.expand(set.clusterBvh[right].bounds);
            node.leftFirst = left;
            node.triCount  = 0;
            return nodeIndex;
        };

        buildNode(0, static_cast<i32>(triCount), 0);
        return set;
    }

    SimplifiedMesh MeshOptimizer::simplifyMesh(const Mesh& mesh, const MeshLodOptions& options)
    {
        return simplify(mesh.vertices(), mesh.indices(), options);
    }

    MeshClusterSet MeshOptimizer::buildClustersForMesh(const Mesh& mesh, u32 maxTrianglesPerCluster)
    {
        return buildClusters(mesh.vertices(), mesh.indices(), maxTrianglesPerCluster);
    }
}