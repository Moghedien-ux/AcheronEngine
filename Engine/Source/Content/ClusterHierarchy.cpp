#include <Acheron/Content/ClusterHierarchy.h>
#include <Acheron/Content/MeshSimplifier.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <format>
#include <limits>
#include <numeric>
#include <queue>
#include <thread>
#include <unordered_map>

namespace acheron::content
{
    namespace
    {
        using Clock = std::chrono::steady_clock;
        f64 msSince(Clock::time_point t) { return std::chrono::duration<f64, std::milli>(Clock::now() - t).count(); }
        constexpr f32 kInf = std::numeric_limits<f32>::infinity();

        template <typename Fn>
        void parallelFor(u32 threads, usize count, Fn&& fn)
        {
            if (count == 0) return;
            const u32 n = static_cast<u32>((std::min<usize>)(threads, count));
            if (n <= 1)
            {
                for (usize i = 0; i < count; ++i) fn(i);
                return;
            }
            std::atomic<usize> next{ 0 };
            auto worker = [&]() {
                for (usize i = next.fetch_add(1); i < count; i = next.fetch_add(1)) fn(i);
            };
            std::vector<std::thread> pool;
            pool.reserve(n - 1);
            for (u32 t = 1; t < n; ++t) pool.emplace_back(worker);
            worker();
            for (std::thread& t : pool) t.join();
        }

        // One representative vertex per position, so the wedges of a seam count as one point. Positions closer than
        // 2^-19 of the mesh size weld too (the simplifier welds on a similar grid): seams computed as cos(0) and
        // cos(2 pi) land 1e-7 apart, and an unwelded seam would leave a group border unlocked.
        std::vector<u32> weldPositions(const std::vector<Vec3>& P)
        {
            std::vector<u32> rep(P.size());
            if (P.empty()) return rep;
            AABB box{};
            for (const Vec3& p : P) box.expand(p);
            const Vec3 ext = box.max - box.min;
            const f32 eps = (std::max)({ ext.x, ext.y, ext.z, 1e-30f }) * (1.0f / 524288.0f);
            const f32 inv = 1.0f / eps, eps2 = eps * eps;
            auto key = [](i32 x, i32 y, i32 z) {
                return (static_cast<u64>(x & 0x1FFFFF) << 42) | (static_cast<u64>(y & 0x1FFFFF) << 21) | static_cast<u64>(z & 0x1FFFFF);
            };
            std::unordered_map<u64, u32> head;  // cell -> newest representative slot in it
            head.reserve(P.size() * 2);
            std::vector<u32> chain, slotRep;     // per slot: the next slot in the same cell, its vertex
            chain.reserve(P.size());
            slotRep.reserve(P.size());
            for (usize i = 0; i < P.size(); ++i)
            {
                const Vec3 q = (P[i] - box.min) * inv;
                const i32 c[3] = { static_cast<i32>(q.x), static_cast<i32>(q.y), static_cast<i32>(q.z) };
                u32 found = kClusterNone;
                for (i32 dz = -1; dz <= 1 && found == kClusterNone; ++dz)
                    for (i32 dy = -1; dy <= 1 && found == kClusterNone; ++dy)
                        for (i32 dx = -1; dx <= 1 && found == kClusterNone; ++dx)
                        {
                            const auto it = head.find(key(c[0] + dx, c[1] + dy, c[2] + dz));
                            if (it == head.end()) continue;
                            for (u32 s = it->second; s != kClusterNone; s = chain[s])
                                if ((P[slotRep[s]] - P[i]).lengthSq() <= eps2) { found = slotRep[s]; break; }
                        }
                if (found != kClusterNone)
                {
                    rep[i] = found;
                    continue;
                }
                rep[i] = static_cast<u32>(i);
                const u32 slot = static_cast<u32>(slotRep.size());
                slotRep.push_back(static_cast<u32>(i));
                auto [it, inserted] = head.try_emplace(key(c[0], c[1], c[2]), slot);
                chain.push_back(inserted ? kClusterNone : it->second);
                if (!inserted) it->second = slot;
            }
            return rep;
        }

        u32 decode(u32 packed, u32 k) { return (packed >> (8 * k)) & 0xFFu; }

        // Sphere around a set of spheres (AABB centre, then the farthest surface).
        Vec4 encloseSpheres(const Vec4* s, usize count)
        {
            AABB box{};
            for (usize i = 0; i < count; ++i)
            {
                box.expand(Vec3(s[i].x - s[i].w, s[i].y - s[i].w, s[i].z - s[i].w));
                box.expand(Vec3(s[i].x + s[i].w, s[i].y + s[i].w, s[i].z + s[i].w));
            }
            const Vec3 c = box.center();
            f32 r = 0.0f;
            for (usize i = 0; i < count; ++i) r = (std::max)(r, (Vec3(s[i].x, s[i].y, s[i].z) - c).length() + s[i].w);
            return Vec4(c, r * 1.000001f + 1e-7f);
        }

        // -------------------------------------------------------------------------------------
        // Clusters: greedy growth from a seed (Morton order), preferring triangles that add the
        // fewest new vertices, then the ones nearest the cluster's centre. Compact clusters keep
        // the borders short, which the partitioner and the simplifier both need.
        // -------------------------------------------------------------------------------------
        struct ClusterBatch
        {
            std::vector<HierarchyCluster> clusters;
            std::vector<u32> vertices, triangles;
        };

        u32 morton3(u32 x, u32 y, u32 z)
        {
            auto spread = [](u32 v) {
                v &= 0x3FFu;
                v = (v | (v << 16)) & 0x030000FFu;
                v = (v | (v << 8)) & 0x0300F00Fu;
                v = (v | (v << 4)) & 0x030C30C3u;
                v = (v | (v << 2)) & 0x09249249u;
                return v;
            };
            return spread(x) | (spread(y) << 1) | (spread(z) << 2);
        }

        void emitCluster(const std::vector<Vec3>& P, const std::vector<u32>& globalVerts, const std::vector<u32>& tris, ClusterBatch& out)
        {
            HierarchyCluster c{};
            c.vertexOffset   = static_cast<u32>(out.vertices.size());
            c.triangleOffset = static_cast<u32>(out.triangles.size());
            c.vertexCount    = static_cast<u32>(globalVerts.size());
            c.triangleCount  = static_cast<u32>(tris.size());
            AABB box{};
            for (u32 v : globalVerts) box.expand(P[v]);
            const Vec3 center = box.center();
            f32 r2 = 0.0f;
            for (u32 v : globalVerts) r2 = (std::max)(r2, (P[v] - center).lengthSq());
            c.sphere = Vec4(center, std::sqrt(r2));

            Vec3 axis{ 0, 0, 0 };
            f32 minDot = 1.0f;
            u32 normals = 0;
            for (u32 pass = 0; pass < 2; ++pass)
            {
                for (u32 t : tris)
                {
                    const Vec3& p0 = P[globalVerts[decode(t, 0)]];
                    const Vec3 n = Vec3::cross(P[globalVerts[decode(t, 1)]] - p0, P[globalVerts[decode(t, 2)]] - p0);
                    const f32 len = n.length();
                    if (len < 1e-12f) continue;
                    if (pass == 0) { axis += n / len; ++normals; }
                    else minDot = (std::min)(minDot, Vec3::dot(n / len, axis));
                }
                if (pass == 0)
                {
                    if (normals == 0 || axis.length() <= 1e-4f) break;
                    axis = axis.normalized();
                }
            }
            f32 cutoff = 2.0f;  // never cull
            if (normals > 0 && axis.length() > 0.5f && minDot > 0.1f) cutoff = std::sqrt(1.0f - minDot * minDot);
            c.cone      = Vec4(axis, cutoff);
            c.lodSphere = c.sphere;
            out.vertices.insert(out.vertices.end(), globalVerts.begin(), globalVerts.end());
            out.triangles.insert(out.triangles.end(), tris.begin(), tris.end());
            out.clusters.push_back(c);
        }

