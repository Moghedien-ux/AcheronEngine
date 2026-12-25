#include <Acheron/Physics/CollisionShapes.h>
#include <Acheron/Content/AssetDatabase.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>
#include <numeric>
#include <unordered_map>

namespace acheron::physics
{
    namespace
    {
        AABB joined(const AABB& a, const AABB& b) { return { Vec3::min(a.min, b.min), Vec3::max(a.max, b.max) }; }
        f32 surface(const AABB& b) { const Vec3 d = b.max - b.min; return d.x * d.y + d.y * d.z + d.z * d.x; }
    }

    // =====================================================================================
    // Tree: split where surface times number is least (Wald 2007, "On fast construction of SAH-based bounding volume hierarchies")
    // =====================================================================================
    void BoxTree::build(std::span<const AABB> boxes)
    {
        m_nodes.clear();
        m_items.resize(boxes.size());
        std::iota(m_items.begin(), m_items.end(), 0u);
        if (boxes.empty()) return;
        m_nodes.reserve(boxes.size());
        struct Part { u32 node, first, count; };
        std::vector<Part> open;
        m_nodes.push_back({});
        open.push_back({ 0, 0, static_cast<u32>(boxes.size()) });
        constexpr u32 kBins = 12, kLeaf = 2;
        while (!open.empty())
        {
            const Part p = open.back();
            open.pop_back();
            AABB all{ Vec3(1e30f), Vec3(-1e30f) }, middles = all;
            for (u32 i = p.first; i < p.first + p.count; ++i)
            {
                const AABB& b = boxes[m_items[i]];
                all = joined(all, b);
                const Vec3 c = b.min + b.max;
                middles = joined(middles, { c, c });
            }
            m_nodes[p.node].low  = all.min;
            m_nodes[p.node].high = all.max;
            const Vec3 spread = middles.max - middles.min;
            const i32 axis = spread.x >= spread.y && spread.x >= spread.z ? 0 : (spread.y >= spread.z ? 1 : 2);
            if (p.count <= kLeaf || spread[axis] < 1e-9f)
            {
                if (p.count <= 64) { m_nodes[p.node].first = p.first; m_nodes[p.node].count = p.count; continue; }
            }
            u32 half = p.count / 2;
            if (spread[axis] >= 1e-9f)
            {
                struct Bin { AABB box{ Vec3(1e30f), Vec3(-1e30f) }; u32 count{ 0 }; } bins[kBins];
                const f32 per = static_cast<f32>(kBins) * 0.9999f / spread[axis];
                const auto binOf = [&](u32 item) { return (std::min)(static_cast<u32>((boxes[item].min[axis] + boxes[item].max[axis] - middles.min[axis]) * per), kBins - 1); };
                for (u32 i = p.first; i < p.first + p.count; ++i) { Bin& b = bins[binOf(m_items[i])]; b.box = joined(b.box, boxes[m_items[i]]); ++b.count; }
                f32 right[kBins]{};
                AABB sum{ Vec3(1e30f), Vec3(-1e30f) };
                u32 n = 0;
                for (u32 i = kBins; i-- > 1;) { sum = joined(sum, bins[i].box); n += bins[i].count; right[i] = n ? surface(sum) * static_cast<f32>(n) : 0.0f; }
                sum = { Vec3(1e30f), Vec3(-1e30f) };
                n = 0;
                f32 least = 1e37f;
                u32 split = 1;
                for (u32 i = 0; i + 1 < kBins; ++i)
                {
                    sum = joined(sum, bins[i].box);
                    n += bins[i].count;
                    if (n == 0 || n == p.count) continue;
                    if (const f32 cost = surface(sum) * static_cast<f32>(n) + right[i + 1]; cost < least) { least = cost; split = i + 1; }
                }
                const auto at = std::partition(m_items.begin() + p.first, m_items.begin() + p.first + p.count, [&](u32 item) { return binOf(item) < split; });
                half = static_cast<u32>(at - m_items.begin()) - p.first;
                if (half == 0 || half == p.count) half = p.count / 2;
            }
            const u32 child = static_cast<u32>(m_nodes.size());
            m_nodes[p.node].first = child;
            m_nodes[p.node].count = 0;
            m_nodes.push_back({});
            m_nodes.push_back({});
            open.push_back({ child, p.first, half });
            open.push_back({ child + 1, p.first + half, p.count - half });
        }
    }

