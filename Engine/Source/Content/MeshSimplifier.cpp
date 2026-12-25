#include <Acheron/Content/MeshSimplifier.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>
#include <unordered_set>

namespace acheron::content
{
    namespace
    {
        struct Quadric
        {
            f64 a2{ 0 }, ab{ 0 }, ac{ 0 }, ad{ 0 }, b2{ 0 }, bc{ 0 }, bd{ 0 }, c2{ 0 }, cd{ 0 }, d2{ 0 }, w{ 0 };

            void addPlane(f64 a, f64 b, f64 c, f64 d, f64 weight)
            {
                a2 += a * a * weight; ab += a * b * weight; ac += a * c * weight; ad += a * d * weight;
                b2 += b * b * weight; bc += b * c * weight; bd += b * d * weight;
                c2 += c * c * weight; cd += c * d * weight;
                d2 += d * d * weight;
                w += weight;
            }
            void add(const Quadric& o)
            {
                a2 += o.a2; ab += o.ab; ac += o.ac; ad += o.ad; b2 += o.b2; bc += o.bc; bd += o.bd;
                c2 += o.c2; cd += o.cd; d2 += o.d2; w += o.w;
            }
            // Average squared distance of p to the accumulated planes.
            [[nodiscard]] f64 error(f64 x, f64 y, f64 z) const
            {
                const f64 r = a2 * x * x + b2 * y * y + c2 * z * z + 2.0 * (ab * x * y + ac * x * z + bc * y * z) +
                              2.0 * (ad * x + bd * y + cd * z) + d2;
                return (std::max)(r, 0.0) / (std::max)(w, 1e-30);
            }
        };