        void buildClusters(const std::vector<Vec3>& P, const u32* idx, usize triCount, ClusterBatch& out)
        {
            if (triCount == 0) return;
            // Local vertex ids.
            std::vector<u32> uniq;
            std::vector<u32> li(triCount * 3);
            {
                u32 maxIndex = 0;
                for (usize i = 0; i < triCount * 3; ++i) maxIndex = (std::max)(maxIndex, idx[i]);
                if (triCount >= 32768)
                {
                    std::vector<u32> map(static_cast<usize>(maxIndex) + 1, kClusterNone);
                    for (usize i = 0; i < triCount * 3; ++i) map[idx[i]] = 0;
                    for (u32 v = 0; v <= maxIndex; ++v)
                        if (map[v] == 0) { map[v] = static_cast<u32>(uniq.size()); uniq.push_back(v); }
                    for (usize i = 0; i < triCount * 3; ++i) li[i] = map[idx[i]];
                }
                else
                {
                    uniq.assign(idx, idx + triCount * 3);
                    std::sort(uniq.begin(), uniq.end());
                    uniq.erase(std::unique(uniq.begin(), uniq.end()), uniq.end());
                    for (usize i = 0; i < triCount * 3; ++i)
                        li[i] = static_cast<u32>(std::lower_bound(uniq.begin(), uniq.end(), idx[i]) - uniq.begin());
                }
            }
            const u32 nv = static_cast<u32>(uniq.size());

            std::vector<u32> vstart(nv + 1, 0), vtris(triCount * 3);
            for (u32 v : li) ++vstart[v + 1];
            for (u32 v = 0; v < nv; ++v) vstart[v + 1] += vstart[v];
            {
                std::vector<u32> fill(vstart.begin(), vstart.end() - 1);
                for (usize i = 0; i < triCount * 3; ++i) vtris[fill[li[i]]++] = static_cast<u32>(i / 3);
            }

            std::vector<Vec3> cen(triCount);
            AABB box{};
            for (usize t = 0; t < triCount; ++t)
            {
                cen[t] = (P[idx[t * 3]] + P[idx[t * 3 + 1]] + P[idx[t * 3 + 2]]) * (1.0f / 3.0f);
                box.expand(cen[t]);
            }
            const Vec3 ext = box.max - box.min;
            const f32 inv = 1023.0f / (std::max)({ ext.x, ext.y, ext.z, 1e-20f });
            std::vector<u64> keyed(triCount);
            for (usize t = 0; t < triCount; ++t)
            {
                const Vec3 q = (cen[t] - box.min) * inv;
                keyed[t] = (static_cast<u64>(morton3(static_cast<u32>(q.x), static_cast<u32>(q.y), static_cast<u32>(q.z))) << 32) | t;
            }
            std::sort(keyed.begin(), keyed.end());

            std::vector<u8> used(triCount, 0);
            std::vector<u32> stamp(triCount, kClusterNone);
            std::vector<i32> slot(nv, -1);
            std::vector<u32> cverts, ctris, cand, globalVerts;
            cverts.reserve(kClusterMaxVertices);
            ctris.reserve(kClusterMaxTriangles);
            usize seedPos = 0;
            u32 clusterId = 0;
            Vec3 csum{};

            auto freshVerts = [&](u32 t) {
                u32 n = 0;
                for (u32 k = 0; k < 3; ++k)
                {
                    const u32 v = li[t * 3 + k];
                    if (slot[v] >= 0) continue;
                    bool dup = false;
                    for (u32 j = 0; j < k; ++j) dup |= li[t * 3 + j] == v;
                    n += dup ? 0u : 1u;
                }
                return n;
            };
            auto add = [&](u32 t) {
                used[t] = 1;
                u32 packed = 0;
                for (u32 k = 0; k < 3; ++k)
                {
                    const u32 v = li[t * 3 + k];
                    if (slot[v] < 0)
                    {
                        slot[v] = static_cast<i32>(cverts.size());
                        cverts.push_back(v);
                    }
                    packed |= static_cast<u32>(slot[v]) << (8 * k);
                }
                ctris.push_back(packed);
                csum += cen[t];
                for (u32 k = 0; k < 3; ++k)
                {
                    const u32 v = li[t * 3 + k];
                    for (u32 j = vstart[v]; j < vstart[v + 1]; ++j)
                    {
                        const u32 u = vtris[j];
                        if (used[u] || stamp[u] == clusterId) continue;
                        stamp[u] = clusterId;
                        cand.push_back(u);
                    }
                }
            };

            for (;;)
            {
                while (seedPos < triCount && used[static_cast<u32>(keyed[seedPos])]) ++seedPos;
                if (seedPos == triCount) break;
                cand.clear();
                csum = {};
                add(static_cast<u32>(keyed[seedPos]));
                while (ctris.size() < kClusterMaxTriangles)
                {
                    const Vec3 center = csum / static_cast<f32>(ctris.size());
                    u32 best = kClusterNone, bestFresh = 4;
                    f32 bestD = kInf;
                    bool connected = false;  // some free neighbour exists (fitting or not)
                    usize w = 0;
                    for (usize i = 0; i < cand.size(); ++i)
                    {
                        const u32 u = cand[i];
                        if (used[u]) continue;
                        connected = true;
                        const u32 fresh = freshVerts(u);
                        if (cverts.size() + fresh > kClusterMaxVertices) continue;  // never fits again
                        cand[w++] = u;
                        const f32 d = (cen[u] - center).lengthSq();
                        if (fresh < bestFresh || (fresh == bestFresh && d < bestD))
                        {
                            best = u;
                            bestFresh = fresh;
                            bestD = d;
                        }
                    }
                    cand.resize(w);
                    if (best == kClusterNone)
                    {
                        if (connected) break;  // full: no neighbour fits
                        // Island exhausted: continue with the next free triangle in Morton order.
                        while (seedPos < triCount && used[static_cast<u32>(keyed[seedPos])]) ++seedPos;
                        if (seedPos == triCount) break;
                        const u32 t = static_cast<u32>(keyed[seedPos]);
                        if (cverts.size() + freshVerts(t) > kClusterMaxVertices) break;
                        best = t;
                    }
                    add(best);
                }
                globalVerts.clear();
                for (u32 v : cverts) globalVerts.push_back(uniq[v]);
                emitCluster(P, globalVerts, ctris, out);
                for (u32 v : cverts) slot[v] = -1;
                cverts.clear();
                ctris.clear();
                ++clusterId;
            }
        }

        // -------------------------------------------------------------------------------------
        // Graph partitioning in the spirit of METIS (Karypis & Kumar, "A Fast and High Quality
        // Multilevel Scheme for Partitioning Irregular Graphs", SIAM J. Sci. Comput. 1998):
        // recursive bisection; each bisection coarsens by heavy-edge matching, splits the
        // coarsest graph by greedy graph growing, then projects back with Fiduccia-Mattheyses
        // refinement at every level.
        // -------------------------------------------------------------------------------------
        struct Graph
        {
            u32 n{ 0 };
            std::vector<u32> xadj, adj;
            std::vector<i32> ew, vw;
            std::vector<Vec3> pos;
        };

        struct Rng
        {
            u64 s{ 0x9E3779B97F4A7C15ull };
            u32 next()
            {
                s ^= s << 13;
                s ^= s >> 7;
                s ^= s << 17;
                return static_cast<u32>(s >> 32);
            }
        };

        i64 cutOf(const Graph& g, const std::vector<u8>& side)
        {
            i64 c = 0;
            for (u32 v = 0; v < g.n; ++v)
                for (u32 e = g.xadj[v]; e < g.xadj[v + 1]; ++e)
                    if (side[v] != side[g.adj[e]]) c += g.ew[e];
            return c / 2;
        }