    void BoxTree::refit(std::span<const AABB> boxes)
    {
        for (usize i = m_nodes.size(); i-- > 0;)
        {
            Node& n = m_nodes[i];
            AABB b{ Vec3(1e30f), Vec3(-1e30f) };
            if (n.count) for (u32 k = 0; k < n.count; ++k) b = joined(b, boxes[m_items[n.first + k]]);
            else b = { Vec3::min(m_nodes[n.first].low, m_nodes[n.first + 1].low), Vec3::max(m_nodes[n.first].high, m_nodes[n.first + 1].high) };
            n.low  = b.min;
            n.high = b.max;
        }
    }

    // =====================================================================================
    // Hull: points are added one after another, the one that stands out most first (after Barber et al. 1996, "The quickhull algorithm").
    // Stopping early leaves a hull of the points that matter most.
    // =====================================================================================
    namespace
    {
        struct Tri { std::array<u32, 3> p{}; DVec3 n{}; f64 d{ 0 }; std::vector<u32> outside; u32 farthest{ 0 }; f64 far_{ 0 }; bool alive{ true }; };

        DVec3 crossD(const DVec3& a, const DVec3& b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
        f64 dotD(const DVec3& a, const DVec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

        std::shared_ptr<ConvexHull> finish(std::shared_ptr<ConvexHull> h)
        {
            // Edges from the loops
            std::unordered_map<u32, u32> open;
            h->edges.clear();
            for (u32 f = 0; f < h->faces.size(); ++f)
                for (u32 i = 0; i < h->faces[f].count; ++i)
                {
                    const u16 a = h->loops[h->faces[f].first + i], b = h->loops[h->faces[f].first + (i + 1) % h->faces[f].count];
                    if (const auto it = open.find(static_cast<u32>(b) << 16 | a); it != open.end()) h->edges.push_back({ b, a, static_cast<u16>(it->second), static_cast<u16>(f) });
                    else open.emplace(static_cast<u32>(a) << 16 | b, f);
                }
            // Mass: tetrahedra from a point inside
            DVec3 o{};
            h->bounds = { Vec3(1e30f), Vec3(-1e30f) };
            for (const Vec3& p : h->points) { o += DVec3(p); h->bounds.min = Vec3::min(h->bounds.min, p); h->bounds.max = Vec3::max(h->bounds.max, p); }
            o = o / static_cast<f64>(h->points.size());
            f64 volume = 0.0, second[6]{};
            DVec3 first{};
            for (const ConvexHull::Face& f : h->faces)
                for (u32 i = 1; i + 1 < f.count; ++i)
                {
                    const DVec3 a = DVec3(h->points[h->loops[f.first]]) - o, b = DVec3(h->points[h->loops[f.first + i]]) - o, c = DVec3(h->points[h->loops[f.first + i + 1]]) - o;
                    const f64 v = dotD(a, crossD(b, c)) / 6.0;
                    volume += v;
                    first += (a + b + c) * (v / 4.0);
                    const DVec3 s = a + b + c;
                    const auto part = [&](i32 x, i32 y) { return v / 20.0 * (a[x] * a[y] + b[x] * b[y] + c[x] * c[y] + s[x] * s[y]); };
                    second[0] += part(0, 0); second[1] += part(1, 1); second[2] += part(2, 2);
                    second[3] += part(0, 1); second[4] += part(0, 2); second[5] += part(1, 2);
                }
            volume = (std::max)(volume, 1e-12);
            const DVec3 m = first / volume;
            for (i32 i = 0; i < 6; ++i)
            {
                static constexpr i32 kA[6]{ 0, 1, 2, 0, 0, 1 }, kB[6]{ 0, 1, 2, 1, 2, 2 };
                second[i] = second[i] / volume - m[kA[i]] * m[kB[i]];
            }
            h->center = (o + m).toFloat();
            h->volume = static_cast<f32>(volume);
            h->inertia[0] = static_cast<f32>(second[1] + second[2]);
            h->inertia[1] = static_cast<f32>(second[0] + second[2]);
            h->inertia[2] = static_cast<f32>(second[0] + second[1]);
            h->inertia[3] = static_cast<f32>(-second[3]);
            h->inertia[4] = static_cast<f32>(-second[4]);
            h->inertia[5] = static_cast<f32>(-second[5]);
            return h;
        }

        std::shared_ptr<ConvexHull> boxHull(AABB b)
        {
            for (i32 i = 0; i < 3; ++i)
                if (b.max[i] - b.min[i] < 0.01f) { const f32 m = (b.min[i] + b.max[i]) * 0.5f; b.min[i] = m - 0.005f; b.max[i] = m + 0.005f; }
            auto h = std::make_shared<ConvexHull>();
            for (u32 i = 0; i < 8; ++i) h->points.push_back({ (i & 1) ? b.max.x : b.min.x, (i & 2) ? b.max.y : b.min.y, (i & 4) ? b.max.z : b.min.z });
            static constexpr u16 kLoops[6][4]{ { 1, 3, 7, 5 }, { 0, 4, 6, 2 }, { 2, 6, 7, 3 }, { 0, 1, 5, 4 }, { 4, 5, 7, 6 }, { 0, 2, 3, 1 } };
            for (u32 f = 0; f < 6; ++f)
            {
                Vec3 n{};
                n[static_cast<i32>(f / 2)] = (f & 1) ? -1.0f : 1.0f;
                h->faces.push_back({ n, Vec3::dot(n, h->points[kLoops[f][0]]), static_cast<u16>(f * 4), 4 });
                h->loops.insert(h->loops.end(), std::begin(kLoops[f]), std::end(kLoops[f]));
            }
            return finish(std::move(h));
        }
    }

    std::shared_ptr<const ConvexHull> buildConvexHull(std::span<const Vec3> points, u32 most)
    {
        most = std::clamp(most, 4u, 64u);
        AABB box{ Vec3(1e30f), Vec3(-1e30f) };
        for (const Vec3& p : points) if (std::isfinite(p.x + p.y + p.z)) { box.min = Vec3::min(box.min, p); box.max = Vec3::max(box.max, p); }
        if (points.empty() || box.min.x > box.max.x) return boxHull({ Vec3(-0.5f), Vec3(0.5f) });
        const f64 size = (box.max - box.min).length(), eps = (std::max)(size * 2e-5, 1e-7);

        // Four points that span a body
        const auto at = [&](u32 i) { return DVec3(points[i]); };
        const auto farthest = [&](auto&& measure) {
            u32 best = 0;
            f64 most_ = -1.0;
            for (u32 i = 0; i < points.size(); ++i) if (const f64 d = measure(at(i)); std::isfinite(d) && d > most_) { most_ = d; best = i; }
            return std::pair{ best, most_ };
        };
        const u32 a = farthest([&](const DVec3& p) { return p.x - box.min.x + 1e-3 * (p.y - box.min.y) + 1e-6 * (p.z - box.min.z); }).first;
        const auto [b, ab] = farthest([&](const DVec3& p) { return (p - at(a)).length(); });
        const DVec3 dir = (at(b) - at(a)) / (std::max)(ab, 1e-30);
        const auto [c, ac] = farthest([&](const DVec3& p) { return crossD(p - at(a), dir).length(); });
        DVec3 n = crossD(at(b) - at(a), at(c) - at(a));
        n = n / (std::max)(n.length(), 1e-30);
        const auto [d, ad] = farthest([&](const DVec3& p) { return std::abs(dotD(p - at(a), n)); });
        if (ab < eps * 4 || ac < (std::max)(eps * 4, 5e-4) || ad < (std::max)(eps * 4, 5e-4)) return boxHull(box);  // thinner than a millimetre

        std::vector<Tri> tris;
        const DVec3 inside = (at(a) + at(b) + at(c) + at(d)) * 0.25;
        const auto add = [&](u32 x, u32 y, u32 z) {
            Tri t;
            t.p = { x, y, z };
            t.n = crossD(at(y) - at(x), at(z) - at(x));
            const f64 l = t.n.length();
            t.n = l > 1e-30 ? t.n / l : DVec3{ 0, 1, 0 };
            t.d = dotD(t.n, at(x));
            if (dotD(t.n, inside) > t.d) { std::swap(t.p[1], t.p[2]); t.n = -t.n; t.d = -t.d; }
            tris.push_back(std::move(t));
            return static_cast<u32>(tris.size() - 1);
        };
        const auto give = [&](u32 point, u32 firstTri) {  // to the face it is farthest in front of
            f64 best = eps;
            u32 to = ~0u;
            for (u32 t = firstTri; t < tris.size(); ++t)
                if (tris[t].alive) if (const f64 dist = dotD(tris[t].n, at(point)) - tris[t].d; dist > best) { best = dist; to = t; }
            if (to == ~0u) return;
            tris[to].outside.push_back(point);
            if (best > tris[to].far_) { tris[to].far_ = best; tris[to].farthest = point; }
        };
        add(a, b, c); add(a, b, d); add(a, c, d); add(b, c, d);
        for (u32 i = 0; i < points.size(); ++i) if (std::isfinite(points[i].x + points[i].y + points[i].z)) give(i, 0);

        std::vector<std::pair<u32, u32>> rim;
        std::vector<u32> homeless;
        for (u32 used = 4; used < most; ++used)
        {
            u32 pick = ~0u;
            f64 best = eps;
            for (u32 t = 0; t < tris.size(); ++t) if (tris[t].alive && tris[t].far_ > best) { best = tris[t].far_; pick = t; }
            if (pick == ~0u) break;
            const u32 p = tris[pick].farthest;
            rim.clear();
            homeless.clear();
            // Everything the point sees goes away. With points in one plane, rounding can make islands: then the rim is no ring and the point is left out.
            std::vector<u32> seen;
            for (u32 t = 0; t < tris.size(); ++t) if (tris[t].alive && dotD(tris[t].n, at(p)) - tris[t].d > eps * 0.1) seen.push_back(t);
            for (const u32 t : seen)
                for (u32 i = 0; i < 3; ++i)
                {
                    const std::pair<u32, u32> e{ tris[t].p[i], tris[t].p[(i + 1) % 3] };
                    if (const auto twin = std::find(rim.begin(), rim.end(), std::pair{ e.second, e.first }); twin != rim.end()) rim.erase(twin);
                    else rim.push_back(e);
                }
            bool ring = rim.size() >= 3;
            if (ring)
            {
                u32 at_ = rim[0].second, steps = 1;
                while (at_ != rim[0].first && steps <= rim.size())
                {
                    const auto next = std::find_if(rim.begin(), rim.end(), [&](const auto& e) { return e.first == at_; });
                    if (next == rim.end()) break;
                    at_ = next->second;
                    ++steps;
                }
                ring = at_ == rim[0].first && steps == rim.size();
            }
            if (!ring)
            {
                std::erase(tris[pick].outside, p);
                tris[pick].far_ = 0;
                for (const u32 q : tris[pick].outside) if (const f64 dist = dotD(tris[pick].n, at(q)) - tris[pick].d; dist > tris[pick].far_) { tris[pick].far_ = dist; tris[pick].farthest = q; }
                continue;
            }
            for (const u32 t : seen) { tris[t].alive = false; homeless.insert(homeless.end(), tris[t].outside.begin(), tris[t].outside.end()); std::vector<u32>().swap(tris[t].outside); }
            const u32 fresh = static_cast<u32>(tris.size());
            for (const auto& [x, y] : rim) add(x, y, p);
            for (const u32 q : homeless) if (q != p) give(q, fresh);
        }
        std::erase_if(tris, [](const Tri& t) { return !t.alive; });

        // Triangles in one plane become one face
        auto h = std::make_shared<ConvexHull>();
        std::unordered_map<u32, u16> names;
        const auto nameOf = [&](u32 i) {
            const auto [it, added] = names.try_emplace(i, static_cast<u16>(h->points.size()));
            if (added) h->points.push_back(points[i]);
            return it->second;
        };
        std::vector<u8> done(tris.size(), 0);
        for (u32 s = 0; s < tris.size(); ++s)
        {
            if (done[s]) continue;
            std::vector<u32> group{ s };
            for (u32 t = s + 1; t < tris.size(); ++t)
            {
                if (done[t] || dotD(tris[t].n, tris[s].n) < 0.9998) continue;
                bool flat = true;
                for (const u32 q : tris[t].p) flat &= std::abs(dotD(tris[s].n, at(q)) - tris[s].d) < (std::max)(eps * 20, size * 5e-4);
                if (flat) group.push_back(t);
            }
            std::vector<std::pair<u32, u32>> border;
            for (const u32 t : group)
                for (u32 i = 0; i < 3; ++i)
                {
                    const std::pair<u32, u32> e{ tris[t].p[i], tris[t].p[(i + 1) % 3] };
                    if (const auto twin = std::find(border.begin(), border.end(), std::pair{ e.second, e.first }); twin != border.end()) border.erase(twin);
                    else border.push_back(e);
                }
            std::vector<u32> loop{ border[0].first };
            for (u32 now = border[0].second; now != border[0].first && loop.size() <= border.size();)
            {
                loop.push_back(now);
                const auto next = std::find_if(border.begin(), border.end(), [&](const auto& e) { return e.first == now; });
                if (next == border.end()) { loop.clear(); break; }
                now = next->second;
            }
            if (loop.size() != border.size()) { group = { s }; loop = { tris[s].p[0], tris[s].p[1], tris[s].p[2] }; }
            DVec3 normal{};
            for (const u32 t : group)
            {
                done[t] = 1;
                normal += crossD(at(tris[t].p[1]) - at(tris[t].p[0]), at(tris[t].p[2]) - at(tris[t].p[0]));
            }
            normal = normal / (std::max)(normal.length(), 1e-30);
            f64 offset = -1e30;
            for (const u32 q : loop) offset = (std::max)(offset, dotD(normal, at(q)));
            h->faces.push_back({ normal.toFloat(), static_cast<f32>(offset), static_cast<u16>(h->loops.size()), static_cast<u16>(loop.size()) });
            for (const u32 q : loop) h->loops.push_back(nameOf(q));
        }
        return finish(std::move(h));
    }

    std::shared_ptr<const ConvexHull> scaledHull(const ConvexHull& hull, const Vec3& scale)
    {
        auto h = std::make_shared<ConvexHull>(hull);
        for (Vec3& p : h->points) p = p * scale;
        const bool turned = scale.x * scale.y * scale.z < 0.0f;
        for (ConvexHull::Face& f : h->faces)
        {
            f.normal = Vec3{ f.normal.x / scale.x, f.normal.y / scale.y, f.normal.z / scale.z }.normalized();
            f.offset = -1e30f;
            if (turned) std::reverse(h->loops.begin() + f.first, h->loops.begin() + f.first + f.count);
            for (u32 i = 0; i < f.count; ++i) f.offset = (std::max)(f.offset, Vec3::dot(f.normal, h->points[h->loops[f.first + i]]));
        }
        return finish(std::move(h));
    }

    // =====================================================================================
    // Triangles
    // =====================================================================================
    std::shared_ptr<const CollisionMesh> buildCollisionMesh(std::span<const Vec3> points, std::span<const u32> indices, std::span<const u8> fromAbove)
    {
        std::vector<u8> marks;
        auto m = std::make_shared<CollisionMesh>();
        // The same place is one point: render meshes have a vertex for every normal and texture seam.
        struct Key { i32 x, y, z; bool operator==(const Key&) const = default; };
        struct Hash { usize operator()(const Key& k) const noexcept { return (static_cast<usize>(static_cast<u32>(k.x)) * 73856093u) ^ (static_cast<usize>(static_cast<u32>(k.y)) * 19349663u) ^ (static_cast<usize>(static_cast<u32>(k.z)) * 83492791u); } };
        std::unordered_map<Key, u32, Hash> places;
        places.reserve(points.size());
        std::vector<u32> name(points.size());
        for (usize i = 0; i < points.size(); ++i)
        {
            const Vec3& p = points[i];
            const auto grid = [](f32 v) { return static_cast<i32>(std::lround(std::clamp(static_cast<f64>(v) * 10000.0, -2.1e9, 2.1e9))); };  // 0.1 mm
            const auto [it, added] = places.try_emplace({ grid(p.x), grid(p.y), grid(p.z) }, static_cast<u32>(m->points.size()));
            if (added) m->points.push_back(p);
            name[i] = it->second;
        }
        m->bounds = { Vec3(1e30f), Vec3(-1e30f) };
        std::vector<AABB> boxes;
        for (usize i = 0; i + 2 < indices.size(); i += 3)
        {
            if (indices[i] >= points.size() || indices[i + 1] >= points.size() || indices[i + 2] >= points.size()) continue;
            const u32 a = name[indices[i]], b = name[indices[i + 1]], c = name[indices[i + 2]];
            const Vec3 &pa = m->points[a], &pb = m->points[b], &pc = m->points[c];
            const Vec3 n = Vec3::cross(pb - pa, pc - pa);
            if (a == b || b == c || a == c || n.lengthSq() < 1e-14f) continue;
            m->indices.insert(m->indices.end(), { a, b, c });
            marks.push_back(i / 3 < fromAbove.size() && fromAbove[i / 3] ? 8 : 0);
            m->normals.push_back(n.normalized());
            boxes.push_back({ Vec3::min(Vec3::min(pa, pb), pc), Vec3::max(Vec3::max(pa, pb), pc) });
            m->bounds = joined(m->bounds, boxes.back());
        }
        if (boxes.empty()) m->bounds = { Vec3(0.0f), Vec3(0.0f) };
        // Sides where two triangles go on flat or bend inwards cannot be hit from the side.
        m->sharp.assign(m->triangles(), 7);
        std::unordered_map<u64, u32> sides;  // from, to -> triangle * 4 + side
        sides.reserve(m->indices.size());
        for (u32 t = 0; t < m->triangles(); ++t)
            for (u32 i = 0; i < 3; ++i)
                sides.try_emplace(static_cast<u64>(m->indices[t * 3 + i]) << 32 | m->indices[t * 3 + (i + 1) % 3], t * 4 + i);
        for (u32 t = 0; t < m->triangles(); ++t)
            for (u32 i = 0; i < 3; ++i)
            {
                const auto it = sides.find(static_cast<u64>(m->indices[t * 3 + (i + 1) % 3]) << 32 | m->indices[t * 3 + i]);
                if (it == sides.end()) continue;
                const u32 other = it->second / 4, opposite = m->indices[other * 3 + (it->second % 4 + 2) % 3];
                const f32 above = Vec3::dot(m->normals[t], m->points[opposite] - m->points[m->indices[t * 3 + i]]);
                if (above >= 0.0f || Vec3::dot(m->normals[t], m->normals[other]) > 0.985f) m->sharp[t] &= static_cast<u8>(~(1u << i));  // 10 degrees
            }
        for (usize t = 0; t < marks.size(); ++t) if (marks[t]) { m->sharp[t] = 8; m->fromAbove = true; }
        m->tree.build(boxes);
        return m;
    }

    // =====================================================================================
    // Of the meshes of the project
    // =====================================================================================
    namespace
    {
        struct Made { u64 revision{ 0 }; const void* from{ nullptr }; usize corners{ 0 }; std::shared_ptr<const ConvexHull> hull; std::shared_ptr<const CollisionMesh> mesh; std::vector<std::pair<Vec3, std::shared_ptr<const ConvexHull>>> scaled{}; };
        std::mutex g_lock;
        std::unordered_map<u64, Made> g_made;

        void triangles(const content::MeshAsset& mesh, std::vector<Vec3>& points, std::vector<u32>& indices)
        {
            u32 first = 0, count = static_cast<u32>(mesh.cpuIndices.size());
            if (!mesh.lods.empty() && mesh.lods[0].indexCount && mesh.lods[0].indexCount <= count) count = mesh.lods[0].indexCount;
            for (const content::MeshLod& l : mesh.lods)
            {
                if (count / 3 <= kMostCollisionTriangles) break;
                const u32 at = l.firstIndex - mesh.lods[0].firstIndex;
                if (static_cast<usize>(at) + l.indexCount <= mesh.cpuIndices.size() && l.indexCount) { first = at; count = l.indexCount; }
            }
            points.resize(mesh.cpuVertices.size());
            for (usize i = 0; i < points.size(); ++i) points[i] = mesh.cpuVertices[i].position;
            indices.assign(mesh.cpuIndices.begin() + first, mesh.cpuIndices.begin() + first + count);
        }

        Made& made(const content::MeshAsset& mesh)  // g_lock held
        {
            Made& m = g_made[mesh.id];
            if (m.revision != mesh.revision || m.from != mesh.cpuVertices.data() || m.corners != mesh.cpuIndices.size()) m = { mesh.revision, mesh.cpuVertices.data(), mesh.cpuIndices.size(), nullptr, nullptr, {} };
            return m;
        }
    }

    std::shared_ptr<const ConvexHull> hullOf(const content::MeshAsset& mesh, const Vec3& scale)
    {
        const std::scoped_lock lock(g_lock);
        Made& m = made(mesh);
        if (!m.hull)
        {
            std::vector<Vec3> points(mesh.cpuVertices.size());
            for (usize i = 0; i < points.size(); ++i) points[i] = mesh.cpuVertices[i].position;
            m.hull = buildConvexHull(points);
        }
        if ((scale - Vec3{ 1, 1, 1 }).lengthSq() < 1e-10f) return m.hull;  // T25.9: also what rounding left of 1
        for (const auto& [s, h] : m.scaled) if (s == scale) return h;
        if (m.scaled.size() >= 512) std::erase_if(m.scaled, [](const auto& e) { return e.second.use_count() == 1; });
        m.scaled.emplace_back(scale, scaledHull(*m.hull, scale));
        return m.scaled.back().second;
    }

    std::shared_ptr<const CollisionMesh> collisionMeshOf(const content::MeshAsset& mesh)
    {
        const std::scoped_lock lock(g_lock);
        Made& m = made(mesh);
        if (!m.mesh)
        {
            std::vector<Vec3> points;
            std::vector<u32> indices;
            triangles(mesh, points, indices);
            std::vector<u8> above(indices.size() / 3, 0);
            for (usize i = 0; i < above.size(); ++i)
            {
                const auto mark = [&](usize k) { return mesh.cpuVertices[indices[i * 3 + k]].tangent.w == kFromAboveMark; };
                above[i] = mark(0) && mark(1) && mark(2);
            }
            m.mesh = buildCollisionMesh(points, indices, above);
        }
        return m.mesh;
    }
}
