#include <Acheron/Content/LightmapBaker.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>

namespace acheron
{
    namespace
    {
        struct TriData
        {
            Vec3 a, b, c;
            Vec3 centroid;
        };

        struct BvhNode
        {
            AABB bounds{};
            i32  left{ -1 };
            i32  right{ -1 };
            u32  start{ 0 };
            u32  count{ 0 };
        };

        class TriangleBvh
        {
        public:
            void build(const std::vector<Vertex>& vertices, const std::vector<u32>& indices)
            {
                m_tris.clear();
                m_nodes.clear();
                const u32 triCount = static_cast<u32>(indices.size() / 3);
                m_tris.reserve(triCount);
                for (u32 t = 0; t < triCount; ++t)
                {
                    const Vec3 a = vertices[indices[3 * t]].position;
                    const Vec3 b = vertices[indices[3 * t + 1]].position;
                    const Vec3 c = vertices[indices[3 * t + 2]].position;
                    m_tris.push_back(TriData{ a, b, c, (a + b + c) / 3.0f });
                }
                if (m_tris.empty()) return;
                m_nodes.reserve(m_tris.size() * 2 + 1);
                buildNode(0, static_cast<i32>(m_tris.size()));
            }

            [[nodiscard]] bool anyHit(const Vec3& origin, const Vec3& dir, f32 maxT) const
            {
                if (m_nodes.empty()) return false;
                return anyHitNode(0, origin, dir, maxT);
            }

        private:
            i32 buildNode(i32 lo, i32 hi)
            {
                const i32 nodeIndex = static_cast<i32>(m_nodes.size());
                m_nodes.push_back(BvhNode{});

                AABB cb;
                for (i32 i = lo; i < hi; ++i) cb.expand(m_tris[i].centroid);

                if (hi - lo <= 4)
                {
                    BvhNode& n = m_nodes[nodeIndex];
                    n.start = static_cast<u32>(lo);
                    n.count = static_cast<u32>(hi - lo);
                    n.bounds = boundsOf(lo, hi);
                    return nodeIndex;
                }

                const Vec3 ext = cb.extents();
                i32 axis = 0;
                if (ext.y > ext.x && ext.y >= ext.z) axis = 1;
                else if (ext.z > ext.x && ext.z >= ext.y) axis = 2;

                const i32 mid = lo + (hi - lo) / 2;
                std::nth_element(m_tris.begin() + lo, m_tris.begin() + mid, m_tris.begin() + hi,
                    [&](const TriData& a, const TriData& b) { return a.centroid[axis] < b.centroid[axis]; });

                const i32 left = buildNode(lo, mid);
                const i32 right = buildNode(mid, hi);

                BvhNode& n = m_nodes[nodeIndex];
                n.left = left;
                n.right = right;
                n.count = 0;
                n.bounds = m_nodes[left].bounds;
                n.bounds.expand(m_nodes[right].bounds);
                return nodeIndex;
            }

            [[nodiscard]] AABB boundsOf(i32 lo, i32 hi) const
            {
                AABB b;
                for (i32 i = lo; i < hi; ++i)
                {
                    b.expand(m_tris[i].a);
                    b.expand(m_tris[i].b);
                    b.expand(m_tris[i].c);
                }
                return b;
            }

            [[nodiscard]] static bool rayTri(const Vec3& o, const Vec3& d,
                const Vec3& a, const Vec3& b, const Vec3& c, f32& outT) noexcept
            {
                const Vec3 e1 = b - a;
                const Vec3 e2 = c - a;
                const Vec3 p = Vec3::cross(d, e2);
                const f32 det = Vec3::dot(e1, p);
                if (std::abs(det) < 1e-12f) return false;
                const f32 inv = 1.0f / det;
                const Vec3 tvec = o - a;
                const f32 u = Vec3::dot(tvec, p) * inv;
                if (u < 0.0f || u > 1.0f) return false;
                const Vec3 q = Vec3::cross(tvec, e1);
                const f32 v = Vec3::dot(d, q) * inv;
                if (v < 0.0f || u + v > 1.0f) return false;
                const f32 t = Vec3::dot(e2, q) * inv;
                if (t <= 1e-6f) return false;
                outT = t;
                return true;
            }

            [[nodiscard]] bool anyHitNode(i32 nodeIdx, const Vec3& o, const Vec3& d, f32 maxT) const
            {
                const BvhNode& n = m_nodes[nodeIdx];
                f32 tAABB = 0.0f;
                if (!Ray{ o, d }.intersectAABB(n.bounds, tAABB) || tAABB > maxT)
                    return false;

                if (n.count > 0)
                {
                    for (u32 i = 0; i < n.count; ++i)
                    {
                        const TriData& t = m_tris[n.start + i];
                        f32 tHit = 0.0f;
                        if (rayTri(o, d, t.a, t.b, t.c, tHit) && tHit <= maxT)
                            return true;
                    }
                    return false;
                }
                return anyHitNode(n.left, o, d, maxT) || anyHitNode(n.right, o, d, maxT);
            }