        void refine(const Graph& g, std::vector<u8>& side, i64 target0, i64 tol)
        {
            const u32 n = g.n;
            i64 w0 = 0;
            for (u32 v = 0; v < n; ++v)
                if (side[v] == 0) w0 += g.vw[v];
            auto violation = [&](i64 a) { return (std::max<i64>)(0, std::llabs(a - target0) - tol); };
            std::vector<i64> gain(n);
            std::vector<u8> locked(n);
            std::vector<u32> moves;
            for (u32 pass = 0; pass < 8; ++pass)
            {
                std::priority_queue<std::pair<i64, u32>> heap;
                const bool imbalanced = violation(w0) > 0;
                for (u32 v = 0; v < n; ++v)
                {
                    i64 ext = 0, in = 0;
                    for (u32 e = g.xadj[v]; e < g.xadj[v + 1]; ++e) (side[g.adj[e]] != side[v] ? ext : in) += g.ew[e];
                    gain[v] = ext - in;
                    if (ext > 0 || imbalanced) heap.push({ gain[v], v });
                }
                std::fill(locked.begin(), locked.end(), u8{ 0 });
                moves.clear();
                i64 cut = cutOf(g, side), bestCut = cut, bestViol = violation(w0);
                usize bestLen = 0;
                u32 sinceBest = 0;
                while (!heap.empty() && sinceBest < 64)
                {
                    const auto [gv, v] = heap.top();
                    heap.pop();
                    if (locked[v] || gv != gain[v]) continue;
                    const i64 nw0 = side[v] == 0 ? w0 - g.vw[v] : w0 + g.vw[v];
                    if (violation(nw0) > 0 && violation(nw0) >= violation(w0)) continue;  // only moves that keep or improve the balance
                    cut -= gain[v];
                    gain[v] = -gain[v];
                    side[v] ^= 1u;
                    locked[v] = 1;
                    w0 = nw0;
                    moves.push_back(v);
                    for (u32 e = g.xadj[v]; e < g.xadj[v + 1]; ++e)
                    {
                        const u32 u = g.adj[e];
                        gain[u] += (side[u] == side[v]) ? -2 * g.ew[e] : 2 * g.ew[e];
                        if (!locked[u]) heap.push({ gain[u], u });
                    }
                    const i64 viol = violation(w0);
                    if (viol < bestViol || (viol == bestViol && cut < bestCut))
                    {
                        bestViol = viol;
                        bestCut = cut;
                        bestLen = moves.size();
                        sinceBest = 0;
                    }
                    else ++sinceBest;
                }
                for (usize i = moves.size(); i-- > bestLen;)
                {
                    const u32 v = moves[i];
                    w0 += side[v] == 0 ? -g.vw[v] : g.vw[v];
                    side[v] ^= 1u;
                }
                if (bestLen == 0) break;
            }
        }

        void growBisect(const Graph& g, std::vector<u8>& side, i64 target0, i64 tol, Rng& rng)
        {
            const u32 n = g.n;
            std::vector<i64> deg(n, 0);
            for (u32 v = 0; v < n; ++v)
                for (u32 e = g.xadj[v]; e < g.xadj[v + 1]; ++e) deg[v] += g.ew[e];
            auto farthest = [&](u32 start) {
                std::vector<u32> dist(n, kClusterNone), queue{ start };
                dist[start] = 0;
                u32 last = start;
                for (usize q = 0; q < queue.size(); ++q)
                {
                    last = queue[q];
                    for (u32 e = g.xadj[last]; e < g.xadj[last + 1]; ++e)
                        if (dist[g.adj[e]] == kClusterNone) { dist[g.adj[e]] = dist[last] + 1; queue.push_back(g.adj[e]); }
                }
                return last;
            };

            std::vector<u8> trial(n);
            std::vector<i64> conn(n);
            i64 bestScore = std::numeric_limits<i64>::max();
            const u32 trials = n <= 2 ? 1u : 8u;
            for (u32 t = 0; t < trials; ++t)
            {
                const u32 seed = t == 0 ? farthest(farthest(0)) : rng.next() % n;
                std::fill(trial.begin(), trial.end(), u8{ 1 });
                std::fill(conn.begin(), conn.end(), i64{ 0 });
                std::priority_queue<std::pair<i64, u32>> heap;
                heap.push({ -deg[seed], seed });
                i64 w0 = 0;
                Vec3 sum{};
                f32 sumW = 0.0f;
                while (w0 < target0)
                {
                    u32 v = kClusterNone;
                    while (!heap.empty())
                    {
                        const auto [gv, u] = heap.top();
                        heap.pop();
                        if (trial[u] == 1 && gv == 2 * conn[u] - deg[u]) { v = u; break; }
                    }
                    if (v == kClusterNone)
                    {
                        // Disconnected: continue with the free node nearest the region.
                        const Vec3 c = sumW > 0.0f ? sum / sumW : g.pos[seed];
                        f32 bestD = kInf;
                        for (u32 u = 0; u < n; ++u)
                            if (trial[u] == 1 && (g.pos[u] - c).lengthSq() < bestD) { bestD = (g.pos[u] - c).lengthSq(); v = u; }
                        if (v == kClusterNone) break;
                    }
                    if (w0 > 0 && std::llabs(w0 + g.vw[v] - target0) > std::llabs(w0 - target0)) break;
                    trial[v] = 0;
                    w0 += g.vw[v];
                    sum += g.pos[v] * static_cast<f32>(g.vw[v]);
                    sumW += static_cast<f32>(g.vw[v]);
                    for (u32 e = g.xadj[v]; e < g.xadj[v + 1]; ++e)
                    {
                        const u32 u = g.adj[e];
                        if (trial[u] != 1) continue;
                        conn[u] += g.ew[e];
                        heap.push({ 2 * conn[u] - deg[u], u });
                    }
                }
                const i64 score = cutOf(g, trial) + 1000000 * (std::max<i64>)(0, std::llabs(w0 - target0) - tol);
                if (score < bestScore)
                {
                    bestScore = score;
                    side = trial;
                }
            }
        }

        bool coarsen(const Graph& g, Graph& c, std::vector<u32>& cmap, Rng& rng)
        {
            const u32 n = g.n;
            std::vector<u32> order(n);
            std::iota(order.begin(), order.end(), 0u);
            for (u32 i = n; i > 1; --i) std::swap(order[i - 1], order[rng.next() % i]);
            i64 total = 0;
            for (i32 w : g.vw) total += w;
            const i64 maxVw = (std::max<i64>)(1, total / 24);
            std::vector<u32> match(n, kClusterNone);
            for (u32 v : order)
            {
                if (match[v] != kClusterNone) continue;
                u32 best = kClusterNone;
                i32 bw = -1;
                for (u32 e = g.xadj[v]; e < g.xadj[v + 1]; ++e)
                {
                    const u32 u = g.adj[e];
                    if (u == v || match[u] != kClusterNone || g.vw[v] + g.vw[u] > maxVw) continue;
                    if (g.ew[e] > bw) { bw = g.ew[e]; best = u; }
                }
                if (best != kClusterNone) { match[v] = best; match[best] = v; }
                else match[v] = v;
            }
            cmap.assign(n, kClusterNone);
            std::vector<u32> first;
            for (u32 v = 0; v < n; ++v)
            {
                if (cmap[v] != kClusterNone) continue;
                cmap[v] = cmap[match[v]] = static_cast<u32>(first.size());
                first.push_back(v);
            }
            const u32 nc = static_cast<u32>(first.size());
            if (nc > n - n / 10) return false;  // barely shrinks (isolated nodes)

            c = {};
            c.n = nc;
            c.xadj.assign(nc + 1, 0);
            c.vw.resize(nc);
            c.pos.resize(nc);
            std::vector<u32> mark(nc, kClusterNone), touched;
            std::vector<i32> acc(nc, 0);
            for (u32 cv = 0; cv < nc; ++cv)
            {
                const u32 a = first[cv], b = match[a];
                c.vw[cv]  = g.vw[a] + (b != a ? g.vw[b] : 0);
                c.pos[cv] = b != a ? (g.pos[a] * static_cast<f32>(g.vw[a]) + g.pos[b] * static_cast<f32>(g.vw[b])) / static_cast<f32>(c.vw[cv]) : g.pos[a];
                touched.clear();
                for (u32 m : { a, b })
                {
                    if (m == b && b == a) continue;
                    for (u32 e = g.xadj[m]; e < g.xadj[m + 1]; ++e)
                    {
                        const u32 cu = cmap[g.adj[e]];
                        if (cu == cv) continue;
                        if (mark[cu] != cv) { mark[cu] = cv; acc[cu] = 0; touched.push_back(cu); }
                        acc[cu] += g.ew[e];
                    }
                }
                for (u32 cu : touched) { c.adj.push_back(cu); c.ew.push_back(acc[cu]); }
                c.xadj[cv + 1] = static_cast<u32>(c.adj.size());
            }
            return true;
        }

