// Cuts closed meshes into pieces (T25.9). Each piece is the mesh clipped by the planes around its cell; every cut is closed at once, so
// the next one meets a closed solid again. Both sides of a cut work with the same plane and the same corners and fit exactly.
// Cells: Voronoi, "Chunks" with even sites, "Splinters" in a space that is squeezed along the thing; "Bricks" from a lattice.
#include <Acheron/World/Breaking.h>
#include <Acheron/World/Sprites.h>
#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <map>
#include <random>
#include <unordered_map>

namespace acheron::world
{
    using content::MeshData;
    using content::Vertex;

    namespace
    {
        struct Corner { Vec3 p, n; Vec4 t; Vec2 uv; };
        struct Tri { Corner c[3]; i32 cut{ 0 }; bool other{ false }; };  // cut: number of the plane it closes, 0 = skin; other: on its far side
        using Soup = std::vector<Tri>;
        struct Plane { Vec3 n; f32 d{ 0 }; i32 number{ 0 }; bool other{ false }; };  // kept is what lies below it, or above if `other`

        struct Key { u32 x, y, z; bool operator==(const Key&) const = default; };
        struct KeyHash { usize operator()(const Key& k) const noexcept { u64 h = k.x * 0x9E3779B97F4A7C15ull; h = (h ^ (h >> 29) ^ k.y) * 0xBF58476D1CE4E5B9ull; h = (h ^ (h >> 31) ^ k.z) * 0x94D049BB133111EBull; return static_cast<usize>(h ^ (h >> 32)); } };
        Key keyOf(const Vec3& p) { return { std::bit_cast<u32>(p.x + 0.0f), std::bit_cast<u32>(p.y + 0.0f), std::bit_cast<u32>(p.z + 0.0f) }; }
        bool samePlace(const Vec3& a, const Vec3& b) { return a.x == b.x && a.y == b.y && a.z == b.z; }

        // The same bits for both triangles at an edge and for both sides of a cut.
        Corner between(const Corner& a, const Corner& b, f32 da, f32 db)
        {
            const bool turn = a.p.x != b.p.x ? a.p.x > b.p.x : a.p.y != b.p.y ? a.p.y > b.p.y : a.p.z > b.p.z;
            const Corner &l = turn ? b : a, &r = turn ? a : b;
            const f32 dl = turn ? db : da, dr = turn ? da : db, t = dl / (dl - dr);
            Corner o;
            o.p  = l.p + (r.p - l.p) * t;
            o.n  = (l.n + (r.n - l.n) * t).normalized();
            o.t  = Vec4(l.t.x + (r.t.x - l.t.x) * t, l.t.y + (r.t.y - l.t.y) * t, l.t.z + (r.t.z - l.t.z) * t, l.t.w);
            o.uv = { l.uv.x + (r.uv.x - l.uv.x) * t, l.uv.y + (r.uv.y - l.uv.y) * t };
            return o;
        }

        void basisOf(const Vec3& n, Vec3& u, Vec3& v)  // u x v = n
        {
            const Vec3 a = std::abs(n.y) < 0.8f ? Vec3{ 0, 1, 0 } : Vec3{ 1, 0, 0 };
            u = Vec3::cross(a, n).normalized();
            v = Vec3::cross(n, u);
        }

        bool holds(const std::vector<Vec2>& p, const std::vector<u32>& loop, const Vec2& q)
        {
            bool in = false;
            for (usize i = 0, k = loop.size() - 1; i < loop.size(); k = i++)
            {
                const Vec2 &a = p[loop[i]], &b = p[loop[k]];
                if ((a.y > q.y) != (b.y > q.y) && q.x < (b.x - a.x) * (q.y - a.y) / (b.y - a.y) + a.x) in = !in;
            }
            return in;
        }