            std::vector<TriData> m_tris;
            std::vector<BvhNode> m_nodes;
        };

        f32 radicalInverseVdC(u32 bits) noexcept
        {
            bits = (bits << 16u) | (bits >> 16u);
            bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
            bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
            bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
            bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
            return static_cast<f32>(bits) * 2.3283064365386963e-10f;
        }

        Vec3 cosineHemisphere(u32 sample, u32 count, const Vec3& normal) noexcept
        {
            const f32 u1 = (static_cast<f32>(sample) + 0.5f) / static_cast<f32>(count);
            const f32 u2 = radicalInverseVdC(sample);
            const f32 r = std::sqrt(u1);
            const f32 phi = kTwoPi * u2;
            const Vec3 local{ r * std::cos(phi), r * std::sin(phi), std::sqrt(std::max(0.0f, 1.0f - u1)) };

            Vec3 tangent = Vec3::cross(normal, std::abs(normal.y) < 0.99f ? Vec3::unitY() : Vec3::unitX());
            if (tangent.lengthSq() < 1e-12f) tangent = Vec3::unitX();
            tangent = tangent.normalized();
            const Vec3 bitangent = Vec3::cross(normal, tangent);
            return (tangent * local.x + bitangent * local.y + normal * local.z).normalized();
        }

        u32 nextPow2(u32 v) noexcept
        {
            u32 p = 1;
            while (p < v) p <<= 1;
            return p;
        }
    }

    LightmapAtlas LightmapBaker::unwrap(
        const std::vector<Vertex>& vertices,
        const std::vector<u32>&    indices,
        const LightmapBakeOptions& options)
    {
        LightmapAtlas atlas;
        atlas.width = nextPow2(std::max<u32>(1u, options.atlasResolution));
        atlas.height = atlas.width;
        atlas.padding = options.padding;
        atlas.texcoords.assign(vertices.size(), Vec2{ 0.0f, 0.0f });

        const u32 triCount = static_cast<u32>(indices.size() / 3);
        atlas.chartCount = triCount;
        if (triCount == 0) return atlas;

        std::vector<f32> maxEdge(triCount);
        f64 sumSq = 0.0;
        for (u32 t = 0; t < triCount; ++t)
        {
            const Vec3 p0 = vertices[indices[3 * t]].position;
            const Vec3 p1 = vertices[indices[3 * t + 1]].position;
            const Vec3 p2 = vertices[indices[3 * t + 2]].position;
            const f32 e = (std::max)((p1 - p0).length(), (std::max)((p2 - p1).length(), (p2 - p0).length()));
            maxEdge[t] = e;
            sumSq += static_cast<f64>(e) * e;
        }

        // Choose a texel density that keeps the packed charts (plus padding)
        // comfortably inside the atlas even with shelf-packing slack.
        const f32 density = static_cast<f32>(0.5 * atlas.width / std::sqrt(std::max(sumSq, 1e-9)));
        const f32 pad = static_cast<f32>(options.padding);

        struct Placement { u32 tri; f32 x, y, inner; };
        std::vector<Placement> order(triCount);
        for (u32 t = 0; t < triCount; ++t) order[t] = Placement{ t, 0, 0, 0 };
        std::sort(order.begin(), order.end(), [&](const Placement& a, const Placement& b) {
            return maxEdge[a.tri] > maxEdge[b.tri];
        });

        f32 cursorX = pad, cursorY = pad, shelfH = 0.0f;
        const f32 res = static_cast<f32>(atlas.width);
        for (Placement& pl : order)
        {
            f32 inner = maxEdge[pl.tri] * density;
            inner = std::clamp(inner, 2.0f, res - 2.0f * pad);
            const f32 tile = inner + 2.0f * pad;
            if (cursorX + tile > res)
            {
                cursorX = pad;
                cursorY += shelfH + pad;
                shelfH = 0.0f;
            }
            pl.x = cursorX;
            pl.y = cursorY;
            pl.inner = inner;
            cursorX += tile + pad;
            shelfH = (std::max)(shelfH, tile);

            const u32 i0 = indices[3 * pl.tri];
            const u32 i1 = indices[3 * pl.tri + 1];
            const u32 i2 = indices[3 * pl.tri + 2];
            const f32 ox = pl.x + pad;
            const f32 oy = pl.y + pad;
            atlas.texcoords[i0] = Vec2{ ox, oy } / res;
            atlas.texcoords[i1] = Vec2{ ox + inner, oy } / res;
            atlas.texcoords[i2] = Vec2{ ox, oy + inner } / res;
        }
        return atlas;
    }