        void bisect(const Graph& g, std::vector<u8>& side, i64 target0, i64 tol, Rng& rng)
        {
            Graph c;
            std::vector<u32> cmap;
            if (g.n > 64 && coarsen(g, c, cmap, rng))
            {
                std::vector<u8> cs;
                bisect(c, cs, target0, tol, rng);
                side.resize(g.n);
                for (u32 v = 0; v < g.n; ++v) side[v] = cs[cmap[v]];
            }
            else growBisect(g, side, target0, tol, rng);
            refine(g, side, target0, tol);
        }

        // Parts of at most maxPart nodes (unit weights); returns the part count.
        u32 partitionGraph(const Graph& g, u32 maxPart, std::vector<u32>& part)
        {
            part.assign(g.n, 0);
            u32 parts = 0;
            Rng rng{};
            std::vector<u32> local(g.n, kClusterNone);
            std::vector<std::vector<u32>> stack;
            stack.emplace_back(g.n);
            std::iota(stack.back().begin(), stack.back().end(), 0u);
            while (!stack.empty())
            {
                std::vector<u32> nodes = std::move(stack.back());
                stack.pop_back();
                if (nodes.size() <= maxPart)
                {
                    for (u32 v : nodes) part[v] = parts;
                    ++parts;
                    continue;
                }
                Graph s;
                s.n = static_cast<u32>(nodes.size());
                for (u32 i = 0; i < s.n; ++i) local[nodes[i]] = i;
                s.xadj.assign(s.n + 1, 0);
                s.vw.assign(s.n, 1);
                s.pos.resize(s.n);
                for (u32 i = 0; i < s.n; ++i)
                {
                    const u32 v = nodes[i];
                    s.pos[i] = g.pos[v];
                    for (u32 e = g.xadj[v]; e < g.xadj[v + 1]; ++e)
                    {
                        if (local[g.adj[e]] == kClusterNone) continue;
                        s.adj.push_back(local[g.adj[e]]);
                        s.ew.push_back(g.ew[e]);
                    }
                    s.xadj[i + 1] = static_cast<u32>(s.adj.size());
                }
                for (u32 v : nodes) local[v] = kClusterNone;

                const u32 count = static_cast<u32>(nodes.size());
                const u32 numParts = (count + maxPart - 1) / maxPart;
                const i64 target0 = static_cast<i64>(count) * (numParts / 2) / numParts;
                const i64 tol = (std::max<i64>)(1, count / 64);
                std::vector<u8> side;
                bisect(s, side, target0, tol, rng);
                std::vector<u32> a, b;
                for (u32 i = 0; i < count; ++i) (side[i] == 0 ? a : b).push_back(nodes[i]);
                if (a.empty() || b.empty())  // degenerate split: halve in order
                {
                    a.assign(nodes.begin(), nodes.begin() + target0);
                    b.assign(nodes.begin() + target0, nodes.end());
                }
                stack.push_back(std::move(b));
                stack.push_back(std::move(a));
            }
            return parts;
        }

        // Cluster adjacency: weight = number of position-space edges two clusters share.
        Graph clusterGraph(const ClusterHierarchy& h, const std::vector<u32>& cur, const std::vector<u32>& rep, std::vector<u32>& owner,
                           std::vector<u8>& multi)
        {
            const u32 n = static_cast<u32>(cur.size());
            auto forVerts = [&](auto&& fn) {
                for (u32 i = 0; i < n; ++i)
                {
                    const HierarchyCluster& c = h.clusters[cur[i]];
                    for (u32 k = 0; k < c.vertexCount; ++k) fn(i, rep[h.vertices[c.vertexOffset + k]]);
                }
            };
            forVerts([&](u32 i, u32 r) {
                if (owner[r] == kClusterNone) owner[r] = i;
                else if (owner[r] != i) multi[r] = 1;
            });
            std::vector<std::pair<u64, u32>> edges;
            for (u32 i = 0; i < n; ++i)
            {
                const HierarchyCluster& c = h.clusters[cur[i]];
                for (u32 t = 0; t < c.triangleCount; ++t)
                {
                    const u32 packed = h.triangles[c.triangleOffset + t];
                    for (u32 k = 0; k < 3; ++k)
                    {
                        const u32 a = rep[h.vertices[c.vertexOffset + decode(packed, k)]];
                        const u32 b = rep[h.vertices[c.vertexOffset + decode(packed, (k + 1) % 3)]];
                        if (a == b || !multi[a] || !multi[b]) continue;
                        edges.push_back({ (static_cast<u64>((std::min)(a, b)) << 32) | (std::max)(a, b), i });
                    }
                }
            }
            forVerts([&](u32, u32 r) { owner[r] = kClusterNone; multi[r] = 0; });
            std::sort(edges.begin(), edges.end());
            std::vector<u64> pairs;  // (min << 32 | max) per shared edge
            for (usize i = 0; i < edges.size();)
            {
                usize j = i;
                while (j < edges.size() && edges[j].first == edges[i].first) ++j;
                for (usize x = i; x < j; ++x)
                    for (usize y = x + 1; y < j; ++y)
                        if (edges[x].second != edges[y].second)
                            pairs.push_back((static_cast<u64>((std::min)(edges[x].second, edges[y].second)) << 32) |
                                            (std::max)(edges[x].second, edges[y].second));
                i = j;
            }
            std::sort(pairs.begin(), pairs.end());
            Graph g;
            g.n = n;
            g.vw.assign(n, 1);
            g.pos.resize(n);
            for (u32 i = 0; i < n; ++i)
            {
                const Vec4& s = h.clusters[cur[i]].sphere;
                g.pos[i] = Vec3(s.x, s.y, s.z);
            }
            std::vector<std::pair<u32, u32>> undirected;  // (a, b) with weight in w
            std::vector<i32> w;
            for (usize i = 0; i < pairs.size();)
            {
                usize j = i;
                while (j < pairs.size() && pairs[j] == pairs[i]) ++j;
                undirected.push_back({ static_cast<u32>(pairs[i] >> 32), static_cast<u32>(pairs[i]) });
                w.push_back(static_cast<i32>(j - i));
                i = j;
            }
            g.xadj.assign(n + 1, 0);
            for (const auto& [a, b] : undirected) { ++g.xadj[a + 1]; ++g.xadj[b + 1]; }
            for (u32 i = 0; i < n; ++i) g.xadj[i + 1] += g.xadj[i];
            g.adj.resize(g.xadj[n]);
            g.ew.resize(g.xadj[n]);
            std::vector<u32> fill(g.xadj.begin(), g.xadj.end() - 1);
            for (usize e = 0; e < undirected.size(); ++e)
            {
                const auto [a, b] = undirected[e];
                g.adj[fill[a]] = b; g.ew[fill[a]++] = w[e];
                g.adj[fill[b]] = a; g.ew[fill[b]++] = w[e];
            }
            return g;
        }