        // Closes the hole that `edges` go around; they turn as the new face does.
        void closeCut(const std::vector<std::pair<Vec3, Vec3>>& edges, const Vec3& normal, const Plane& plane, f32 gap, Soup& out)
        {
            if (edges.size() < 2) return;
            std::unordered_map<Key, std::vector<u32>, KeyHash> from;
            from.reserve(edges.size() * 2);
            for (u32 i = 0; i < edges.size(); ++i) from[keyOf(edges[i].first)].push_back(i);
            std::vector<u8> used(edges.size(), 0);
            std::vector<Vec3> places;
            std::vector<std::vector<u32>> loops, open;
            for (u32 s = 0; s < edges.size(); ++s)
            {
                if (used[s]) continue;
                std::vector<u32> loop;
                u32 at = s;
                bool closed = false;
                for (;;)
                {
                    used[at] = 1;
                    loop.push_back(static_cast<u32>(places.size()));
                    places.push_back(edges[at].first);
                    if (samePlace(edges[at].second, edges[s].first)) { closed = true; break; }
                    const auto next = from.find(keyOf(edges[at].second));
                    u32 to = ~0u;
                    if (next != from.end()) for (const u32 k : next->second) if (!used[k]) { to = k; break; }
                    if (to == ~0u) { loop.push_back(static_cast<u32>(places.size())); places.push_back(edges[at].second); break; }
                    at = to;
                }
                (closed ? loops : open).push_back(std::move(loop));
            }
            // A mesh with holes: ends that lie next to each other are joined.
            while (!open.empty())
            {
                std::vector<u32> l = std::move(open.back());
                open.pop_back();
                for (;;)
                {
                    usize best = open.size();
                    f32 d = (std::min)((places[l.back()] - places[l.front()]).lengthSq(), gap * gap);
                    for (usize i = 0; i < open.size(); ++i) if (const f32 e = (places[l.back()] - places[open[i].front()]).lengthSq(); e < d) { d = e; best = i; }
                    if (best == open.size()) break;
                    l.insert(l.end(), open[best].begin(), open[best].end());
                    open.erase(open.begin() + static_cast<std::ptrdiff_t>(best));
                }
                loops.push_back(std::move(l));
            }

            Vec3 u, v;
            basisOf(normal, u, v);
            AABB box;
            for (const Vec3& p : places) box.expand(p);
            const Vec3 middle = box.center();
            const f32 by = 100.0f / (std::max)((box.max - box.min).length(), 1e-9f);
            std::vector<Vec2> flat(places.size());
            for (usize i = 0; i < places.size(); ++i) flat[i] = { Vec3::dot(places[i] - middle, u) * by, Vec3::dot(places[i] - middle, v) * by };
            const auto areaOf = [&](const std::vector<u32>& l) { f64 a = 0.0; for (usize i = 0, k = l.size() - 1; i < l.size(); k = i++) a += static_cast<f64>(flat[l[k]].x) * flat[l[i]].y - static_cast<f64>(flat[l[i]].x) * flat[l[k]].y; return static_cast<f32>(a * 0.5); };
            std::vector<usize> outside, inside, alone;
            std::vector<f32> area(loops.size());
            for (usize i = 0; i < loops.size(); ++i)
            {
                if (loops[i].size() < 3) continue;
                area[i] = areaOf(loops[i]);
                (area[i] > 0.0f ? outside : inside).push_back(i);
            }
            std::vector<std::vector<std::vector<u32>>> holes(loops.size());
            for (const usize h : inside)
            {
                usize in = loops.size();
                for (const usize o : outside)
                {
                    u32 yes = 0;  // most of its corners: some may lie on the rim
                    for (const u32 c : loops[h]) yes += holds(flat, loops[o], flat[c]);
                    if (yes * 2 > loops[h].size() && (in == loops.size() || area[o] < area[in])) in = o;
                }
                if (in < loops.size()) holes[in].push_back(loops[h]);
                else alone.push_back(h);  // a sliver that rounding turned over: it is closed all the same
            }
            outside.insert(outside.end(), alone.begin(), alone.end());
            for (const usize o : outside)
            {
                std::vector<u32> tris;
                triangulatePolygon(flat, loops[o], std::move(holes[o]), tris);
                for (usize i = 0; i + 2 < tris.size(); i += 3)
                {
                    Tri t;
                    t.cut   = plane.number;
                    t.other = plane.other;
                    for (i32 k = 0; k < 3; ++k) { t.c[k].p = places[tris[i + k]]; t.c[k].n = normal; }
                    if (samePlace(t.c[0].p, t.c[1].p) || samePlace(t.c[1].p, t.c[2].p) || samePlace(t.c[2].p, t.c[0].p)) continue;
                    out.push_back(t);
                }
            }
        }

