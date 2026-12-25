// T13.5 / T23.2 cloth, CPU side: see Cloth.h.
#include <Acheron/World/Cloth.h>
#include <Acheron/Core/JobSystem.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <queue>
#include <unordered_map>
#include <unordered_set>

namespace acheron::world
{
    using content::MeshData;
    using content::Vertex;

    namespace
    {
        struct Cell3
        {
            i32 x, y, z;
            bool operator==(const Cell3&) const = default;
        };
        struct Cell3Hash
        {
            usize operator()(const Cell3& c) const noexcept
            {
                return static_cast<usize>((static_cast<u64>(static_cast<u32>(c.x)) * 73856093ull) ^
                                          (static_cast<u64>(static_cast<u32>(c.y)) * 19349663ull) ^
                                          (static_cast<u64>(static_cast<u32>(c.z)) * 83492791ull));
            }
        };
        Cell3 cellOf(const Vec3& p, f32 size)
        {
            return { static_cast<i32>(std::floor(p.x / size)), static_cast<i32>(std::floor(p.y / size)), static_cast<i32>(std::floor(p.z / size)) };
        }

        // Ericson, Real-Time Collision Detection, 5.1.5.
        Vec3 closestOnTriangle(const Vec3& p, const Vec3& a, const Vec3& b, const Vec3& c, Vec3& w)
        {
            const Vec3 ab = b - a, ac = c - a, ap = p - a;
            const f32 d1 = Vec3::dot(ab, ap), d2 = Vec3::dot(ac, ap);
            if (d1 <= 0.0f && d2 <= 0.0f) { w = { 1, 0, 0 }; return a; }
            const Vec3 bp = p - b;
            const f32 d3 = Vec3::dot(ab, bp), d4 = Vec3::dot(ac, bp);
            if (d3 >= 0.0f && d4 <= d3) { w = { 0, 1, 0 }; return b; }
            const f32 vc = d1 * d4 - d3 * d2;
            if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f) { const f32 v = d1 / (d1 - d3); w = { 1 - v, v, 0 }; return a + ab * v; }
            const Vec3 cp = p - c;
            const f32 d5 = Vec3::dot(ab, cp), d6 = Vec3::dot(ac, cp);
            if (d6 >= 0.0f && d5 <= d6) { w = { 0, 0, 1 }; return c; }
            const f32 vb = d5 * d2 - d1 * d6;
            if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f) { const f32 v = d2 / (d2 - d6); w = { 1 - v, 0, v }; return a + ac * v; }
            const f32 va = d3 * d6 - d5 * d4;
            if (va <= 0.0f && d4 - d3 >= 0.0f && d5 - d6 >= 0.0f) { const f32 v = (d4 - d3) / ((d4 - d3) + (d5 - d6)); w = { 0, 1 - v, v }; return b + (c - b) * v; }
            const f32 sum = va + vb + vc;
            if (!(sum > 0.0f)) { w = { 1, 0, 0 }; return a; }
            w = { va / sum, vb / sum, vc / sum };
            return a * w.x + b * w.y + c * w.z;
        }

        struct RawPoint
        {
            Vec3 pos{};
            Vec3 normal{};
            u32 vertex{ 0 };
            f32 freedom{ 1.0f };
            f32 stiffness{ 1.0f };
            f32 bodyDistance{ -1.0f };
            bool pinned{ false };
        };

        struct Tri3 { u32 a, b, c; };

        // Spatial grid for fast nearest-triangle binding of 5k-50k visible vertices to a coarse proxy.
        class ProxyTriGrid
        {
        public:
            ProxyTriGrid(std::span<const Vec3> pos, std::span<const Tri3> tris) : m_pos(pos), m_tris(tris)
            {
                f64 edgeSum = 0.0;
                for (const Tri3& t : tris) edgeSum += (pos[t.b] - pos[t.a]).length();
                m_cell = std::clamp(tris.empty() ? 0.05f : static_cast<f32>(edgeSum / static_cast<f64>(tris.size())) * 2.0f, 0.01f, 1.0f);
                for (const Vec3& p : pos) m_box.expand(p);
                const Vec3 ext = m_box.max - m_box.min;
                m_cell = (std::max)(m_cell, (std::max)({ ext.x, ext.y, ext.z }) / 128.0f);
                for (u32 ti = 0; ti < tris.size(); ++ti)
                {
                    AABB b{};
                    b.expand(pos[tris[ti].a]);
                    b.expand(pos[tris[ti].b]);
                    b.expand(pos[tris[ti].c]);
                    const Cell3 lo = cellOf(b.min, m_cell), hi = cellOf(b.max, m_cell);
                    for (i32 x = lo.x; x <= hi.x; ++x)
                        for (i32 y = lo.y; y <= hi.y; ++y)
                            for (i32 z = lo.z; z <= hi.z; ++z)
                                m_cells[{ x, y, z }].push_back(ti);
                }
            }

            u32 nearest(const Vec3& p, Vec3& outBary) const
            {
                u32 best = ~0u;
                f32 bestD2 = 1e30f;
                const Cell3 c = cellOf(p, m_cell);
                for (i32 r = 1; r <= 4 && best == ~0u; ++r)
                {
                    for (i32 x = c.x - r; x <= c.x + r; ++x)
                        for (i32 y = c.y - r; y <= c.y + r; ++y)
                            for (i32 z = c.z - r; z <= c.z + r; ++z)
                                if (const auto it = m_cells.find({ x, y, z }); it != m_cells.end())
                                    for (const u32 ti : it->second)
                                    {
                                        Vec3 w{};
                                        const Vec3 q = closestOnTriangle(p, m_pos[m_tris[ti].a], m_pos[m_tris[ti].b], m_pos[m_tris[ti].c], w);
                                        if (const f32 d2 = (q - p).lengthSq(); d2 < bestD2) { bestD2 = d2; best = ti; outBary = w; }
                                    }
                }
                if (best == ~0u)
                {
                    for (u32 ti = 0; ti < m_tris.size(); ++ti)
                    {
                        Vec3 w{};
                        const Vec3 q = closestOnTriangle(p, m_pos[m_tris[ti].a], m_pos[m_tris[ti].b], m_pos[m_tris[ti].c], w);
                        if (const f32 d2 = (q - p).lengthSq(); d2 < bestD2) { bestD2 = d2; best = ti; outBary = w; }
                    }
                }
                return best;
            }

        private:
            std::span<const Vec3> m_pos;
            std::span<const Tri3> m_tris;
            std::unordered_map<Cell3, std::vector<u32>, Cell3Hash> m_cells;
            AABB m_box{};
            f32 m_cell{ 0.05f };
        };

        // Reduces a front-side cloth surface (rawPoints, rawTris) down to <= targetCount particles
        // while keeping pinned seams sharp, normals unflipped, and valence bounded for graph colouring.
        void simplifySurface(std::vector<RawPoint>& pts, std::vector<Tri3>& tris, u32 targetCount)
        {
            if (pts.size() <= targetCount || tris.empty()) return;

            // Stage 1: for very large meshes (> 4000 front points, e.g. 50k verts), fast spatial-grid pre-clustering
            // down to ~2.2 * targetCount while preserving pinned vertices separately from free vertices.
            if (pts.size() > (std::max)(4000u, targetCount * 3u))
            {
                f64 area = 0.0;
                for (const Tri3& t : tris)
                    area += 0.5 * static_cast<f64>(Vec3::cross(pts[t.b].pos - pts[t.a].pos, pts[t.c].pos - pts[t.a].pos).length());
                const f32 desired = static_cast<f32>(targetCount) * 2.2f;
                const f32 cell = std::clamp(std::sqrt(static_cast<f32>(area) / (std::max)(desired, 1.0f)) * 0.85f, 0.004f, 0.25f);

                struct Key { i32 x, y, z; u8 pinned; bool operator==(const Key&) const = default; };
                struct KeyHash
                {
                    usize operator()(const Key& k) const noexcept
                    {
                        return static_cast<usize>((static_cast<u64>(static_cast<u32>(k.x)) * 73856093ull) ^
                                                  (static_cast<u64>(static_cast<u32>(k.y)) * 19349663ull) ^
                                                  (static_cast<u64>(static_cast<u32>(k.z)) * 83492791ull) ^
                                                  (static_cast<u64>(k.pinned) * 2654435761ull));
                    }
                };
                std::unordered_map<Key, u32, KeyHash> map;
                map.reserve(pts.size() / 2);
                std::vector<u32> remap(pts.size());
                std::vector<RawPoint> nextPts;
                std::vector<u32> counts;
                nextPts.reserve(targetCount * 3);
                for (u32 i = 0; i < pts.size(); ++i)
                {
                    const Cell3 c = cellOf(pts[i].pos, cell);
                    const Key k{ c.x, c.y, c.z, pts[i].pinned ? u8{ 1 } : u8{ 0 } };
                    const auto [it, added] = map.try_emplace(k, static_cast<u32>(nextPts.size()));
                    if (added)
                    {
                        nextPts.push_back(pts[i]);
                        counts.push_back(1u);
                    }
                    else
                    {
                        RawPoint& dst = nextPts[it->second];
                        dst.freedom = (std::min)(dst.freedom, pts[i].freedom);
                        dst.stiffness = (dst.stiffness * static_cast<f32>(counts[it->second]) + pts[i].stiffness) / static_cast<f32>(counts[it->second] + 1u);
                        if (pts[i].bodyDistance >= 0.0f)
                            dst.bodyDistance = dst.bodyDistance >= 0.0f ? (std::min)(dst.bodyDistance, pts[i].bodyDistance) : pts[i].bodyDistance;
                        ++counts[it->second];
                    }
                    remap[i] = it->second;
                }
                std::vector<Tri3> nextTris;
                nextTris.reserve(tris.size());
                for (const Tri3& t : tris)
                {
                    const u32 a = remap[t.a], b = remap[t.b], c = remap[t.c];
                    if (a != b && b != c && c != a) nextTris.push_back({ a, b, c });
                }
                if (nextPts.size() >= (std::min)(targetCount, 256u) && !nextTris.empty())
                {
                    pts  = std::move(nextPts);
                    tris = std::move(nextTris);
                }
            }

            // Stage 2: greedy shortest-edge collapse with boundary, pin, normal-flip, and valence guards.
            if (pts.size() <= targetCount) return;
            const u32 n = static_cast<u32>(pts.size());
            std::vector<u32> parent(n);
            for (u32 i = 0; i < n; ++i) parent[i] = i;
            auto findRep = [&](u32 x) {
                while (parent[x] != x) { parent[x] = parent[parent[x]]; x = parent[x]; }
                return x;
            };

            std::vector<std::vector<u32>> vertTris(n);
            std::unordered_map<u64, u32> edgeTriCount;
            const auto edgeKey = [](u32 a, u32 b) { return a < b ? (u64{ a } << 32) | b : (u64{ b } << 32) | a; };
            for (u32 ti = 0; ti < tris.size(); ++ti)
            {
                const u32 v[3] = { tris[ti].a, tris[ti].b, tris[ti].c };
                for (u32 k = 0; k < 3; ++k)
                {
                    vertTris[v[k]].push_back(ti);
                    ++edgeTriCount[edgeKey(v[k], v[(k + 1) % 3])];
                }
            }
            std::vector<bool> boundary(n, false);
            for (const auto& [ek, cnt] : edgeTriCount)
                if (cnt == 1) { boundary[static_cast<u32>(ek >> 32)] = true; boundary[static_cast<u32>(ek)] = true; }

            struct EdgeEntry
            {
                f32 cost;
                u32 a, b;
                bool operator>(const EdgeEntry& o) const noexcept { return cost > o.cost; }
            };
            std::priority_queue<EdgeEntry, std::vector<EdgeEntry>, std::greater<>> heap;
            auto pushEdge = [&](u32 a, u32 b) {
                if (a == b) return;
                // Keep pinned vertices as survivor; never delete a pinned vertex into a free one
                if (pts[b].pinned && !pts[a].pinned) std::swap(a, b);
                f32 cost = (pts[a].pos - pts[b].pos).length();
                if (boundary[a] || boundary[b]) cost *= 2.2f;
                if (pts[a].pinned != pts[b].pinned) cost *= 3.0f;
                heap.push({ cost, a, b });
            };
            for (const auto& [ek, cnt] : edgeTriCount) pushEdge(static_cast<u32>(ek >> 32), static_cast<u32>(ek));

            std::vector<bool> triDead(tris.size(), false);
            std::vector<u32> neighA, neighB;
            u32 alive = n;
            while (alive > targetCount && !heap.empty())
            {
                const EdgeEntry e = heap.top();
                heap.pop();
                u32 a = findRep(e.a), b = findRep(e.b);
                if (a == b) continue;
                if (pts[b].pinned && !pts[a].pinned) std::swap(a, b);
                if (pts[a].pinned != pts[b].pinned && boundary[b]) continue;

                // Gather distinct neighbours of a and b to bound post-collapse valence <= 9 (keeps proxy colours lean).
                neighA.clear();
                for (const u32 ti : vertTris[a])
                {
                    if (triDead[ti]) continue;
                    for (const u32 v : { findRep(tris[ti].a), findRep(tris[ti].b), findRep(tris[ti].c) })
                        if (v != a && v != b) neighA.push_back(v);
                }
                for (const u32 ti : vertTris[b])
                {
                    if (triDead[ti]) continue;
                    for (const u32 v : { findRep(tris[ti].a), findRep(tris[ti].b), findRep(tris[ti].c) })
                        if (v != a && v != b) neighA.push_back(v);
                }
                std::sort(neighA.begin(), neighA.end());
                neighA.erase(std::unique(neighA.begin(), neighA.end()), neighA.end());
                if (neighA.size() > 9) continue;

                // Normal-flip check on triangles around b that do not contain a.
                bool flipped = false;
                for (const u32 ti : vertTris[b])
                {
                    if (triDead[ti]) continue;
                    const u32 va = findRep(tris[ti].a), vb = findRep(tris[ti].b), vc = findRep(tris[ti].c);
                    if (va == a || vb == a || vc == a) continue;
                    const Vec3 oldN = Vec3::cross(pts[vb].pos - pts[va].pos, pts[vc].pos - pts[va].pos);
                    const u32 na = va == b ? a : va, nb = vb == b ? a : vb, nc = vc == b ? a : vc;
                    const Vec3 newN = Vec3::cross(pts[nb].pos - pts[na].pos, pts[nc].pos - pts[na].pos);
                    if (oldN.lengthSq() > 1e-12f && newN.lengthSq() > 1e-12f &&
                        Vec3::dot(oldN.normalized(), newN.normalized()) < 0.25f)
                    {
                        flipped = true;
                        break;
                    }
                }
                if (flipped) continue;

                // Commit collapse b -> a
                parent[b] = a;
                pts[a].freedom   = (std::min)(pts[a].freedom, pts[b].freedom);
                pts[a].stiffness = 0.5f * (pts[a].stiffness + pts[b].stiffness);
                if (pts[b].bodyDistance >= 0.0f)
                    pts[a].bodyDistance = pts[a].bodyDistance >= 0.0f ? (std::min)(pts[a].bodyDistance, pts[b].bodyDistance) : pts[b].bodyDistance;
                pts[a].pinned = pts[a].pinned || pts[b].pinned;
                boundary[a]   = boundary[a] || boundary[b];
                --alive;

                for (const u32 ti : vertTris[b])
                {
                    if (triDead[ti]) continue;
                    tris[ti].a = findRep(tris[ti].a);
                    tris[ti].b = findRep(tris[ti].b);
                    tris[ti].c = findRep(tris[ti].c);
                    if (tris[ti].a == tris[ti].b || tris[ti].b == tris[ti].c || tris[ti].c == tris[ti].a)
                        triDead[ti] = true;
                    else
                        vertTris[a].push_back(ti);
                }
                vertTris[b].clear();
                for (const u32 nb : neighA) pushEdge(a, nb);
            }

            // Compact surviving points and triangles
            std::vector<u32> compact(n, ~0u);
            std::vector<RawPoint> outPts;
            outPts.reserve(alive);
            for (u32 i = 0; i < n; ++i)
            {
                const u32 r = findRep(i);
                if (compact[r] == ~0u)
                {
                    compact[r] = static_cast<u32>(outPts.size());
                    outPts.push_back(pts[r]);
                }
            }
            std::vector<Tri3> outTris;
            outTris.reserve(tris.size());
            for (u32 ti = 0; ti < tris.size(); ++ti)
            {
                if (triDead[ti]) continue;
                const u32 a = compact[findRep(tris[ti].a)];
                const u32 b = compact[findRep(tris[ti].b)];
                const u32 c = compact[findRep(tris[ti].c)];
                if (a != b && b != c && c != a) outTris.push_back({ a, b, c });
            }
            pts  = std::move(outPts);
            tris = std::move(outTris);
        }
    }

    ClothCage makeCloth(std::span<const Vertex> vertices, std::span<const u32> indices, std::span<const f32> freedom, const ClothBuildOptions& options)
    {
        ClothCage c;
        const auto fail = [&](const char* why) { ClothCage none; none.problem = why; return none; };
        if (vertices.empty() || indices.size() < 3) return fail("the mesh is empty");
        if (freedom.size() != vertices.size()) return fail("the paint does not fit the mesh");
        const bool hasStiff = options.stiffness.size() == vertices.size();
        const bool hasDist  = options.bodyDistance.size() == vertices.size();

        // ---- 1. Weld vertices at identical positions (0.05 mm) ----
        std::unordered_map<u64, u32> at;
        at.reserve(vertices.size());
        std::vector<RawPoint> raw;
        raw.reserve(vertices.size());
        std::vector<u32> rawOf(vertices.size());
        bool coincidentTwoSided = false;

        for (u32 v = 0; v < vertices.size(); ++v)
        {
            const Vec3& p = vertices[v].position;
            const auto cell = [](f32 x) { return static_cast<u64>(static_cast<i64>(std::llround(x * 20000.0f)) & 0x1FFFFF); };   // 0.05 mm
            const auto [it, added] = at.try_emplace(cell(p.x) | (cell(p.y) << 21) | (cell(p.z) << 42), static_cast<u32>(raw.size()));
            const f32 freeV  = std::clamp(freedom[v], 0.0f, 1.0f);
            const f32 stiffV = hasStiff ? std::clamp(options.stiffness[v], 0.0f, 1.0f) : 1.0f;
            const f32 distV  = hasDist ? options.bodyDistance[v] : -1.0f;
            if (added)
            {
                raw.push_back({ p, vertices[v].normal, v, freeV, stiffV, distV, freeV <= 0.0f });
            }
            else
            {
                RawPoint& q = raw[it->second];
                q.freedom   = (std::min)(q.freedom, freeV);
                q.stiffness = (std::min)(q.stiffness, stiffV);
                if (distV >= 0.0f) q.bodyDistance = q.bodyDistance >= 0.0f ? (std::min)(q.bodyDistance, distV) : distV;
                q.pinned = q.freedom <= 0.0f;
            }
            const bool back = Vec3::dot(vertices[v].normal, vertices[raw[it->second].vertex].normal) < -0.2f;
            rawOf[v] = it->second | (back ? 0x80000000u : 0u);
            coincidentTwoSided |= back;
        }
        c.twoSided = coincidentTwoSided;

        // ---- 2. Detect thick solidified two-sided shells (e.g. Hero Coat / Blender Solidify, 2..16 mm apart) ----
        std::vector<bool> rawIsBack(raw.size(), false);
        std::vector<u32> rawBackToFront(raw.size(), ~0u);
        if (!coincidentTwoSided && raw.size() >= 6)
        {
            // Partition welded vertices into smooth surface sheets (skipping sharp rim triangles).
            std::vector<u32> uf(raw.size());
            for (u32 i = 0; i < raw.size(); ++i) uf[i] = i;
            auto ufFind = [&](u32 x) { while (uf[x] != x) { uf[x] = uf[uf[x]]; x = uf[x]; } return x; };
            auto ufJoin = [&](u32 a, u32 b) { a = ufFind(a); b = ufFind(b); if (a != b) uf[b] = a; };
            for (usize t = 0; t + 2 < indices.size(); t += 3)
            {
                const u32 a = rawOf[indices[t]] & 0x7FFFFFFFu;
                const u32 b = rawOf[indices[t + 1]] & 0x7FFFFFFFu;
                const u32 d = rawOf[indices[t + 2]] & 0x7FFFFFFFu;
                if (a == b || b == d || d == a) continue;
                if (Vec3::dot(raw[a].normal, raw[b].normal) > 0.35f) ufJoin(a, b);
                if (Vec3::dot(raw[b].normal, raw[d].normal) > 0.35f) ufJoin(b, d);
                if (Vec3::dot(raw[d].normal, raw[a].normal) > 0.35f) ufJoin(d, a);
            }
            AABB meshBox{};
            for (const RawPoint& rp : raw) meshBox.expand(rp.pos);
            const Vec3 center = meshBox.center();

            std::unordered_map<u32, std::vector<u32>> comps;
            for (u32 i = 0; i < raw.size(); ++i) comps[ufFind(i)].push_back(i);
            if (comps.size() >= 2)
            {
                struct CompInfo { u32 root; f32 flux; std::vector<u32> verts; };
                std::vector<CompInfo> list;
                list.reserve(comps.size());
                for (auto& [r, vs] : comps)
                {
                    if (vs.size() < 4) continue;
                    f32 flux = 0.0f;
                    for (const u32 idx : vs) flux += Vec3::dot(raw[idx].pos - center, raw[idx].normal);
                    list.push_back({ r, flux / static_cast<f32>(vs.size()), std::move(vs) });
                }
                std::sort(list.begin(), list.end(), [](const CompInfo& x, const CompInfo& y) { return x.flux > y.flux; });

                // Spatial hash of confirmed outer components
                constexpr f32 kThickCell = 0.018f;
                std::unordered_map<Cell3, std::vector<u32>, Cell3Hash> outerGrid;
                auto addOuter = [&](const std::vector<u32>& vs) {
                    for (const u32 idx : vs) outerGrid[cellOf(raw[idx].pos, kThickCell)].push_back(idx);
                };
                if (!list.empty()) addOuter(list[0].verts);

                for (usize ci = 1; ci < list.size(); ++ci)
                {
                    u32 matched = 0;
                    std::vector<std::pair<u32, u32>> pairs;
                    pairs.reserve(list[ci].verts.size());
                    for (const u32 idx : list[ci].verts)
                    {
                        const Vec3& p = raw[idx].pos;
                        const Vec3& n = raw[idx].normal;
                        const Cell3 cc = cellOf(p, kThickCell);
                        u32 best = ~0u;
                        f32 bestD2 = 0.018f * 0.018f;
                        for (i32 dx = -1; dx <= 1; ++dx)
                            for (i32 dy = -1; dy <= 1; ++dy)
                                for (i32 dz = -1; dz <= 1; ++dz)
                                    if (const auto it = outerGrid.find({ cc.x + dx, cc.y + dy, cc.z + dz }); it != outerGrid.end())
                                        for (const u32 o : it->second)
                                        {
                                            if (Vec3::dot(n, raw[o].normal) > -0.45f) continue;
                                            const f32 d2 = (raw[o].pos - p).lengthSq();
                                            if (d2 < bestD2) { bestD2 = d2; best = o; }
                                        }
                        if (best != ~0u) { ++matched; pairs.emplace_back(idx, best); }
                    }
                    if (matched * 10 >= list[ci].verts.size() * 7)  // >= 70% paired opposite shell
                    {
                        c.twoSided   = true;
                        c.thickShell = true;
                        for (const auto& [backIdx, frontIdx] : pairs)
                        {
                            rawIsBack[backIdx]      = true;
                            rawBackToFront[backIdx] = frontIdx;
                            raw[frontIdx].freedom   = (std::min)(raw[frontIdx].freedom, raw[backIdx].freedom);
                            raw[frontIdx].pinned    = raw[frontIdx].freedom <= 0.0f;
                        }
                        // Pair any unmatched edge vertices of the back component to their nearest outer vertex
                        for (const u32 idx : list[ci].verts)
                        {
                            if (rawIsBack[idx]) continue;
                            rawIsBack[idx] = true;
                            u32 best = list[0].verts[0];
                            f32 bestD2 = 1e30f;
                            for (const u32 o : list[0].verts)
                                if (const f32 d2 = (raw[o].pos - raw[idx].pos).lengthSq(); d2 < bestD2) { bestD2 = d2; best = o; }
                            rawBackToFront[idx] = best;
                        }
                    }
                    else
                    {
                        addOuter(list[ci].verts);
                    }
                }
            }
        }

        // ---- 3. Compact front-side particles & front-side triangles ----
        std::vector<u32> frontMap(raw.size(), ~0u);
        std::vector<RawPoint> frontPts;
        frontPts.reserve(raw.size());
        for (u32 i = 0; i < raw.size(); ++i)
        {
            if (rawIsBack[i]) continue;
            frontMap[i] = static_cast<u32>(frontPts.size());
            frontPts.push_back(raw[i]);
        }
        std::vector<Tri3> frontTris;
        frontTris.reserve(indices.size() / 3);
        for (usize t = 0; t + 2 < indices.size(); t += 3)
        {
            const u32 r0 = rawOf[indices[t]], r1 = rawOf[indices[t + 1]], r2 = rawOf[indices[t + 2]];
            if ((r0 | r1 | r2) >> 31) continue;
            const u32 a = frontMap[r0], b = frontMap[r1], d = frontMap[r2];
            if (a == ~0u || b == ~0u || d == ~0u) continue;
            if (a == b || b == d || d == a) continue;
            frontTris.push_back({ a, b, d });
        }
        if (frontTris.empty()) return fail("no triangles");

        // ---- 4. Coarse proxy simplification when front particles exceed trigger (> 1024) ----
        const u32 budget  = std::clamp(options.maxParticles, 128u, kClothMaxParticles);
        const u32 trigger = (std::max)(budget, kClothProxyTriggerParticles);
        const bool needProxy = options.forceProxy ||
                               frontPts.size() > kClothMaxParticles ||
                               (options.allowProxy && frontPts.size() > trigger);
        if (needProxy)
        {
            if (!options.allowProxy && frontPts.size() > kClothMaxParticles)
                return fail("more than 2048 separate points");
            if (frontPts.size() > budget)
            {
                simplifySurface(frontPts, frontTris, budget);
                c.isProxy = true;
            }
            if (frontPts.size() > kClothMaxParticles)
                simplifySurface(frontPts, frontTris, kClothMaxParticles);
            if (frontPts.size() > kClothMaxParticles)
                return fail("proxy still has more than 2048 separate points");
        }
        if (frontTris.empty()) return fail("no triangles after proxy simplification");

        // ---- 5. Build ClothParticle list, fans, edges, bending links, colouring, tethers ----
        const u32 count = static_cast<u32>(frontPts.size());
        c.particles.resize(count);
        for (u32 i = 0; i < count; ++i)
        {
            c.particles[i] = { frontPts[i].vertex, frontPts[i].freedom, ~0u, 0.0f, 0u, 0u, frontPts[i].stiffness, frontPts[i].bodyDistance };
        }
        const auto position = [&](u32 particle) -> const Vec3& { return vertices[c.particles[particle].vertex].position; };

        std::vector<std::vector<u32>> fans(count), beside(count);
        std::unordered_map<u64, u32> edges;
        std::vector<std::pair<u64, bool>> pairs;
        const auto key = [](u32 a, u32 b) { return a < b ? (u64{ a } << 32) | b : (u64{ b } << 32) | a; };
        for (const Tri3& tri : frontTris)
        {
            const u32 rawT[3] = { tri.a, tri.b, tri.c };
            for (u32 k = 0; k < 3; ++k)
            {
                const u32 a = rawT[k], b = rawT[(k + 1) % 3], other = rawT[(k + 2) % 3];
                fans[a].push_back(b | (other << 16));
                const auto [it, first] = edges.try_emplace(key(a, b), other);
                if (first) { pairs.push_back({ key(a, b), false }); beside[a].push_back(b); beside[b].push_back(a); }
                else if (it->second != other) pairs.push_back({ key(it->second, other), true });
            }
        }
        if (pairs.empty()) return fail("no triangles");
        std::erase_if(pairs, [&](const auto& p) { return p.second && edges.contains(p.first); });
        std::sort(pairs.begin(), pairs.end());
        pairs.erase(std::unique(pairs.begin(), pairs.end()), pairs.end());
        for (u32 i = 0; i < count; ++i)
        {
            c.particles[i].fanStart = static_cast<u32>(c.fan.size());
            c.particles[i].fanCount = static_cast<u32>(fans[i].size());
            c.fan.insert(c.fan.end(), fans[i].begin(), fans[i].end());
        }

        // Colours: links solved in parallel without write conflicts.
        // Put stretch links before bending links so stretch links always get coloured even on high-valence hubs.
        std::stable_sort(pairs.begin(), pairs.end(), [](const auto& a, const auto& b) { return a.second < b.second; });
        std::vector<u32> used(count, 0u);
        std::vector<std::vector<ClothLink>> colors;
        for (const auto& [ends, bending] : pairs)
        {
            const u32 a = static_cast<u32>(ends >> 32), b = static_cast<u32>(ends);
            if (c.particles[a].freedom <= 0.0f && c.particles[b].freedom <= 0.0f) continue;
            const u32 taken = used[a] | used[b];
            const u32 color = static_cast<u32>(std::countr_one(taken));
            if (c.isProxy && bending && color >= 8u) continue;  // keep coarse proxy colour barriers lean (<= 8)
            if (color >= kClothMaxColors)
            {
                if (bending) continue;  // drop excess bending link on rare high-valence proxy pole rather than failing
                return fail("a point with more than 32 links");
            }
            if (color >= colors.size()) colors.resize(color + 1);
            used[a] |= 1u << color;
            used[b] |= 1u << color;
            const f32 rest = (std::max)((position(a) - position(b)).length(), 1e-5f);
            const f32 pStiff = 0.5f * (c.particles[a].stiffness + c.particles[b].stiffness);
            f32 stiffMul = 1.0f, bendExtra = 0.0f;
            if (pStiff < 0.999f)
            {
                if (bending)
                {
                    const f32 soften = (std::max)(pStiff, 0.08f);
                    stiffMul  = 1.0f / (soften * soften);
                    bendExtra = 0.02f * (1.0f - pStiff) * (1.0f - pStiff) * stiffMul;
                }
                else
                {
                    const f32 soften = (std::max)(pStiff, 0.25f);
                    stiffMul = 1.0f / (soften * soften);
                }
            }
            colors[color].push_back({ a | (b << 16), bending ? -rest : rest, stiffMul, bendExtra });
        }
        for (const auto& color : colors)
        {
            c.colorStart.push_back(static_cast<u32>(c.links.size()));
            c.links.insert(c.links.end(), color.begin(), color.end());
        }
        c.colorStart.push_back(static_cast<u32>(c.links.size()));
        if (c.links.empty()) return fail("nothing hangs: everything is pinned");

        // Tethers: shortest path over the cloth to a pinned particle (Kim et al., SCA 2012).
        std::vector<f32> way(count, 1e9f);
        using Entry = std::pair<f32, u32>;
        std::priority_queue<Entry, std::vector<Entry>, std::greater<>> open;
        for (u32 i = 0; i < count; ++i)
            if (c.particles[i].freedom <= 0.0f) { way[i] = 0.0f; c.particles[i].tether = i; open.push({ 0.0f, i }); }
        while (!open.empty())
        {
            const auto [d, i] = open.top();
            open.pop();
            if (d > way[i]) continue;
            for (const u32 nb : beside[i])
                if (const f32 e = d + (position(i) - position(nb)).length(); e < way[nb])
                {
                    way[nb] = e;
                    c.particles[nb].tether = c.particles[i].tether;
                    open.push({ e, nb });
                }
        }
        for (u32 i = 0; i < count; ++i)
        {
            ClothParticle& p = c.particles[i];
            if (p.tether == ~0u) continue;
            p.tetherLength = way[i];
            c.reach = (std::max)(c.reach, way[i]);
        }

        // ---- 6. Vertex mapping (direct T13.5 map OR barycentric proxy / thick-shell bindings) ----
        c.particleOf.resize(vertices.size(), 0u);
        if (!c.isProxy && !c.thickShell && !options.forceProxy)
        {
            for (usize v = 0; v < vertices.size(); ++v)
            {
                const u32 r = rawOf[v] & 0x7FFFFFFFu;
                const u32 backBit = rawOf[v] & 0x80000000u;
                c.particleOf[v] = frontMap[r] | backBit;
            }
        }
        else
        {
            // Compute rest-pose particle positions & normals from frontTris for smooth barycentric binding.
            std::vector<Vec3> pPos(count), pNorm(count, Vec3{});
            for (u32 i = 0; i < count; ++i) pPos[i] = position(i);
            for (const Tri3& t : frontTris)
            {
                const Vec3 fn = Vec3::cross(pPos[t.b] - pPos[t.a], pPos[t.c] - pPos[t.a]);
                pNorm[t.a] += fn; pNorm[t.b] += fn; pNorm[t.c] += fn;
            }
            for (u32 i = 0; i < count; ++i)
                pNorm[i] = pNorm[i].lengthSq() > 1e-12f ? pNorm[i].normalized() : vertices[c.particles[i].vertex].normal;

            const ProxyTriGrid grid(pPos, frontTris);
            c.proxyBinds.resize(vertices.size());
            const bool preserveRestOffset = c.thickShell || c.isProxy;
            for (usize v = 0; v < vertices.size(); ++v)
            {
                Vec3 bary{ 1, 0, 0 };
                u32 ti = grid.nearest(vertices[v].position, bary);
                if (ti == ~0u) ti = 0;
                const Tri3& t = frontTris[ti];
                const Vec3 q = pPos[t.a] * bary.x + pPos[t.b] * bary.y + pPos[t.c] * bary.z;
                Vec3 nP = pNorm[t.a] * bary.x + pNorm[t.b] * bary.y + pNorm[t.c] * bary.z;
                nP = nP.lengthSq() > 1e-12f ? nP.normalized() : pNorm[t.a];

                const u32 rIdx = rawOf[v] & 0x7FFFFFFFu;
                const bool back = ((rawOf[v] >> 31) != 0u) || rawIsBack[rIdx] || (Vec3::dot(vertices[v].normal, nP) < -0.25f);
                const f32 normalOff = Vec3::dot(vertices[v].position - q, nP);
                const f32 fv = std::clamp(freedom[v], 0.0f, 1.0f);
                // Pinned vertices (cut seams & anchored top) keep exact skinned vertex (weight = 0 -> 0.000 mm seam).
                const f32 w = fv <= 1e-5f ? 0.0f : (c.isProxy ? std::clamp(fv * 12.0f, 0.0f, 1.0f) : 1.0f);

                ClothProxyBind bind{};
                bind.p0p1         = t.a | (t.b << 16);
                bind.p2Flags      = t.c | (back ? (1u << 16) : 0u) | (preserveRestOffset ? (1u << 17) : 0u);
                bind.b0           = bary.x;
                bind.b1           = bary.y;
                bind.normalOffset = normalOff;
                bind.weight       = w;
                c.proxyBinds[v]   = bind;
                c.particleOf[v]   = t.a | (back ? 0x80000000u : 0u);
            }
        }
        return c;
    }

    std::vector<f32> clothDefaultFreedom(std::span<const Vertex> vertices, f32 pinned)
    {
        f32 lo = 1e9f, hi = -1e9f;
        for (const Vertex& v : vertices) { lo = (std::min)(lo, v.position.y); hi = (std::max)(hi, v.position.y); }
        const f32 height = (std::max)(hi - lo, 1e-5f), edge = hi - height * std::clamp(pinned, 0.0f, 1.0f) - height * 1e-4f;
        std::vector<f32> out(vertices.size());
        for (usize i = 0; i < vertices.size(); ++i) out[i] = vertices[i].position.y >= edge ? 0.0f : 1.0f;
        return out;
    }

    static constexpr char kPaintLetters[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+-";

    std::string packClothPaint(std::span<const f32> freedom)
    {
        std::string s(freedom.size(), 'A');
        for (usize i = 0; i < freedom.size(); ++i) s[i] = kPaintLetters[static_cast<u32>(std::lround(std::clamp(freedom[i], 0.0f, 1.0f) * 63.0f))];
        return s;
    }

    std::vector<f32> unpackClothPaint(const std::string& paint, usize vertices)
    {
        if (paint.size() != vertices) return {};
        std::vector<f32> out(vertices);
        for (usize i = 0; i < vertices; ++i)
        {
            const char* at = std::char_traits<char>::find(kPaintLetters, 64, paint[i]);
            if (!at) return {};
            out[i] = static_cast<f32>(at - kPaintLetters) / 63.0f;
        }
        return out;
    }

    std::vector<Vec3> clothPose(const content::MeshAsset& mesh, std::span<const Mat4> palette, const Mat4& world, JobSystem* jobs)
    {
        std::vector<Vec3> out(mesh.cpuVertices.size());
        const bool posed = !palette.empty() && mesh.cpuSkinWeights.size() == out.size();
        const auto range = [&](usize begin, usize end) { for (usize i = begin; i < end; ++i)
        {
            const Vec3& p = mesh.cpuVertices[i].position;
            Vec3 q = posed ? Vec3{} : p;
            if (posed)
                for (u32 k = 0; k < 4; ++k)
                    if (const content::SkinWeight& w = mesh.cpuSkinWeights[i]; w.weights[k] > 0.0f && w.joints[k] < palette.size())
                        q += palette[w.joints[k]].transformPoint(p) * w.weights[k];
            out[i] = world.transformPoint(q);
        } };
        if (jobs && out.size() > 16384) jobs->parallelFor(out.size(), 8192, range, jobs->frameThreads()); else range(0, out.size());
        return out;
    }

    bool raycastCloth(std::span<const Vec3> pose, std::span<const u32> indices, const Vec3& from, const Vec3& direction, Vec3& hit, JobSystem* jobs, u32* triangle)
    {
        // Distance above, triangle below: positive floats sort like their bits.
        const auto packed = [](f32 d, usize t) { return static_cast<u64>(std::bit_cast<u32>(d)) << 32 | static_cast<u32>(t); };
        std::atomic<u64> found{ packed(1e9f, 0) };
        const auto range = [&](usize begin, usize end)
        {
        u64 nearest = packed(1e9f, 0);
        for (usize t = begin * 3; t < end * 3; t += 3)
        {
            const Vec3 &a = pose[indices[t]], u = pose[indices[t + 1]] - a, v = pose[indices[t + 2]] - a;
            const Vec3 p = Vec3::cross(direction, v);
            const f32 det = Vec3::dot(u, p);
            if (std::abs(det) < 1e-12f) continue;
            const Vec3 s = from - a, q = Vec3::cross(s, u);
            const f32 b = Vec3::dot(s, p) / det, c = Vec3::dot(direction, q) / det, d = Vec3::dot(v, q) / det;
            if (b >= 0.0f && c >= 0.0f && b + c <= 1.0f && d > 0.0f) nearest = (std::min)(nearest, packed(d, t / 3));
        }
        for (u64 old = found.load(); nearest < old && !found.compare_exchange_weak(old, nearest);) {}
        };
        const usize triangles = indices.size() / 3;
        if (jobs && triangles > 32768) jobs->parallelFor(triangles, 16384, range, jobs->frameThreads()); else range(0, triangles);
        const f32 nearest = std::bit_cast<f32>(static_cast<u32>(found.load() >> 32));
        if (nearest > 1e8f) return false;
        if (triangle) *triangle = static_cast<u32>(found.load());
        hit = from + direction * nearest;
        return true;
    }

    void brushCloth(std::span<const Vec3> pose, std::span<f32> freedom, const Vec3& at, f32 radius, f32 value, f32 amount)
    {
        for (usize i = 0; i < pose.size() && i < freedom.size(); ++i)
        {
            const f32 d = (pose[i] - at).length() / (std::max)(radius, 1e-4f);
            if (d >= 1.0f) continue;
            const f32 soft = 1.0f - d * d;
            // Paint is kept in 64 steps: a stroke always goes at least one of them, or it would stick.
            const f32 step = (std::max)(std::clamp(amount, 0.0f, 1.0f) * soft * std::abs(value - freedom[i]), 1.0f / 63.0f);
            freedom[i] = freedom[i] < value ? (std::min)(freedom[i] + step, value) : (std::max)(freedom[i] - step, value);
        }
    }

    MeshData makeClothSheet(f32 width, f32 height, u32 columns, u32 rows)
    {
        MeshData m;
        const u32 across = columns + 1;
        for (u32 side = 0; side < 2; ++side)
            for (u32 y = 0; y <= rows; ++y)
                for (u32 x = 0; x <= columns; ++x)
                {
                    const f32 u = static_cast<f32>(x) / static_cast<f32>(columns), v = static_cast<f32>(y) / static_cast<f32>(rows), s = side ? -1.0f : 1.0f;
                    m.vertices.push_back({ { (u - 0.5f) * width, -v * height, 0.0f }, { 0, 0, s }, { 1, 0, 0, s }, { u, v } });
                }
        for (u32 side = 0; side < 2; ++side)
            for (u32 y = 0; y < rows; ++y)
                for (u32 x = 0; x < columns; ++x)
                {
                    const u32 a = side * across * (rows + 1) + y * across + x, b = a + 1, c = a + across, d = c + 1;
                    // Alternating diagonals, so that the sheet folds the same way in both directions.
                    const std::array<u32, 6> t = ((x + y) & 1) ? std::array<u32, 6>{ a, c, b, b, c, d } : std::array<u32, 6>{ a, c, d, a, d, b };
                    for (u32 k = 0; k < 6; k += 3)
                    {
                        m.indices.push_back(t[k]);
                        m.indices.push_back(t[k + (side ? 2 : 1)]);
                        m.indices.push_back(t[k + (side ? 1 : 2)]);
                    }
                }
        // The rim closes the gap between the sides once the thickness moves them apart.
        std::vector<u32> rim;
        for (u32 x = 0; x < columns; ++x) rim.push_back(x);
        for (u32 y = 0; y < rows; ++y) rim.push_back(y * across + columns);
        for (u32 x = columns; x > 0; --x) rim.push_back(rows * across + x);
        for (u32 y = rows; y > 0; --y) rim.push_back(y * across);
        const u32 back = across * (rows + 1);
        for (usize i = 0; i < rim.size(); ++i)
        {
            const u32 a = rim[i], b = rim[(i + 1) % rim.size()];
            for (const u32 k : { a, b, a + back, b, b + back, a + back }) m.indices.push_back(k);
        }
        return m;
    }

    std::string checkCloth()
    {
        const MeshData m = makeClothSheet(1.2f, 1.8f, 20, 30);
        const std::vector<f32> freedom = clothDefaultFreedom(m.vertices, 0.0f);
        const ClothCage c = makeCloth(m.vertices, m.indices, freedom);
        if (!c.problem.empty()) return c.problem;
        if (c.particles.size() != 21 * 31 || !c.twoSided) return "front and back are not one sheet";
        u32 pinned = 0;
        for (const ClothParticle& p : c.particles)
        {
            if (p.freedom <= 0.0f) ++pinned;
            const Vec3& at = m.vertices[p.vertex].position;
            if (p.tether >= c.particles.size() || c.particles[p.tether].freedom > 0.0f) return "a tether that hangs from nothing";
            if (p.tetherLength + 1e-4f < -at.y || p.tetherLength > -at.y * 1.2f + 1e-3f) return "a tether of the wrong length";
            Vec3 n{};
            for (u32 f = 0; f < p.fanCount; ++f)
            {
                const u32 t = c.fan[p.fanStart + f];
                n += Vec3::cross(m.vertices[c.particles[t & 0xFFFFu].vertex].position - at, m.vertices[c.particles[t >> 16].vertex].position - at);
            }
            if (!(Vec3::dot(n.normalized(), m.vertices[p.vertex].normal) > 0.99f)) return "normals that point the other way";
        }
        if (pinned != 21) return "the upper edge is not pinned";
        for (usize k = 0; k + 1 < c.colorStart.size(); ++k)
        {
            std::vector<bool> seen(c.particles.size(), false);
            for (u32 i = c.colorStart[k]; i < c.colorStart[k + 1]; ++i)
                for (const u32 p : { c.links[i].ends & 0xFFFFu, c.links[i].ends >> 16 })
                {
                    if (seen[p]) return "two links of one colour share a particle";
                    seen[p] = true;
                }
        }
        if (c.colorStart.size() > 21) return "too many colours";
        {
            std::vector<Vec3> pose;
            for (const Vertex& v : m.vertices) pose.push_back(v.position);
            Vec3 hit{};
            if (!raycastCloth(pose, m.indices, { 0.1f, -0.9f, 2.0f }, { 0, 0, -1 }, hit) || (hit - Vec3{ 0.1f, -0.9f, 0.0f }).length() > 1e-3f) return "the brush misses the cloth";
            std::vector<f32> stroke = freedom;
            for (u32 i = 0; i < 90; ++i) brushCloth(pose, stroke, hit, 0.2f, 0.0f, 0.05f);
            for (usize i = 0; i < pose.size(); ++i)
                if (((pose[i] - hit).length() < 0.15f && stroke[i] > 0.05f) || ((pose[i] - hit).length() > 0.201f && stroke[i] != freedom[i])) return "the brush paints the wrong place";
        }
        const std::string paint = packClothPaint(freedom);
        if (unpackClothPaint(paint, m.vertices.size()) != freedom || !unpackClothPaint(paint, 7).empty()) return "paint is not read back";
        return {};
    }
}