        void appendBatch(ClusterHierarchy& h, ClusterBatch& b, u32 level, u32 generatingGroup, const Vec4& lodSphere, f32 lodError)
        {
            const u32 vBase = static_cast<u32>(h.vertices.size()), tBase = static_cast<u32>(h.triangles.size());
            h.vertices.insert(h.vertices.end(), b.vertices.begin(), b.vertices.end());
            h.triangles.insert(h.triangles.end(), b.triangles.begin(), b.triangles.end());
            for (HierarchyCluster c : b.clusters)
            {
                c.vertexOffset += vBase;
                c.triangleOffset += tBase;
                c.level = level;
                c.generatingGroup = generatingGroup;
                if (generatingGroup != kClusterNone)
                {
                    c.lodSphere = lodSphere;
                    c.lodError  = lodError;
                }
                h.clusters.push_back(c);
            }
        }

        // T16.7: the coarser version of a group of leaves. Small collapses first (a leaf of 20 triangles becomes one of 4), then
        // whole leaves go, picked by a hash so the crown thins evenly, and the rest grow about their middle until the area is that
        // of before. Pieces cut by the border of the group stay as they are. False: this is no group of leaves.
        // T16.8: pieces of about one size do this among themselves. Needles would otherwise go first and the twigs between them
        // grow in their place, which turns a green fir brown.
        struct LeafGroup
        {
            std::vector<u32> indices;                          // into the local vertices, then into `moved`
            std::vector<std::pair<u32, Vec3>> moved;           // local source vertex, place
            f32 error{ 0.0f };
        };
        bool simplifyLeaves(const std::vector<Vec3>& P, const std::vector<u32>& idx, const std::vector<u8>& locked, usize targetTris, LeafGroup& out)
        {
            const u32 n = static_cast<u32>(P.size());
            std::vector<u32> root(n);
            std::iota(root.begin(), root.end(), 0u);
            const auto find = [&](u32 v) {
                while (root[v] != v) v = root[v] = root[root[v]];
                return v;
            };
            const std::vector<u32> rep = weldPositions(P);
            for (u32 v = 0; v < n; ++v) root[find(v)] = find(rep[v]);
            for (usize i = 0; i + 2 < idx.size(); i += 3)
            {
                root[find(idx[i])]     = find(idx[i + 1]);
                root[find(idx[i + 1])] = find(idx[i + 2]);
            }
            struct Leaf
            {
                f32 before{ 0 }, after{ 0 };  // area
                Vec3 middle{};
                f32 radius{ 0 };
                u32 triangles{ 0 };
                bool fixed{ false }, gone{ false };
                u32 kind{ 0 };  // by size
            };
            std::vector<u32> number(n, kClusterNone);
            std::vector<Leaf> leaf;
            const auto leafOf = [&](u32 v) {
                u32& k = number[find(v)];
                if (k == kClusterNone) { k = static_cast<u32>(leaf.size()); leaf.emplace_back(); }
                return k;
            };
            const auto area = [&](const std::vector<u32>& list, usize i) {
                return 0.5f * Vec3::cross(P[list[i + 1]] - P[list[i]], P[list[i + 2]] - P[list[i]]).length();
            };
            f32 total = 0.0f;
            for (usize i = 0; i + 2 < idx.size(); i += 3)
            {
                Leaf& l = leaf[leafOf(idx[i])];
                const f32 a = area(idx, i);
                l.before += a;
                l.middle += (P[idx[i]] + P[idx[i + 1]] + P[idx[i + 2]]) * (a / 3.0f);
                total += a;
            }
            if (leaf.size() < 6 || total <= 0.0f) return false;
            for (Leaf& l : leaf) if (l.before > 0.0f) l.middle = l.middle * (1.0f / l.before);
            for (u32 v : idx)
            {
                Leaf& l = leaf[leafOf(v)];
                l.radius = (std::max)(l.radius, (P[v] - l.middle).length());
                l.fixed |= locked[v] != 0;
            }
            f32 radius = 0.0f, weight = 0.0f;
            for (const Leaf& l : leaf) { radius += l.radius * l.before; weight += l.before; }
            radius /= weight;
            // Sizes: steps of a factor 2 around the median.
            constexpr u32 kKinds = 5;
            struct Kind { f32 before{ 0 }, kept{ 0 }, fixedNow{ 0 }, grow{ 1.0f }; usize had{ 0 }, tris{ 0 }; std::vector<u32> order; };
            std::array<Kind, kKinds> kinds;
            {
                std::vector<f32> sizes(leaf.size());
                for (usize i = 0; i < leaf.size(); ++i) sizes[i] = leaf[i].radius;
                std::ranges::nth_element(sizes, sizes.begin() + sizes.size() / 2);
                const f32 median = (std::max)(sizes[sizes.size() / 2], 1e-9f);
                for (Leaf& l : leaf)
                {
                    l.kind = static_cast<u32>(std::clamp(std::floor(std::log2((std::max)(l.radius / median, 1e-3f)) + 0.5f) + 2.0f, 0.0f, static_cast<f32>(kKinds - 1)));
                    kinds[l.kind].before += l.before;
                }
            }
            for (usize i = 0; i + 2 < idx.size(); i += 3) ++kinds[leaf[leafOf(idx[i])].kind].had;
            f32 finest = radius;  // the small collapses must leave the smallest pieces that matter
            for (u32 k = 0; k < kKinds; ++k)
                if (kinds[k].before > total * 0.1f)
                {
                    f32 sum = 0.0f;
                    for (const Leaf& l : leaf) if (l.kind == k) sum += l.radius * l.before;
                    finest = (std::min)(finest, sum / kinds[k].before);
                }

            SimplifyResult r = simplifyMesh(P, idx, targetTris * 3, finest * 0.2f, &locked, true);
            if (r.indices.empty()) { r.indices = idx; r.error = 0.0f; }
            const auto count = [&] {
                for (Leaf& l : leaf) { l.after = 0.0f; l.triangles = 0; }
                for (usize i = 0; i + 2 < r.indices.size(); i += 3)
                {
                    Leaf& l = leaf[leafOf(r.indices[i])];
                    l.after += area(r.indices, i);
                    ++l.triangles;
                }
            };
            count();
            {
                // A thin needle collapses to nothing: it keeps its triangles instead and takes its chance with the others.
                std::vector<u32> list;
                list.reserve(r.indices.size());
                const auto take = [&](const std::vector<u32>& from, bool lost) {
                    for (usize i = 0; i + 2 < from.size(); i += 3)
                        if (const Leaf& l = leaf[leafOf(from[i])]; (l.after < 0.6f * l.before) == lost) list.insert(list.end(), { from[i], from[i + 1], from[i + 2] });
                };
                take(r.indices, false);
                take(idx, true);
                if (list.size() != r.indices.size()) { r.indices = std::move(list); count(); }
            }
            for (u32 i = 0; i < leaf.size(); ++i)
            {
                kinds[leaf[i].kind].tris += leaf[i].triangles;
                if (!leaf[i].fixed && leaf[i].triangles) kinds[leaf[i].kind].order.push_back(i);
            }
            const auto lot = [&](u32 i) {
                const u32 v = std::bit_cast<u32>(leaf[i].middle.x) * 73856093u ^ std::bit_cast<u32>(leaf[i].middle.y) * 19349663u ^ std::bit_cast<u32>(leaf[i].middle.z) * 83492791u;
                return (v ^ (v >> 15)) * 2654435769u;
            };
            bool dropped = false;
            f32 grown = 1.0f;
            const f64 share = static_cast<f64>(targetTris) * 3.0 / static_cast<f64>(idx.size());
            for (Kind& k : kinds)
            {
                std::ranges::sort(k.order, [&](u32 a, u32 b) { const u32 x = lot(a), y = lot(b); return x != y ? x < y : a < b; });
                for (usize i = 0; i + 1 < k.order.size() && static_cast<f64>(k.tris) > share * static_cast<f64>(k.had) * 1.05; ++i)
                {
                    leaf[k.order[i]].gone = dropped = true;
                    k.tris -= leaf[k.order[i]].triangles;
                }
            }
            // What the free pieces of a size have to make up for: everything it lost, theirs and that of the fixed ones.
            for (const Leaf& l : leaf) (l.fixed ? kinds[l.kind].fixedNow : kinds[l.kind].kept) += l.gone ? 0.0f : l.after;
            bool any = false;
            for (Kind& k : kinds)
            {
                if (k.kept <= 0.0f) continue;
                any = true;
                k.grow = std::clamp(std::sqrt((std::max)(k.before - k.fixedNow, 0.0f) / k.kept), 1.0f, 1.6f);
                if (k.before > total * 0.05f) grown = (std::max)(grown, k.grow);
            }
            if (!any) return false;
            std::unordered_map<u32, u32> at;
            for (usize i = 0; i + 2 < r.indices.size(); i += 3)
            {
                const Leaf& l = leaf[leafOf(r.indices[i])];
                if (l.gone) continue;
                const f32 grow = kinds[l.kind].grow;
                for (u32 k = 0; k < 3; ++k)
                {
                    const u32 v = r.indices[i + k];
                    if (l.fixed || grow < 1.001f) { out.indices.push_back(v); continue; }
                    const auto [it, fresh] = at.try_emplace(v, n + static_cast<u32>(out.moved.size()));
                    if (fresh) out.moved.emplace_back(v, l.middle + (P[v] - l.middle) * grow);
                    out.indices.push_back(it->second);
                }
            }
            // A leaf that went missing or grew is off by about half its size.
            out.error = (std::max)(r.error, dropped ? radius * 0.5f * grown : radius * (grown - 1.0f));
            return true;
        }