        struct P3
        {
            f64 x{ 0 }, y{ 0 }, z{ 0 };
        };
        P3 sub(const P3& a, const P3& b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
        P3 cross(const P3& a, const P3& b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
        f64 dot(const P3& a, const P3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
        f64 length(const P3& a) { return std::sqrt(dot(a, a)); }

        u64 edgeKey(u32 a, u32 b) { return (static_cast<u64>(a) << 32) | b; }

        // Compressed adjacency: for each key k in [0, n), the values in [start[k], start[k+1]).
        struct Csr
        {
            std::vector<u32> start, values;
            template <typename Emit>
            void build(usize n, usize pairs, Emit&& emit)
            {
                start.assign(n + 1, 0);
                emit([&](u32 key, u32) { ++start[key + 1]; });
                for (usize i = 0; i < n; ++i) start[i + 1] += start[i];
                values.resize(start[n]);
                std::vector<u32> fill(start.begin(), start.end() - 1);
                emit([&](u32 key, u32 value) { values[fill[key]++] = value; });
                (void)pairs;
            }
            [[nodiscard]] const u32* begin(u32 k) const { return values.data() + start[k]; }
            [[nodiscard]] const u32* end(u32 k) const { return values.data() + start[k + 1]; }
        };

        struct Candidate
        {
            f64 cost;
            u32 from, to;  // representative (position) vertices
        };
    }

    SimplifyResult simplifyMesh(const std::vector<Vec3>& positions, const std::vector<u32>& indices, usize targetIndexCount,
                                f32 maxError, const std::vector<u8>* lockedVertices, bool manifold)
    {
        SimplifyResult result{};
        const usize n = positions.size();
        if (n == 0 || indices.size() < 3)
        {
            result.indices = indices;
            return result;
        }

        // ---- normalize into the unit cube (numerical stability of the quadrics) -----------
        f64 mn[3] = { 1e300, 1e300, 1e300 }, mx[3] = { -1e300, -1e300, -1e300 };
        for (const Vec3& p : positions)
        {
            const f64 v[3] = { p.x, p.y, p.z };
            for (u32 k = 0; k < 3; ++k) { mn[k] = (std::min)(mn[k], v[k]); mx[k] = (std::max)(mx[k], v[k]); }
        }
        const f64 scale = (std::max)({ mx[0] - mn[0], mx[1] - mn[1], mx[2] - mn[2], 1e-12 });
        std::vector<P3> P(n);
        for (usize i = 0; i < n; ++i)
        {
            P[i] = { (positions[i].x - mn[0]) / scale, (positions[i].y - mn[1]) / scale, (positions[i].z - mn[2]) / scale };
        }

        // ---- position representatives (wedges of the same position share one) -------------
        // Positions are welded on a 2^-20 grid of the normalized bounds, so seams whose
        // duplicated vertices differ by rounding noise (sin(2*pi) != 0) still move together.
        std::vector<u32> rep(n);
        {
            std::unordered_map<u64, u32> seen;
            seen.reserve(n * 2);
            constexpr f64 kGrid = 1048576.0;
            for (usize i = 0; i < n; ++i)
            {
                const u64 qx = static_cast<u64>(std::llround(P[i].x * kGrid)), qy = static_cast<u64>(std::llround(P[i].y * kGrid)),
                          qz = static_cast<u64>(std::llround(P[i].z * kGrid));
                const u64 key = (qx << 42) | (qy << 21) | qz;  // 21 bits per axis (values <= 2^20)
                auto [it, inserted] = seen.try_emplace(key, static_cast<u32>(i));
                rep[i] = inserted ? static_cast<u32>(i) : it->second;
            }
            // Welded wedges share the representative's exact position.
            for (usize i = 0; i < n; ++i) P[i] = P[rep[i]];
        }

        std::vector<u32> idx;
        idx.reserve(indices.size());
        for (usize i = 0; i + 2 < indices.size(); i += 3)
        {
            const u32 a = indices[i], b = indices[i + 1], c = indices[i + 2];
            if (a >= n || b >= n || c >= n) continue;
            if (rep[a] == rep[b] || rep[b] == rep[c] || rep[a] == rep[c]) continue;
            idx.push_back(a); idx.push_back(b); idx.push_back(c);
        }

        // ---- quadrics: triangle planes + border / seam constraint planes ------------------
        std::vector<Quadric> Q(n);
        {
            std::unordered_set<u64> posEdges, idxEdges;
            posEdges.reserve(idx.size() * 2);
            idxEdges.reserve(idx.size() * 2);
            for (usize i = 0; i < idx.size(); i += 3)
            {
                for (u32 k = 0; k < 3; ++k)
                {
                    const u32 a = idx[i + k], b = idx[i + (k + 1) % 3];
                    posEdges.insert(edgeKey(rep[a], rep[b]));
                    idxEdges.insert(edgeKey(a, b));
                }
            }
            // T10.6: a two-sided sheet (leaves, twigs: every triangle has a twin facing the other way) has no open edge, so
            // collapsing it would cost nothing. An undirected edge used by one triangle and its twin only is a border.
            std::unordered_map<u64, u64> sheetEdges;  // edge -> its one third vertex, or ~0 when there are several
            {
                std::unordered_map<u64, u32> twins;  // directed edge -> third vertex
                twins.reserve(idx.size() * 2);
                bool anyTwin = false;
                for (usize i = 0; i < idx.size(); i += 3)
                    for (u32 k = 0; k < 3; ++k)
                    {
                        const u32 a = rep[idx[i + k]], b = rep[idx[i + (k + 1) % 3]], c = rep[idx[i + (k + 2) % 3]];
                        twins.try_emplace(edgeKey(a, b), c);
                        if (const auto t = twins.find(edgeKey(b, a)); t != twins.end() && t->second == c) anyTwin = true;
                    }
                if (anyTwin)
                    for (usize i = 0; i < idx.size(); i += 3)
                        for (u32 k = 0; k < 3; ++k)
                        {
                            const u32 a = rep[idx[i + k]], b = rep[idx[i + (k + 1) % 3]], c = rep[idx[i + (k + 2) % 3]];
                            const auto [it, added] = sheetEdges.try_emplace(edgeKey((std::min)(a, b), (std::max)(a, b)), c);
                            if (!added && it->second != c) it->second = ~0ull;
                        }
            }
            for (usize i = 0; i < idx.size(); i += 3)
            {
                const u32 r[3] = { rep[idx[i]], rep[idx[i + 1]], rep[idx[i + 2]] };
                const P3 nrm = cross(sub(P[r[1]], P[r[0]]), sub(P[r[2]], P[r[0]]));
                const f64 len = length(nrm);
                if (len < 1e-20) continue;
                const P3 nn = { nrm.x / len, nrm.y / len, nrm.z / len };
                const f64 d = -dot(nn, P[r[0]]);
                const f64 area = len * 0.5;
                for (u32 k = 0; k < 3; ++k) Q[r[k]].addPlane(nn.x, nn.y, nn.z, d, area);

                for (u32 k = 0; k < 3; ++k)
                {
                    const u32 a = idx[i + k], b = idx[i + (k + 1) % 3];
                    bool openPos = !posEdges.contains(edgeKey(rep[b], rep[a]));
                    if (!openPos && !sheetEdges.empty())
                        openPos = sheetEdges.at(edgeKey((std::min)(rep[a], rep[b]), (std::max)(rep[a], rep[b]))) != ~0ull;
                    const bool seam    = !openPos && !idxEdges.contains(edgeKey(b, a));
                    if (!openPos && !seam) continue;
                    const P3 e = sub(P[rep[b]], P[rep[a]]);
                    P3 m = cross(e, nn);
                    const f64 ml = length(m);
                    if (ml < 1e-20) continue;
                    m = { m.x / ml, m.y / ml, m.z / ml };
                    const f64 md = -dot(m, P[rep[a]]);
                    const f64 weight = dot(e, e) * (openPos ? 10.0 : 1.0);
                    Q[rep[a]].addPlane(m.x, m.y, m.z, md, weight);
                    Q[rep[b]].addPlane(m.x, m.y, m.z, md, weight);
                }
            }
        }

        const f64 maxCost = (maxError > 0.0f) ? (static_cast<f64>(maxError) / scale) * (static_cast<f64>(maxError) / scale) : 1e300;
        const usize target = (std::max<usize>)(targetIndexCount - targetIndexCount % 3, 3);
        f64 appliedCost = 0.0;

        std::vector<u32> remap(n);
        std::vector<u8> touched(n);
        std::vector<u8> locked(n);
        std::vector<Candidate> candidates;
        std::vector<u32> ringFrom, ringTo;

        for (u32 pass = 0; pass < 64 && idx.size() > target; ++pass)
        {
            // Adjacency for this pass.
            Csr wedges;  // rep -> referenced vertices with that position
            {
                std::vector<u8> used(n, 0);
                for (u32 v : idx) used[v] = 1;
                wedges.build(n, 0, [&](auto&& f) {
                    for (usize v = 0; v < n; ++v)
                        if (used[v]) f(rep[v], static_cast<u32>(v));
                });
            }
            Csr neighbors;  // vertex -> neighbouring vertices (index space)
            neighbors.build(n, 0, [&](auto&& f) {
                for (usize i = 0; i < idx.size(); i += 3)
                {
                    for (u32 k = 0; k < 3; ++k)
                    {
                        f(idx[i + k], idx[i + (k + 1) % 3]);
                        f(idx[i + k], idx[i + (k + 2) % 3]);
                    }
                }
            });
            Csr triangles;  // rep -> triangles touching it
            triangles.build(n, 0, [&](auto&& f) {
                for (usize i = 0; i < idx.size(); i += 3)
                    for (u32 k = 0; k < 3; ++k) f(rep[idx[i + k]], static_cast<u32>(i / 3));
            });
            std::unordered_set<u64> posEdges;
            posEdges.reserve(idx.size() * 2);
            for (usize i = 0; i < idx.size(); i += 3)
                for (u32 k = 0; k < 3; ++k) posEdges.insert(edgeKey(rep[idx[i + k]], rep[idx[i + (k + 1) % 3]]));

            // Border classification (position space): open edge count per rep.
            std::vector<u8> openCount(n, 0);
            for (usize i = 0; i < idx.size(); i += 3)
            {
                for (u32 k = 0; k < 3; ++k)
                {
                    const u32 a = rep[idx[i + k]], b = rep[idx[i + (k + 1) % 3]];
                    if (!posEdges.contains(edgeKey(b, a)))
                    {
                        openCount[a] = static_cast<u8>((std::min)(openCount[a] + 1, 250));
                        openCount[b] = static_cast<u8>((std::min)(openCount[b] + 1, 250));
                    }
                }
            }
            for (usize r = 0; r < n; ++r) locked[r] = (openCount[r] != 0 && openCount[r] != 2) ? 1 : 0;
            if (lockedVertices && lockedVertices->size() >= n)
                for (usize v = 0; v < n; ++v)
                    if ((*lockedVertices)[v]) locked[rep[v]] = 1;

            auto isOpenEdge = [&](u32 a, u32 b) { return !posEdges.contains(edgeKey(a, b)) || !posEdges.contains(edgeKey(b, a)); };

            // Wedge mapping: every wedge of `from` must share an edge with exactly one wedge of `to`.
            auto mapWedges = [&](u32 from, u32 to, std::vector<std::pair<u32, u32>>* out) -> bool {
                for (const u32* w = wedges.begin(from); w != wedges.end(from); ++w)
                {
                    u32 found = ~0u, count = 0;
                    for (const u32* t = wedges.begin(to); t != wedges.end(to); ++t)
                    {
                        for (const u32* nb = neighbors.begin(*w); nb != neighbors.end(*w); ++nb)
                        {
                            if (*nb == *t)
                            {
                                if (found != *t) { found = *t; ++count; }
                                break;
                            }
                        }
                    }
                    if (count != 1) return false;
                    if (out) out->push_back({ *w, found });
                }
                return true;
            };

            auto allowed = [&](u32 from, u32 to) -> bool {
                if (locked[from]) return false;
                if (openCount[from] != 0 && !isOpenEdge(from, to)) return false;
                return mapWedges(from, to, nullptr);
            };

            candidates.clear();
            for (usize i = 0; i < idx.size(); i += 3)
            {
                for (u32 k = 0; k < 3; ++k)
                {
                    const u32 a = rep[idx[i + k]], b = rep[idx[i + (k + 1) % 3]];
                    if (a > b && posEdges.contains(edgeKey(b, a))) continue;  // visit interior edges once
                    const f64 cab = allowed(a, b) ? Q[a].error(P[b].x, P[b].y, P[b].z) : 1e300;
                    const f64 cba = allowed(b, a) ? Q[b].error(P[a].x, P[a].y, P[a].z) : 1e300;
                    if (cab >= 1e300 && cba >= 1e300) continue;
                    if (cab <= cba) candidates.push_back({ cab, a, b });
                    else candidates.push_back({ cba, b, a });
                }
            }
            if (candidates.empty()) break;
            std::sort(candidates.begin(), candidates.end(), [](const Candidate& x, const Candidate& y) { return x.cost < y.cost; });

            std::fill(touched.begin(), touched.end(), u8{ 0 });
            for (usize v = 0; v < n; ++v) remap[v] = static_cast<u32>(v);
            const usize trianglesToRemove = (idx.size() - target) / 3;
            usize removed = 0, collapses = 0;
            std::vector<std::pair<u32, u32>> pairs;

            for (const Candidate& c : candidates)
            {
                if (c.cost > maxCost) break;
                if (touched[c.from] || touched[c.to]) continue;

                // Reject collapses that flip or degenerate a surviving triangle.
                bool ok = true;
                usize dying = 0;
                for (const u32* t = triangles.begin(c.from); t != triangles.end(c.from) && ok; ++t)
                {
                    const u32 r[3] = { rep[idx[*t * 3]], rep[idx[*t * 3 + 1]], rep[idx[*t * 3 + 2]] };
                    if (r[0] == c.to || r[1] == c.to || r[2] == c.to) { ++dying; continue; }
                    P3 q[3] = { P[r[0]], P[r[1]], P[r[2]] };
                    const P3 n0 = cross(sub(q[1], q[0]), sub(q[2], q[0]));
                    for (u32 k = 0; k < 3; ++k)
                        if (r[k] == c.from) q[k] = P[c.to];
                    const P3 n1 = cross(sub(q[1], q[0]), sub(q[2], q[0]));
                    const f64 l0 = length(n0), l1 = length(n1);
                    if (l1 < 1e-14 || dot(n0, n1) < 0.25 * l0 * l1) ok = false;
                }
                if (!ok) continue;
                if (manifold)
                {
                    // Link condition: every vertex next to both ends must belong to a dying triangle.
                    ringFrom.clear();
                    ringTo.clear();
                    auto ring = [&](u32 center, std::vector<u32>& outRing) {
                        for (const u32* t = triangles.begin(center); t != triangles.end(center); ++t)
                            for (u32 k = 0; k < 3; ++k)
                            {
                                const u32 r = rep[idx[*t * 3 + k]];
                                if (r != c.from && r != c.to) outRing.push_back(r);
                            }
                        std::sort(outRing.begin(), outRing.end());
                        outRing.erase(std::unique(outRing.begin(), outRing.end()), outRing.end());
                    };
                    ring(c.from, ringFrom);
                    ring(c.to, ringTo);
                    usize common = 0;
                    for (u32 r : ringFrom) common += std::binary_search(ringTo.begin(), ringTo.end(), r) ? 1 : 0;
                    if (common > dying) continue;
                }
                pairs.clear();
                if (!mapWedges(c.from, c.to, &pairs)) continue;

                for (const auto& [w, t] : pairs) remap[w] = t;
                Q[c.to].add(Q[c.from]);
                appliedCost = (std::max)(appliedCost, c.cost);
                // Lock the one-ring so this pass's flip tests stay valid.
                touched[c.from] = touched[c.to] = 1;
                for (const u32* t = triangles.begin(c.from); t != triangles.end(c.from); ++t)
                    for (u32 k = 0; k < 3; ++k) touched[rep[idx[*t * 3 + k]]] = 1;
                removed += dying;
                ++collapses;
                if (removed >= trianglesToRemove) break;
            }
            if (collapses == 0) break;

            // Apply the remap and drop triangles that collapsed in position space.
            usize out = 0;
            for (usize i = 0; i < idx.size(); i += 3)
            {
                const u32 a = remap[idx[i]], b = remap[idx[i + 1]], c = remap[idx[i + 2]];
                if (rep[a] == rep[b] || rep[b] == rep[c] || rep[a] == rep[c]) continue;
                idx[out++] = a;
                idx[out++] = b;
                idx[out++] = c;
            }
            idx.resize(out);
        }

        result.indices = std::move(idx);
        result.error   = static_cast<f32>(std::sqrt(appliedCost) * scale);
        return result;
    }
}