        // False: nothing was cut off.
        bool clip(Soup& soup, const Plane& plane, f32 gap, Soup& out, std::vector<std::pair<Vec3, Vec3>>& edges)
        {
            out.clear();
            edges.clear();
            bool cut = false;
            for (const Tri& t : soup)
            {
                f32 d[3];
                bool in[3];
                for (i32 k = 0; k < 3; ++k) { d[k] = Vec3::dot(plane.n, t.c[k].p) - plane.d; in[k] = plane.other ? d[k] > 0.0f : d[k] <= 0.0f; }
                const i32 n = in[0] + in[1] + in[2];
                if (n == 3) { out.push_back(t); continue; }
                cut = true;
                if (n == 0) continue;
                Corner c[4];
                i32 count = 0;
                Vec3 leaves{}, enters{};
                for (i32 k = 0; k < 3; ++k)
                {
                    const i32 m = (k + 1) % 3;
                    if (in[k]) c[count++] = t.c[k];
                    if (in[k] == in[m]) continue;
                    const Corner x = between(t.c[k], t.c[m], d[k], d[m]);
                    (in[k] ? leaves : enters) = x.p;
                    c[count++] = x;
                }
                for (i32 k = 2; k < count; ++k)
                {
                    Tri part = t;
                    part.c[0] = c[0]; part.c[1] = c[k - 1]; part.c[2] = c[k];
                    if (!samePlace(c[0].p, c[k - 1].p) && !samePlace(c[k - 1].p, c[k].p) && !samePlace(c[k].p, c[0].p)) out.push_back(part);
                }
                if (!samePlace(leaves, enters)) edges.emplace_back(enters, leaves);  // the new face goes the other way along it
            }
            if (!cut) return false;
            closeCut(edges, plane.other ? plane.n * -1.0f : plane.n, plane, gap, out);
            soup.swap(out);
            return true;
        }

        f32 volumeOf(const Soup& s, Vec3* middle = nullptr)
        {
            if (s.empty()) return 0.0f;
            const Vec3 o = s[0].c[0].p;
            f64 v = 0.0;
            DVec3 m{};
            for (const Tri& t : s)
            {
                const Vec3 a = t.c[0].p - o, b = t.c[1].p - o, c = t.c[2].p - o;
                const f64 w = Vec3::dot(a, Vec3::cross(b, c)) / 6.0;
                v += w;
                m = m + DVec3(a + b + c) * (w * 0.25);
            }
            if (middle)
            {
                AABB box;
                for (const Tri& t : s) for (const Corner& c : t.c) box.expand(c.p);
                *middle = std::abs(v) > 1e-12 ? o + (m * (1.0 / v)).toFloat() : box.center();
                *middle = Vec3::min(Vec3::max(*middle, box.min), box.max);
            }
            return static_cast<f32>(std::abs(v));
        }

        // What does not hang together becomes several.
        std::vector<Soup> split(Soup&& s)
        {
            std::unordered_map<Key, u32, KeyHash> number;
            number.reserve(s.size());
            std::vector<u32> up;
            const auto top = [&](u32 i) { while (up[i] != i) i = up[i] = up[up[i]]; return i; };
            std::vector<u32> first(s.size());
            for (usize i = 0; i < s.size(); ++i)
            {
                u32 c[3];
                for (i32 k = 0; k < 3; ++k)
                {
                    const auto [it, fresh] = number.emplace(keyOf(s[i].c[k].p), static_cast<u32>(up.size()));
                    if (fresh) up.push_back(it->second);
                    c[k] = it->second;
                }
                up[top(c[1])] = top(c[0]);
                up[top(c[2])] = top(c[0]);
                first[i] = c[0];
            }
            std::vector<Soup> out;
            std::unordered_map<u32, usize> of;
            for (usize i = 0; i < s.size(); ++i)
            {
                const auto [it, fresh] = of.emplace(top(first[i]), out.size());
                if (fresh) out.emplace_back();
                out[it->second].push_back(s[i]);
            }
            return out;
        }

        f32 noise(const Vec3& p)  // -1 .. 1
        {
            const auto at = [](i32 x, i32 y, i32 z) {
                u32 h = static_cast<u32>(x) * 0x8DA6B343u ^ static_cast<u32>(y) * 0xD8163841u ^ static_cast<u32>(z) * 0xCB1AB31Fu;
                h = (h ^ (h >> 13)) * 0x5BD1E995u;
                return static_cast<f32>((h ^ (h >> 15)) & 0xFFFFu) / 32767.5f - 1.0f; };
            const i32 x = static_cast<i32>(std::floor(p.x)), y = static_cast<i32>(std::floor(p.y)), z = static_cast<i32>(std::floor(p.z));
            const auto ease = [](f32 t) { return t * t * (3.0f - 2.0f * t); };
            const f32 a = ease(p.x - static_cast<f32>(x)), b = ease(p.y - static_cast<f32>(y)), c = ease(p.z - static_cast<f32>(z));
            const auto mix = [](f32 u, f32 v, f32 t) { return u + (v - u) * t; };
            const auto sheet = [&](i32 k) { return mix(mix(at(x, y, k), at(x + 1, y, k), a), mix(at(x, y + 1, k), at(x + 1, y + 1, k), a), b); };
            return mix(sheet(z), sheet(z + 1), c);
        }