        f32 projectedError(const Vec4& s, f32 error, const Vec3& eye)
        {
            if (error <= 0.0f) return 0.0f;
            const f32 d = (eye - Vec3(s.x, s.y, s.z)).length() - s.w;
            return d <= 1e-12f ? kInf : error / d;
        }
    }

    bool buildClusterHierarchy(const std::vector<Vec3>& source, const std::vector<u32>& indices, ClusterHierarchy& out,
                               ClusterBuildStats* statsOut, u32 threads, std::vector<ClusterExtraVertex>* leaves)
    {
        std::vector<Vec3> enlarged;  // the source and what the leaves add
        if (leaves) { leaves->clear(); enlarged = source; }
        const std::vector<Vec3>& positions = leaves ? enlarged : source;
        const auto t0 = Clock::now();
        out = {};
        ClusterBuildStats stats{};
        if (threads == 0) threads = (std::max)(1u, std::thread::hardware_concurrency());
        stats.threads = threads;

        std::vector<u32> tris;
        tris.reserve(indices.size());
        const usize n = positions.size();
        for (usize i = 0; i + 2 < indices.size(); i += 3)
        {
            const u32 a = indices[i], b = indices[i + 1], c = indices[i + 2];
            if (a >= n || b >= n || c >= n || a == b || b == c || a == c) continue;
            tris.insert(tris.end(), { a, b, c });
        }
        if (tris.empty()) return false;
        out.sourceTriangles = static_cast<u32>(tris.size() / 3);
        std::vector<u32> rep = weldPositions(positions);

        auto tc = Clock::now();
        {
            ClusterBatch b0;
            buildClusters(positions, tris.data(), tris.size() / 3, b0);
            appendBatch(out, b0, 0, kClusterNone, {}, 0.0f);
        }
        stats.clusterMs += msSince(tc);

        std::vector<u32> current(out.clusters.size());
        std::iota(current.begin(), current.end(), 0u);
        std::vector<u32> owner(n, kClusterNone);
        std::vector<u8> multi(n, 0), lockedRep(n, 0), permLocked(n, 0);

        auto levelTriangles = [&](const std::vector<u32>& list) {
            u32 t = 0;
            for (u32 c : list) t += out.clusters[c].triangleCount;
            return t;
        };
        stats.trianglesPerLevel.push_back(levelTriangles(current));
        stats.clustersPerLevel.push_back(static_cast<u32>(current.size()));

        struct GroupWork
        {
            std::vector<u32> members;
            Vec4 sphere{};
            f32 error{ 0.0f };
            bool stalled{ false };
            ClusterBatch batch;
            std::vector<ClusterExtraVertex> extra;  // its numbers in the batch start at the vertex count of this level
        };

        for (u32 level = 0; current.size() > 1 && level < 32; ++level)
        {
            // 1. Group the clusters of this level.
            auto tp = Clock::now();
            std::vector<u32> part;
            u32 partCount = 1;
            if (current.size() <= kClusterMaxGroup) part.assign(current.size(), 0);
            else
            {
                const Graph g = clusterGraph(out, current, rep, owner, multi);
                partCount = partitionGraph(g, kClusterMaxGroup, part);
            }
            std::vector<GroupWork> work(partCount);
            for (u32 i = 0; i < current.size(); ++i) work[part[i]].members.push_back(current[i]);
            work.erase(std::remove_if(work.begin(), work.end(), [](const GroupWork& w) { return w.members.empty(); }), work.end());

            // 2. Lock every position shared by two groups (and borders with roots of earlier levels).
            for (u32 gi = 0; gi < work.size(); ++gi)
                for (u32 c : work[gi].members)
                {
                    const HierarchyCluster& cl = out.clusters[c];
                    for (u32 k = 0; k < cl.vertexCount; ++k)
                    {
                        const u32 r = rep[out.vertices[cl.vertexOffset + k]];
                        if (owner[r] == kClusterNone) owner[r] = gi;
                        else if (owner[r] != gi) lockedRep[r] = 1;
                    }
                }
            stats.partitionMs += msSince(tp);

            // 3. Simplify every group to half its triangles and split the result into clusters.
            auto ts = Clock::now();
            parallelFor(threads, work.size(), [&](usize gi) {
                GroupWork& w = work[gi];
                std::vector<Vec4> spheres;
                std::vector<u32> groupTris;
                f32 childError = 0.0f;
                for (u32 c : w.members)
                {
                    const HierarchyCluster& cl = out.clusters[c];
                    spheres.push_back(cl.lodSphere);
                    childError = (std::max)(childError, cl.lodError);
                    for (u32 t = 0; t < cl.triangleCount; ++t)
                    {
                        const u32 packed = out.triangles[cl.triangleOffset + t];
                        for (u32 k = 0; k < 3; ++k) groupTris.push_back(out.vertices[cl.vertexOffset + decode(packed, k)]);
                    }
                }
                w.sphere = encloseSpheres(spheres.data(), spheres.size());

                std::vector<u32> uniq(groupTris);
                std::sort(uniq.begin(), uniq.end());
                uniq.erase(std::unique(uniq.begin(), uniq.end()), uniq.end());
                std::vector<Vec3> localPos(uniq.size());
                std::vector<u8> localLock(uniq.size());
                for (usize i = 0; i < uniq.size(); ++i)
                {
                    const u32 r  = rep[uniq[i]];
                    localPos[i]  = positions[r];  // welded wedges share one exact position, so the simplifier welds them too
                    localLock[i] = (lockedRep[r] | permLocked[r]) ? 1 : 0;
                }
                std::vector<u32> localIdx(groupTris.size());
                for (usize i = 0; i < groupTris.size(); ++i)
                    localIdx[i] = static_cast<u32>(std::lower_bound(uniq.begin(), uniq.end(), groupTris[i]) - uniq.begin());

                const usize target = (localIdx.size() / 3 / 2) * 3;
                if (LeafGroup leafy; leaves && target >= 3 && simplifyLeaves(localPos, localIdx, localLock, target / 3, leafy) && !leafy.indices.empty() &&
                                     leafy.indices.size() * 10 <= localIdx.size() * 9)
                {
                    w.error = (std::max)(childError, leafy.error);
                    const u32 base = static_cast<u32>(positions.size()), local = static_cast<u32>(uniq.size());
                    for (const auto& [v, p] : leafy.moved) w.extra.push_back({ uniq[v], p });
                    std::vector<u32> list(leafy.indices.size());
                    for (usize i = 0; i < list.size(); ++i) list[i] = leafy.indices[i] < local ? uniq[leafy.indices[i]] : base + leafy.indices[i] - local;
                    // The batch works on local positions: the shared array must not grow while the other groups read it.
                    std::vector<u32> used(list);
                    std::sort(used.begin(), used.end());
                    used.erase(std::unique(used.begin(), used.end()), used.end());
                    std::vector<Vec3> place(used.size());
                    for (usize i = 0; i < used.size(); ++i) place[i] = used[i] < base ? positions[used[i]] : w.extra[used[i] - base].position;
                    for (u32& v : list) v = static_cast<u32>(std::lower_bound(used.begin(), used.end(), v) - used.begin());
                    buildClusters(place, list.data(), list.size() / 3, w.batch);
                    for (u32& v : w.batch.vertices) v = used[v];
                    return;
                }
                const SimplifyResult r = simplifyMesh(localPos, localIdx, (std::max<usize>)(target, 3), 0.0f, &localLock, true);
                if (r.indices.empty() || r.indices.size() * 10 > localIdx.size() * 9)
                {
                    w.stalled = true;
                    return;
                }
                w.error = (std::max)(childError, r.error);  // T10.3: the maximum, not the sum: monotone up the DAG, and the sum over-refined far views ~30x
                std::vector<u32> simplified(r.indices.size());
                for (usize i = 0; i < r.indices.size(); ++i) simplified[i] = uniq[r.indices[i]];
                buildClusters(positions, simplified.data(), simplified.size() / 3, w.batch);
            });
            stats.simplifyMs += msSince(ts);

            if (leaves)  // T16.7: the new vertices get their final numbers
            {
                const u32 base = static_cast<u32>(positions.size());
                for (GroupWork& w : work)
                {
                    const u32 shift = static_cast<u32>(enlarged.size()) - base;
                    if (w.stalled || w.extra.empty()) continue;
                    for (u32& v : w.batch.vertices) if (v >= base) v += shift;
                    for (const ClusterExtraVertex& e : w.extra)
                    {
                        const u32 from = e.source < n ? e.source : (*leaves)[e.source - n].source;
                        leaves->push_back({ from, e.position });
                        enlarged.push_back(e.position);
                    }
                }
                if (enlarged.size() > base)
                {
                    // Pieces of leaves share points only among themselves; corners of one place weld as in the source.
                    std::vector<Vec3> added(enlarged.begin() + base, enlarged.end());
                    const std::vector<u32> weld = weldPositions(added);
                    rep.resize(enlarged.size());
                    for (usize i = 0; i < weld.size(); ++i) rep[base + i] = base + weld[i];
                    owner.resize(enlarged.size(), kClusterNone);
                    multi.resize(enlarged.size(), 0);
                    lockedRep.resize(enlarged.size(), 0);
                    permLocked.resize(enlarged.size(), 0);
                }
            }

            // 4. Groups, members and the next level (in group order: deterministic).
            for (const GroupWork& w : work)
                for (u32 c : w.members)
                {
                    const HierarchyCluster& cl = out.clusters[c];
                    for (u32 k = 0; k < cl.vertexCount; ++k)
                    {
                        const u32 r = rep[out.vertices[cl.vertexOffset + k]];
                        owner[r] = kClusterNone;
                        lockedRep[r] = 0;
                        if (w.stalled) permLocked[r] = 1;  // their neighbours must keep this border forever
                    }
                }
            std::vector<u32> next;
            for (GroupWork& w : work)
            {
                if (w.stalled)
                {
                    ++stats.stalledGroups;
                    continue;  // members stay roots
                }
                const u32 gi = static_cast<u32>(out.groups.size());
                ClusterGroup grp{};
                grp.lodSphere   = w.sphere;
                grp.error       = w.error;
                grp.level       = level;
                grp.firstMember = static_cast<u32>(out.groupMembers.size());
                grp.memberCount = static_cast<u32>(w.members.size());
                for (u32 c : w.members)
                {
                    out.groupMembers.push_back(c);
                    out.clusters[c].group = gi;
                }
                grp.firstGenerated = static_cast<u32>(out.clusters.size());
                grp.generatedCount = static_cast<u32>(w.batch.clusters.size());
                appendBatch(out, w.batch, level + 1, gi, w.sphere, w.error);
                for (u32 k = 0; k < grp.generatedCount; ++k) next.push_back(grp.firstGenerated + k);
                out.groups.push_back(grp);
            }
            if (next.empty()) break;
            current = std::move(next);
            stats.trianglesPerLevel.push_back(levelTriangles(current));
            stats.clustersPerLevel.push_back(static_cast<u32>(current.size()));
        }

        for (const HierarchyCluster& c : out.clusters)
        {
            out.levelCount = (std::max)(out.levelCount, c.level + 1);
            if (c.group == kClusterNone)
            {
                ++stats.roots;
                stats.rootTriangles += c.triangleCount;
            }
        }
        stats.levels   = out.levelCount;
        stats.clusters = static_cast<u32>(out.clusters.size());
        stats.groups   = static_cast<u32>(out.groups.size());
        stats.totalMs  = msSince(t0);
        if (statsOut) *statsOut = std::move(stats);
        return true;
    }