    std::vector<Vec3> LightmapBaker::bakeVertexIrradiance(
        const std::vector<Vertex>& vertices,
        const std::vector<u32>&    indices,
        const LightmapBakeOptions& options)
    {
        std::vector<Vec3> irradiance(vertices.size(), Vec3::zero());
        if (vertices.empty() || indices.empty())
            return irradiance;

        TriangleBvh bvh;
        bvh.build(vertices, indices);

        const Vec3 sunDir = options.sunDirection.normalized();
        const u32 samples = std::max<u32>(1u, options.hemisphereSamples);

        for (usize vi = 0; vi < vertices.size(); ++vi)
        {
            Vec3 n = vertices[vi].normal;
            if (n.lengthSq() < 1e-9f) n = Vec3::unitY();
            n = n.normalized();
            const Vec3 origin = vertices[vi].position + n * options.normalBias;

            Vec3 skyAccum = Vec3::zero();
            for (u32 s = 0; s < samples; ++s)
            {
                const Vec3 dir = cosineHemisphere(s, samples, n);
                if (!bvh.anyHit(origin, dir, options.maxRayDistance))
                    skyAccum += options.skyColor;
            }
            const Vec3 sky = skyAccum / static_cast<f32>(samples);

            Vec3 sun = Vec3::zero();
            const f32 ndl = std::max(0.0f, Vec3::dot(n, sunDir));
            if (ndl > 0.0f && !bvh.anyHit(origin, sunDir, options.maxRayDistance))
                sun = options.sunColor * (options.sunIntensity * ndl);

            irradiance[vi] = sky + sun;
        }
        return irradiance;
    }

    std::vector<Vec3> LightmapBaker::bakeLightmapImage(
        const LightmapAtlas&       atlas,
        const std::vector<Vertex>& vertices,
        const std::vector<u32>&    indices,
        const std::vector<Vec3>&   vertexIrradiance,
        const LightmapBakeOptions& options)
    {
        (void)vertices;
        const u32 w = atlas.width;
        const u32 h = atlas.height;
        std::vector<Vec3> image(static_cast<usize>(w) * h, Vec3::zero());
        const u32 triCount = static_cast<u32>(indices.size() / 3);
        if (vertexIrradiance.empty()) return image;

        for (u32 t = 0; t < triCount; ++t)
        {
            const u32 i0 = indices[3 * t];
            const u32 i1 = indices[3 * t + 1];
            const u32 i2 = indices[3 * t + 2];
            const Vec2 uv0 = atlas.texcoords[i0] * static_cast<f32>(w);
            const Vec2 uv1 = atlas.texcoords[i1] * static_cast<f32>(w);
            const Vec2 uv2 = atlas.texcoords[i2] * static_cast<f32>(h);

            const f32 minX = (std::max)(0.0f, (std::min)(uv0.x, (std::min)(uv1.x, uv2.x)));
            const f32 maxX = (std::min)(static_cast<f32>(w), (std::max)(uv0.x, (std::max)(uv1.x, uv2.x)));
            const f32 minY = (std::max)(0.0f, (std::min)(uv0.y, (std::min)(uv1.y, uv2.y)));
            const f32 maxY = (std::min)(static_cast<f32>(h), (std::max)(uv0.y, (std::max)(uv1.y, uv2.y)));

            const f32 denom = (uv1.y - uv2.y) * (uv0.x - uv2.x) + (uv2.x - uv1.x) * (uv0.y - uv2.y);
            if (std::abs(denom) < 1e-12f) continue;

            const i32 x0 = static_cast<i32>(std::floor(minX));
            const i32 x1 = static_cast<i32>(std::ceil(maxX));
            const i32 y0 = static_cast<i32>(std::floor(minY));
            const i32 y1 = static_cast<i32>(std::ceil(maxY));
            for (i32 py = y0; py <= y1; ++py)
            {
                if (py < 0 || py >= static_cast<i32>(h)) continue;
                for (i32 px = x0; px <= x1; ++px)
                {
                    if (px < 0 || px >= static_cast<i32>(w)) continue;
                    const f32 sx = static_cast<f32>(px) + 0.5f;
                    const f32 sy = static_cast<f32>(py) + 0.5f;
                    const f32 b0 = ((uv1.y - uv2.y) * (sx - uv2.x) + (uv2.x - uv1.x) * (sy - uv2.y)) / denom;
                    const f32 b1 = ((uv2.y - uv0.y) * (sx - uv2.x) + (uv0.x - uv2.x) * (sy - uv2.y)) / denom;
                    const f32 b2 = 1.0f - b0 - b1;
                    if (b0 < 0.0f || b1 < 0.0f || b2 < 0.0f) continue;
                    image[static_cast<usize>(py) * w + px] =
                        vertexIrradiance[i0] * b0 + vertexIrradiance[i1] * b1 + vertexIrradiance[i2] * b2;
                }
            }
        }
        (void)options;
        return image;
    }
}