        // Makes one new face uneven. Its rim stays where it is; the other side of the cut bends the same way.
        void roughen(std::vector<Tri>& face, const Vec3& bend, f32 amount, f32 size)
        {
            f32 longest = 0.0f;
            for (const Tri& t : face) for (i32 k = 0; k < 3; ++k) longest = (std::max)(longest, (t.c[k].p - t.c[(k + 1) % 3].p).length());
            u32 steps = 0;
            for (f32 l = longest; l > size * 0.3f && steps < 3 && face.size() << (2 * steps) < 600; l *= 0.5f) ++steps;
            for (u32 s = 0; s < steps; ++s)
            {
                std::vector<Tri> finer;
                finer.reserve(face.size() * 4);
                for (const Tri& t : face)
                {
                    Corner m[3];
                    for (i32 k = 0; k < 3; ++k) m[k] = between(t.c[k], t.c[(k + 1) % 3], -1.0f, 1.0f);
                    const auto add = [&](const Corner& a, const Corner& b, const Corner& c) { Tri n = t; n.c[0] = a; n.c[1] = b; n.c[2] = c; finer.push_back(n); };
                    add(t.c[0], m[0], m[2]); add(m[0], t.c[1], m[1]); add(m[2], m[1], t.c[2]); add(m[0], m[1], m[2]);
                }
                face = std::move(finer);
            }
            std::unordered_map<Key, u32, KeyHash> number;
            std::vector<Vec3> places;
            std::vector<std::array<u32, 3>> tris(face.size());
            std::unordered_map<u64, i32> uses;
            for (usize i = 0; i < face.size(); ++i)
            {
                for (i32 k = 0; k < 3; ++k)
                {
                    const auto [it, fresh] = number.emplace(keyOf(face[i].c[k].p), static_cast<u32>(places.size()));
                    if (fresh) places.push_back(face[i].c[k].p);
                    tris[i][k] = it->second;
                }
                for (i32 k = 0; k < 3; ++k) { const u32 a = tris[i][k], b = tris[i][(k + 1) % 3]; ++uses[(static_cast<u64>((std::min)(a, b)) << 32) | (std::max)(a, b)]; }
            }
            std::vector<u8> rim(places.size(), 0);
            std::vector<std::pair<Vec3, Vec3>> rims;
            for (const auto& [e, n] : uses) if (n == 1) { rim[e >> 32] = rim[static_cast<u32>(e)] = 1; rims.emplace_back(places[e >> 32], places[static_cast<u32>(e)]); }
            std::vector<Vec3> moved = places, normal(places.size());
            for (usize i = 0; i < places.size(); ++i)
            {
                if (rim[i]) continue;
                f32 near_ = 1e30f;
                for (const auto& [a, b] : rims)
                {
                    const Vec3 ab = b - a;
                    const f32 t = std::clamp(Vec3::dot(places[i] - a, ab) / (std::max)(ab.lengthSq(), 1e-12f), 0.0f, 1.0f);
                    near_ = (std::min)(near_, (places[i] - a - ab * t).lengthSq());
                }
                const f32 share = (std::min)(std::sqrt(near_) / (size * 0.25f), 1.0f);
                const Vec3 at = places[i] * (2.2f / size);
                moved[i] = places[i] + bend * ((noise(at) + noise(at * 2.7f + Vec3{ 7.3f, 1.9f, 4.1f }) * 0.5f) * amount * size * 0.22f * share);
            }
            for (const auto& t : tris)
            {
                const Vec3 n = Vec3::cross(moved[t[1]] - moved[t[0]], moved[t[2]] - moved[t[0]]);
                for (const u32 k : t) normal[k] += n;
            }
            for (usize i = 0; i < face.size(); ++i)
                for (i32 k = 0; k < 3; ++k)
                {
                    face[i].c[k].p = moved[tris[i][k]];
                    if (normal[tris[i][k]].lengthSq() > 1e-20f) face[i].c[k].n = normal[tris[i][k]].normalized();
                }
        }