    void selectClusterLevel(const ClusterHierarchy& h, u32 level, std::vector<u32>& outClusters)
    {
        outClusters.clear();
        for (u32 i = 0; i < h.clusters.size(); ++i)
        {
            const HierarchyCluster& c = h.clusters[i];
            if (c.level == level || (c.level < level && c.group == kClusterNone)) outClusters.push_back(i);
        }
    }

    void selectClusterCut(const ClusterHierarchy& h, const Vec3& eye, f32 threshold, std::vector<u32>& outClusters, const std::vector<u8>* groupResident)
    {
        outClusters.clear();
        for (u32 i = 0; i < h.clusters.size(); ++i)
        {
            const HierarchyCluster& c = h.clusters[i];
            const f32 own = c.generatingGroup == kClusterNone ? 0.0f : projectedError(c.lodSphere, c.lodError, eye);
            const f32 parent = c.group == kClusterNone ? kInf : projectedError(h.groups[c.group].lodSphere, h.groups[c.group].error, eye);
            const bool leaf = c.generatingGroup == kClusterNone || (groupResident && !(*groupResident)[c.generatingGroup]);
            const bool there = c.group == kClusterNone || !groupResident || (*groupResident)[c.group];
            if ((own <= threshold || leaf) && parent > threshold && there) outClusters.push_back(i);
        }
    }

    void gatherClusterTriangles(const ClusterHierarchy& h, const std::vector<u32>& clusters, std::vector<u32>& outIndices)
    {
        outIndices.clear();
        for (u32 ci : clusters)
        {
            const HierarchyCluster& c = h.clusters[ci];
            for (u32 t = 0; t < c.triangleCount; ++t)
            {
                const u32 packed = h.triangles[c.triangleOffset + t];
                for (u32 k = 0; k < 3; ++k) outIndices.push_back(h.vertices[c.vertexOffset + decode(packed, k)]);
            }
        }
    }

    ClusterValidation validateClusterHierarchy(const ClusterHierarchy& h, const std::vector<Vec3>& positions,
                                               const std::vector<u32>& sourceIndices, const std::vector<std::vector<u8>>* residencies)
    {
        ClusterValidation v{};
        auto fail = [&](u32& counter, const std::string& what) {
            if (v.message.empty()) v.message = what;
            ++counter;
        };
        const u32 nc = static_cast<u32>(h.clusters.size());
        if (nc == 0)
        {
            v.message = "empty hierarchy";
            return v;
        }

        // Structure, monotonic errors, nested spheres.
        std::vector<u32> membership(nc, 0);
        for (u32 gi = 0; gi < h.groups.size(); ++gi)
        {
            const ClusterGroup& g = h.groups[gi];
            if (static_cast<u64>(g.firstMember) + g.memberCount > h.groupMembers.size() ||
                static_cast<u64>(g.firstGenerated) + g.generatedCount > nc || g.memberCount == 0)
            {
                fail(v.structureViolations, std::format("group {} ranges out of bounds", gi));
                continue;
            }
            for (u32 k = 0; k < g.memberCount; ++k)
            {
                const u32 m = h.groupMembers[g.firstMember + k];
                const HierarchyCluster& c = h.clusters[m];
                ++membership[m];
                if (c.group != gi || c.level != g.level) fail(v.structureViolations, std::format("cluster {} disagrees with group {}", m, gi));
                if (c.lodError > g.error) fail(v.errorViolations, std::format("cluster {} error {} above group {} error {}", m, c.lodError, gi, g.error));
                const f32 d = (Vec3(c.lodSphere.x, c.lodSphere.y, c.lodSphere.z) - Vec3(g.lodSphere.x, g.lodSphere.y, g.lodSphere.z)).length();
                if (d + c.lodSphere.w > g.lodSphere.w * 1.0001f + 1e-6f) fail(v.sphereViolations, std::format("cluster {} sphere outside group {}", m, gi));
            }
            for (u32 k = 0; k < g.generatedCount; ++k)
            {
                const HierarchyCluster& c = h.clusters[g.firstGenerated + k];
                if (c.generatingGroup != gi || c.level != g.level + 1 || c.lodError != g.error || c.lodSphere.w != g.lodSphere.w)
                    fail(v.structureViolations, std::format("cluster {} does not match its generating group {}", g.firstGenerated + k, gi));
            }
        }
        for (u32 i = 0; i < nc; ++i)
        {
            const HierarchyCluster& c = h.clusters[i];
            if (membership[i] != (c.group == kClusterNone ? 0u : 1u)) fail(v.structureViolations, std::format("cluster {} is in {} groups", i, membership[i]));
            if ((c.generatingGroup == kClusterNone) != (c.level == 0)) fail(v.structureViolations, std::format("cluster {} level / generating group mismatch", i));
            if (c.vertexCount == 0 || c.vertexCount > kClusterMaxVertices || c.triangleCount == 0 || c.triangleCount > kClusterMaxTriangles)
                fail(v.structureViolations, std::format("cluster {} has {} vertices / {} triangles", i, c.vertexCount, c.triangleCount));
        }

        // Cracks: an open edge (no reverse in the cut) that is not on the source mesh's border.
        const std::vector<u32> rep = weldPositions(positions);
        auto directedEdges = [&](const std::vector<u32>& idx) {
            std::vector<u64> e;
            e.reserve(idx.size());
            for (usize i = 0; i + 2 < idx.size(); i += 3)
            {
                const u32 r[3] = { rep[idx[i]], rep[idx[i + 1]], rep[idx[i + 2]] };
                if (r[0] == r[1] || r[1] == r[2] || r[0] == r[2]) continue;
                for (u32 k = 0; k < 3; ++k) e.push_back((static_cast<u64>(r[k]) << 32) | r[(k + 1) % 3]);
            }
            std::sort(e.begin(), e.end());
            return e;
        };
        auto reversed = [](u64 e) { return (e << 32) | (e >> 32); };
        std::vector<u8> border(positions.size(), 0);
        u64 sourceDup = 0;
        {
            const std::vector<u64> e = directedEdges(sourceIndices);
            for (usize i = 0; i < e.size(); ++i)
            {
                if (i > 0 && e[i] == e[i - 1]) ++sourceDup;
                if (!std::binary_search(e.begin(), e.end(), reversed(e[i])))
                {
                    ++v.sourceOpenEdges;
                    border[e[i] >> 32] = border[e[i] & 0xFFFFFFFFu] = 1;
                }
            }
        }
        std::string firstBad;
        auto checkCut = [&](const std::vector<u32>& cut, const std::string& label) {
            std::vector<u32> idx;
            gatherClusterTriangles(h, cut, idx);
            const std::vector<u64> e = directedEdges(idx);
            u64 cracks = 0, dup = 0;
            for (usize i = 0; i < e.size(); ++i)
            {
                if (i > 0 && e[i] == e[i - 1]) ++dup;
                if (!std::binary_search(e.begin(), e.end(), reversed(e[i])) && !(border[e[i] >> 32] && border[e[i] & 0xFFFFFFFFu])) ++cracks;
            }
            const u64 over = dup > sourceDup ? dup - sourceDup : 0;
            if ((cracks || over) && firstBad.empty()) firstBad = std::format("; first bad cut: {} ({} cracks, {} overlaps)", label, cracks, over);
            v.maxCrackEdges = (std::max)(v.maxCrackEdges, cracks);
            v.maxDuplicateEdges = (std::max)(v.maxDuplicateEdges, dup > sourceDup ? dup - sourceDup : 0);
        };
        std::vector<u32> cut;
        for (u32 level = 0; level < h.levelCount; ++level)
        {
            selectClusterLevel(h, level, cut);
            checkCut(cut, std::format("level {}", level));
            ++v.levelsChecked;
        }
        // View-dependent cuts: eyes around the mesh, thresholds that mix levels.
        AABB box{};
        for (const Vec3& p : positions) box.expand(p);
        const Vec3 center = box.center();
        const f32 radius = (std::max)((box.max - box.min).length() * 0.5f, 1e-6f);
        const Vec3 dirs[4] = { { 1, 0.3f, 0 }, { -0.4f, 0.2f, 1 }, { 0, -1, 0.2f }, { 0.6f, 0.6f, -0.6f } };
        const f32 thresholds[2] = { 0.002f, 0.01f };
        for (const Vec3& d : dirs)
            for (f32 dist : { 1.2f, 3.0f })
                for (f32 tau : thresholds)
                {
                    selectClusterCut(h, center + d.normalized() * (radius * dist), tau, cut);
                    checkCut(cut, std::format("view {} at {}R, tau {}", v.cutsChecked, dist, tau));
                    ++v.cutsChecked;
                    for (usize r = 0; residencies && r < residencies->size(); ++r)
                    {
                        selectClusterCut(h, center + d.normalized() * (radius * dist), tau, cut, &(*residencies)[r]);
                        checkCut(cut, std::format("residency {} at {}R, tau {}", r, dist, tau));
                        ++v.cutsChecked;
                    }
                }

        v.ok = v.errorViolations == 0 && v.sphereViolations == 0 && v.structureViolations == 0 && v.maxCrackEdges == 0 && v.maxDuplicateEdges == 0;
        if (v.message.empty())
            v.message = std::format("{} levels + {} view cuts: {} crack edges, {} overlapping edges (source has {} border edges)", v.levelsChecked,
                v.cutsChecked, v.maxCrackEdges, v.maxDuplicateEdges, v.sourceOpenEdges) + firstBad;
        return v;
    }
}