        struct VertexHash { usize operator()(const Vertex& v) const noexcept { return static_cast<usize>(content::hashBytes(&v, sizeof(v))); } };
        struct VertexSame { bool operator()(const Vertex& a, const Vertex& b) const noexcept { return std::memcmp(&a, &b, sizeof(Vertex)) == 0; } };
        void addTo(MeshData& mesh, std::unordered_map<Vertex, u32, VertexHash, VertexSame>& have, const Tri& t, const Vec3& middle)
        {
            for (const Corner& c : t.c)
            {
                Vertex v{};
                v.position = c.p - middle;
                v.normal   = c.n;
                v.tangent  = c.t;
                v.uv       = c.uv;
                const auto [it, fresh] = have.emplace(v, static_cast<u32>(mesh.vertices.size()));
                if (fresh) mesh.vertices.push_back(v);
                mesh.indices.push_back(it->second);
            }
        }
    }

    Fracture fracture(std::span<const Vertex> vertices, std::span<const u32> indices, const FractureSettings& how)
    {
        const auto began = std::chrono::steady_clock::now();
        Fracture out;
        if (indices.size() < 12 || vertices.size() < 4) return out;
        const Vec3 scale{ how.scale.x == 0.0f ? 1e-3f : how.scale.x, how.scale.y == 0.0f ? 1e-3f : how.scale.y, how.scale.z == 0.0f ? 1e-3f : how.scale.z };
        AABB box;
        for (const u32 i : indices) box.expand(vertices[i].position * scale);
        const Vec3 wide = box.max - box.min;
        const f32 diagonal = wide.length();
        if (!(diagonal > 1e-5f)) return out;

        // Corners that are meant to be one get the same place.
        const f32 grid = std::exp2(std::ceil(std::log2(diagonal * 2e-6f)));
        const auto snap = [&](f32 v) { return std::round(v / grid) * grid; };
        const bool mirrored = scale.x * scale.y * scale.z < 0.0f;
        Soup solid;
        solid.reserve(indices.size() / 3);
        for (usize i = 0; i + 2 < indices.size(); i += 3)
        {
            Tri t;
            for (i32 k = 0; k < 3; ++k)
            {
                const Vertex& v = vertices[indices[i + (mirrored && k ? 3 - k : k)]];
                const Vec3 p = v.position * scale;
                t.c[k].p  = { snap(p.x), snap(p.y), snap(p.z) };
                t.c[k].n  = Vec3{ v.normal.x / scale.x, v.normal.y / scale.y, v.normal.z / scale.z }.normalized();
                const Vec3 along = (Vec3{ v.tangent.x, v.tangent.y, v.tangent.z } * scale).normalized();
                t.c[k].t  = Vec4(along, mirrored ? -v.tangent.w : v.tangent.w);
                t.c[k].uv = v.uv;
            }
            if (!samePlace(t.c[0].p, t.c[1].p) && !samePlace(t.c[1].p, t.c[2].p) && !samePlace(t.c[2].p, t.c[0].p)) solid.push_back(t);
        }
        if (solid.size() < 4) return out;
        out.bounds = box;
        out.volume = volumeOf(solid);
        const f32 gap = diagonal * 0.05f;
        const u32 wanted = std::clamp(how.pieces, 2u, 1024u);
        std::minstd_rand random(how.seed * 7919u + 13u);
        const auto chance = [&] { return static_cast<f32>(random() % 1000003u) / 1000003.0f; };

        std::vector<Soup> cells;
        Soup scratch;
        std::vector<std::pair<Vec3, Vec3>> edges;
        if (how.pattern == BreakPattern::Bricks)
        {
            // Thin side: the thickness of the wall. Of the other two the upper one carries the rows.
            i32 thin = 0;
            for (i32 i = 1; i < 3; ++i) if (wide[i] < wide[thin]) thin = i;
            const i32 up = thin == 1 ? 2 : 1, along = 3 - thin - up;
            f32 high = std::sqrt((std::max)(wide[up] * wide[along], 1e-9f) / (2.0f * static_cast<f32>(wanted)));
            if (wide[thin] > high * 3.0f) high = std::cbrt(wide[0] * wide[1] * wide[2] / (4.0f * static_cast<f32>(wanted)));  // several layers
            const i32 rows = (std::max)(1, static_cast<i32>(std::lround(wide[up] / high))), deep = (std::max)(1, static_cast<i32>(std::lround(wide[thin] / (high * 2.0f))));
            const f32 h = wide[up] / static_cast<f32>(rows);
            const i32 columns = (std::max)(rows * deep < 2 ? 2 : 1, static_cast<i32>(std::lround(wide[along] / (high * 2.0f))));
            const f32 w = wide[along] / static_cast<f32>(columns), d = wide[thin] / static_cast<f32>(deep);
            const auto axis = [](i32 a) { Vec3 v{}; v[a] = 1.0f; return v; };
            for (i32 z = 0; z < deep; ++z)
                for (i32 y = 0; y < rows; ++y)
                {
                    const f32 shift = (y + z) % 2 ? 0.5f : 0.0f;
                    for (i32 x = 0; x < columns + (shift > 0 ? 1 : 0); ++x)
                    {
                        Soup s = solid;
                        const auto cut = [&](i32 a, f32 at, i32 number, bool other) { if (!s.empty()) (void)clip(s, { axis(a), at, number, other }, gap, scratch, edges); };
                        const f32 left = static_cast<f32>(x) - shift;
                        if (left > 0.01f) cut(along, box.min[along] + w * left, 1 + static_cast<i32>(left * 2.0f + 0.5f), true);
                        if (left + 1.0f < static_cast<f32>(columns) - 0.01f) cut(along, box.min[along] + w * (left + 1.0f), 1 + static_cast<i32>(left * 2.0f + 2.5f), false);
                        if (y > 0) cut(up, box.min[up] + h * static_cast<f32>(y), 100000 + y, true);
                        if (y + 1 < rows) cut(up, box.min[up] + h * static_cast<f32>(y + 1), 100001 + y, false);
                        if (z > 0) cut(thin, box.min[thin] + d * static_cast<f32>(z), 200000 + z, true);
                        if (z + 1 < deep) cut(thin, box.min[thin] + d * static_cast<f32>(z + 1), 200001 + z, false);
                        if (!s.empty()) cells.push_back(std::move(s));
                    }
                }
        }
        else
        {
            Vec3 squeeze{ 1, 1, 1 };
            if (how.pattern == BreakPattern::Splinters)
            {
                i32 far_ = 0;
                for (i32 i = 1; i < 3; ++i) if (wide[i] > wide[far_]) far_ = i;
                squeeze[far_] = 0.12f;
            }
            const auto apart = [&](const Vec3& a, const Vec3& b) { return ((a - b) * squeeze).lengthSq(); };
            const auto within = [&](const Vec3& p) {  // how often a ray along x leaves the solid
                i32 n = 0;
                for (const Tri& t : solid)
                {
                    const Vec3 &a = t.c[0].p, &b = t.c[1].p, &c = t.c[2].p;
                    const auto side = [&](const Vec3& u, const Vec3& v) { return (v.y - u.y) * (p.z - u.z) - (v.z - u.z) * (p.y - u.y); };
                    const f32 s0 = side(a, b), s1 = side(b, c), s2 = side(c, a);
                    if (!((s0 > 0 && s1 > 0 && s2 > 0) || (s0 < 0 && s1 < 0 && s2 < 0))) continue;
                    const f32 sum = s0 + s1 + s2;
                    if ((c.x * s0 + a.x * s1 + b.x * s2) / sum > p.x) ++n;
                }
                return n % 2 == 1; };
            std::vector<Vec3> sites;
            u32 misses = 0;
            const u32 tries = solid.size() > 4000 ? 3u : 8u;  // of these places the one that is furthest from the others
            while (sites.size() < wanted)
            {
                Vec3 best{};
                f32 far_ = -1.0f;
                for (u32 k = 0; k < tries;)
                {
                    const Vec3 p = box.min + wide * Vec3{ chance(), chance(), chance() };
                    if (misses < wanted * 60 && !within(p)) { ++misses; continue; }
                    ++k;
                    f32 near_ = 1e30f;
                    for (const Vec3& s : sites) near_ = (std::min)(near_, apart(p, s));
                    if (near_ > far_) { far_ = near_; best = p; }
                }
                sites.push_back(best);
            }
            std::vector<u32> order(sites.size());
            for (u32 i = 0; i < sites.size(); ++i)
            {
                for (u32 k = 0; k < sites.size(); ++k) order[k] = k;
                std::sort(order.begin(), order.end(), [&](u32 a, u32 b) { return apart(sites[a], sites[i]) < apart(sites[b], sites[i]); });
                Soup s = solid;
                f32 reach = 1e30f;
                for (const u32 k : order)
                {
                    if (k == i) continue;
                    if (apart(sites[k], sites[i]) > reach * 4.0f) break;  // the plane in the middle meets nothing any more
                    const u32 a = (std::min)(i, k), b = (std::max)(i, k);
                    const Vec3 sa = sites[a] * squeeze, sb = sites[b] * squeeze, n = (sb - sa) * squeeze;
                    const f32 l = n.length();
                    if (l < 1e-12f) continue;
                    if (!clip(s, { n / l, (sb.lengthSq() - sa.lengthSq()) * 0.5f / l, static_cast<i32>(a * sites.size() + b + 1), i == b }, gap, scratch, edges)) continue;
                    if (s.empty()) break;
                    reach = 0.0f;
                    for (const Tri& t : s) for (const Corner& c : t.c) reach = (std::max)(reach, apart(c.p, sites[i]));
                }
                if (!s.empty()) cells.push_back(std::move(s));
            }
        }

        // Pieces, and what is too small to be one.
        std::vector<Soup> parts;
        for (Soup& c : cells) for (Soup& p : split(std::move(c))) parts.push_back(std::move(p));
        if (parts.empty()) return out;
        std::vector<f32> volume(parts.size());
        for (usize i = 0; i < parts.size(); ++i) volume[i] = volumeOf(parts[i]);

        struct Shared { f32 area{ 0 }; Vec3 sum{}; };
        std::map<std::pair<u32, u32>, Shared> touch;
        {
            struct Face { u32 part; const Tri* t; AABB box; };
            std::map<i32, std::array<std::vector<Face>, 2>> planes;
            for (u32 i = 0; i < parts.size(); ++i)
                for (const Tri& t : parts[i])
                {
                    if (!t.cut) continue;
                    Face f{ i, &t, {} };
                    for (const Corner& c : t.c) f.box.expand(c.p);
                    f.box.min = f.box.min - Vec3{ 1, 1, 1 } * (grid * 4.0f);
                    f.box.max = f.box.max + Vec3{ 1, 1, 1 } * (grid * 4.0f);
                    planes[t.cut][t.other].push_back(f);
                }
            for (const auto& [number, sides] : planes)
                for (const Face& f : sides[0])
                {
                    const Vec3 &a = f.t->c[0].p, &b = f.t->c[1].p, &c = f.t->c[2].p;
                    const f32 area = Vec3::cross(b - a, c - a).length() * 0.5f;
                    constexpr i32 kCut = 4;
                    for (i32 u = 0; u < kCut; ++u)  // the middles of 16 equal triangles
                        for (i32 v = 0; v < 2 * (kCut - u) - 1; ++v)
                        {
                            const f32 x = (static_cast<f32>(u) + (v % 2 ? 2.0f : 1.0f) / 3.0f) / kCut, y = (static_cast<f32>(v / 2) + (v % 2 ? 2.0f : 1.0f) / 3.0f) / kCut;
                            const Vec3 p = a + (b - a) * x + (c - a) * y;
                            for (const Face& g : sides[1])
                            {
                                if (p.x < g.box.min.x || p.x > g.box.max.x || p.y < g.box.min.y || p.y > g.box.max.y || p.z < g.box.min.z || p.z > g.box.max.z) continue;
                                const Vec3 &ga = g.t->c[0].p, &gb = g.t->c[1].p, &gc = g.t->c[2].p, n = g.t->c[0].n;
                                const f32 off = -grid;
                                if (Vec3::dot(Vec3::cross(gb - ga, p - ga), n) < off * (gb - ga).length() || Vec3::dot(Vec3::cross(gc - gb, p - gb), n) < off * (gc - gb).length() || Vec3::dot(Vec3::cross(ga - gc, p - gc), n) < off * (ga - gc).length()) continue;
                                Shared& s = touch[{ (std::min)(f.part, g.part), (std::max)(f.part, g.part) }];
                                s.area += area / (kCut * kCut);
                                s.sum += p * (area / (kCut * kCut));
                                break;
                            }
                        }
                }
        }
        const f32 tiny = out.volume / static_cast<f32>(parts.size()) * 0.04f;
        std::vector<u32> to(parts.size());
        for (u32 i = 0; i < to.size(); ++i) to[i] = i;
        const auto top = [&](u32 i) { while (to[i] != i) i = to[i]; return i; };
        for (u32 i = 0; i < parts.size(); ++i)
        {
            if (volume[i] >= tiny) continue;
            u32 best = ~0u;
            f32 most = 0.0f;
            for (const auto& [k, s] : touch) if ((k.first == i || k.second == i) && s.area > most) if (const u32 o = top(k.first == i ? k.second : k.first); o != i) { most = s.area; best = o; }
            if (best != ~0u) to[i] = best;
        }
        std::vector<u32> number(parts.size(), ~0u);
        u32 count = 0;
        for (u32 i = 0; i < parts.size(); ++i) if (to[i] == i) number[i] = count++;
        std::vector<Soup> whole(count);
        for (u32 i = 0; i < parts.size(); ++i) { Soup& w = whole[number[top(i)]]; w.insert(w.end(), parts[i].begin(), parts[i].end()); }
        std::map<std::pair<u32, u32>, Shared> joined;
        for (const auto& [k, s] : touch)
        {
            const u32 a = number[top(k.first)], b = number[top(k.second)];
            if (a == b) continue;
            Shared& j = joined[{ (std::min)(a, b), (std::max)(a, b) }];
            j.area += s.area;
            j.sum += s.sum;
        }
        for (const auto& [k, s] : joined) if (s.area > 0.0f) out.bonds.push_back({ k.first, k.second, s.area, s.sum / s.area });
        out.size = std::cbrt(out.volume / static_cast<f32>(count));

        // Meshes.
        const f32 tile = (std::max)(how.tile, 1e-3f);
        const Vec3 half = wide * 0.5f;
        const f32 grain = (std::min)(out.size, 2.0f * (std::min)({ half.x, half.y, half.z }) * 1.5f);
        for (Soup& s : whole)
        {
            FracturePiece piece;
            piece.volume = volumeOf(s, &piece.middle);
            for (const Tri& t : s) for (const Corner& c : t.c) piece.bounds.expand(c.p);
            std::unordered_map<Vertex, u32, VertexHash, VertexSame> have, haveInside;
            std::map<std::pair<Key, Key>, std::pair<i32, std::pair<Vec3, Vec3>>, decltype([](const std::pair<Key, Key>& a, const std::pair<Key, Key>& b) {
                const auto t = [](const std::pair<Key, Key>& k) { return std::array<u32, 6>{ k.first.x, k.first.y, k.first.z, k.second.x, k.second.y, k.second.z }; };
                return t(a) < t(b); })> rim;
            std::map<std::pair<i32, bool>, std::vector<Tri>> faces;
            for (const Tri& t : s)
            {
                if (t.cut) { faces[{ t.cut, t.other }].push_back(t); continue; }
                addTo(piece.skin, have, t, piece.middle);
                for (i32 k = 0; k < 3; ++k)
                {
                    const Vec3 &a = t.c[k].p, &b = t.c[(k + 1) % 3].p;
                    const Key ka = keyOf(a), kb = keyOf(b);
                    const bool turn = std::array{ ka.x, ka.y, ka.z } > std::array{ kb.x, kb.y, kb.z };
                    auto& e = rim[turn ? std::pair{ kb, ka } : std::pair{ ka, kb }];
                    ++e.first;
                    e.second = { a, b };
                }
            }
            for (const auto& [k, e] : rim) if (e.first == 1) out.lines.push_back(e.second);
            for (auto& [k, face] : faces)
            {
                const Vec3 n = face[0].c[0].n;
                if (how.rough > 0.0f) roughen(face, k.second ? n * -1.0f : n, how.rough, grain);
                Vec3 u, v;
                basisOf(n, u, v);
                for (Tri& t : face)
                {
                    for (Corner& c : t.c)
                    {
                        c.uv = { Vec3::dot(c.p, u) / tile, Vec3::dot(c.p, v) / tile };
                        const Vec3 along = (u - c.n * Vec3::dot(u, c.n)).normalized();
                        c.t = Vec4(along, Vec3::dot(Vec3::cross(c.n, along), v) < 0.0f ? -1.0f : 1.0f);
                    }
                    if (how.apart) addTo(piece.inside, haveInside, t, piece.middle);
                    else addTo(piece.skin, have, t, piece.middle);
                }
            }
            if (piece.skin.indices.empty()) { std::swap(piece.skin, piece.inside); piece.deep = true; }
            // Corners without a triangle: hulls and bounds are made of all corners of the skin, and the skin alone may be flat.
            else for (const Vertex& v : piece.inside.vertices) piece.skin.vertices.push_back(v);
            out.pieces.push_back(std::move(piece));
        }
        out.milliseconds = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - began).count();
        return out;
    }
}
