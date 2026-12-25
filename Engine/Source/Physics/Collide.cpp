#include "Collide.h"
#include <algorithm>
#include <cmath>

// Hulls, boxes and triangles: separating axes, with the edge pairs that can matter found on the sphere of normals (Gregorius, GDC 2013,
// "The separating axis test between convex polyhedra"), then the touching faces clipped against each other.
namespace acheron::physics
{
    namespace
    {
        constexpr u32 kMostPoints = 64, kMostFaces = 124, kMostClip = 72;

        // A convex body with flat faces, in the world.
        struct Poly
        {
            const Vec3* points{ nullptr };
            const Vec3* normals{ nullptr };
            const f32* offsets{ nullptr };
            const ConvexHull::Face* faces{ nullptr };  // only first and count
            const u16* loops{ nullptr };
            const ConvexHull::Edge* edges{ nullptr };
            u32 pointCount{ 0 }, faceCount{ 0 }, edgeCount{ 0 };
            Vec3 center{};
        };
        struct PolyStore { Vec3 points[kMostPoints], normals[kMostFaces]; f32 offsets[kMostFaces]; };

        struct BoxParts { ConvexHull::Face faces[6]; u16 loops[24]; ConvexHull::Edge edges[12]; };
        const BoxParts& boxParts()
        {
            static const BoxParts parts = [] {
                BoxParts p{};
                const Vec3 corners[2]{ { -1, -1, -1 }, { 1, 1, 1 } };
                const auto h = buildConvexHull(corners);  // two points: the box around them
                std::copy(h->faces.begin(), h->faces.end(), p.faces);
                std::copy(h->loops.begin(), h->loops.end(), p.loops);
                std::copy(h->edges.begin(), h->edges.end(), p.edges);
                return p;
            }();
            return parts;
        }

        Poly polyOf(const Shape& s, PolyStore& store)
        {
            Poly p;
            p.points = store.points; p.normals = store.normals; p.offsets = store.offsets;
            p.center = s.center;
            if (s.kind == Shape::Kind::Hull)
            {
                const ConvexHull& h = *s.hull;
                p.pointCount = (std::min)(static_cast<u32>(h.points.size()), kMostPoints);
                p.faceCount  = (std::min)(static_cast<u32>(h.faces.size()), kMostFaces);
                p.edgeCount  = static_cast<u32>(h.edges.size());
                p.faces = h.faces.data(); p.loops = h.loops.data(); p.edges = h.edges.data();
                for (u32 i = 0; i < p.pointCount; ++i) store.points[i] = s.origin + s.out(h.points[i]);
                for (u32 i = 0; i < p.faceCount; ++i) { store.normals[i] = s.out(h.faces[i].normal); store.offsets[i] = h.faces[i].offset + Vec3::dot(store.normals[i], s.origin); }
                return p;
            }
            const BoxParts& parts = boxParts();
            p.pointCount = 8; p.faceCount = 6; p.edgeCount = 12;
            p.faces = parts.faces; p.loops = parts.loops; p.edges = parts.edges;
            const Vec3 x = s.axes[0] * s.half.x, y = s.axes[1] * s.half.y, z = s.axes[2] * s.half.z;
            for (u32 i = 0; i < 8; ++i) store.points[i] = s.center + ((i & 1) ? x : -x) + ((i & 2) ? y : -y) + ((i & 4) ? z : -z);
            for (u32 i = 0; i < 6; ++i)
            {
                store.normals[i] = (i & 1) ? -s.axes[i / 2] : s.axes[i / 2];
                store.offsets[i] = Vec3::dot(store.normals[i], s.center) + s.half[static_cast<i32>(i / 2)];
            }
            return p;
        }

        // A triangle as the thinnest body: two faces, three edges.
        constexpr ConvexHull::Face kTriFaces[2]{ { {}, 0, 0, 3 }, { {}, 0, 3, 3 } };
        constexpr u16 kTriLoops[6]{ 0, 1, 2, 2, 1, 0 };
        constexpr ConvexHull::Edge kTriEdges[3]{ { 0, 1, 0, 1 }, { 1, 2, 0, 1 }, { 2, 0, 0, 1 } };
        Poly polyOf(const Vec3 (&t)[3], const Vec3& n, PolyStore& store)
        {
            Poly p;
            for (u32 i = 0; i < 3; ++i) store.points[i] = t[i];
            store.normals[0] = n; store.normals[1] = -n;
            store.offsets[0] = Vec3::dot(n, t[0]); store.offsets[1] = -store.offsets[0];
            p.points = store.points; p.normals = store.normals; p.offsets = store.offsets;
            p.faces = kTriFaces; p.loops = kTriLoops; p.edges = kTriEdges;
            p.pointCount = 3; p.faceCount = 2; p.edgeCount = 3;
            p.center = (t[0] + t[1] + t[2]) / 3.0f;
            return p;
        }

        f32 lowest(const Poly& p, const Vec3& n)
        {
            f32 least = 1e30f;
            for (u32 i = 0; i < p.pointCount; ++i) least = (std::min)(least, Vec3::dot(n, p.points[i]));
            return least;
        }

        Vec3 nearestOnSegment(const Vec3& p, const Vec3& a, const Vec3& b)
        {
            const Vec3 ab = b - a;
            const f32 l = ab.lengthSq();
            return l < 1e-12f ? a : a + ab * std::clamp(Vec3::dot(p - a, ab) / l, 0.0f, 1.0f);
        }

        void nearestOfSegments(const Vec3& p1, const Vec3& q1, const Vec3& p2, const Vec3& q2, Vec3& c1, Vec3& c2)
        {
            const Vec3 d1 = q1 - p1, d2 = q2 - p2, r = p1 - p2;
            const f32 a = d1.lengthSq(), e = d2.lengthSq(), f = Vec3::dot(d2, r);
            f32 s = 0.0f, t = 0.0f;
            if (a <= 1e-10f) t = e <= 1e-10f ? 0.0f : std::clamp(f / e, 0.0f, 1.0f);
            else
            {
                const f32 c = Vec3::dot(d1, r);
                if (e <= 1e-10f) s = std::clamp(-c / a, 0.0f, 1.0f);
                else
                {
                    const f32 b = Vec3::dot(d1, d2), denom = a * e - b * b;
                    s = denom > 1e-7f * a * e ? std::clamp((b * f - c * e) / denom, 0.0f, 1.0f) : 0.0f;
                    t = (b * s + f) / e;
                    if (t < 0.0f)      { t = 0.0f; s = std::clamp(-c / a, 0.0f, 1.0f); }
                    else if (t > 1.0f) { t = 1.0f; s = std::clamp((b - c) / a, 0.0f, 1.0f); }
                }
            }
            c1 = p1 + d1 * s;
            c2 = p2 + d2 * t;
        }

        // Of many points in one plane the four that hold best: the deepest, the one farthest from it, and one to each side of these two.
        void choose(const Vec3& n, const Vec3* points, const f32* gaps, u32 count, Manifold& m)
        {
            m.normal = n;
            if (count <= 4)
            {
                m.count = count;
                for (u32 i = 0; i < count; ++i) { m.points[i] = points[i]; m.gaps[i] = gaps[i]; }
                return;
            }
            u32 pick[4]{};
            for (u32 i = 1; i < count; ++i) if (gaps[i] < gaps[pick[0]]) pick[0] = i;
            const Vec3 a = points[pick[0]];
            f32 most = -1.0f;
            for (u32 i = 0; i < count; ++i) if (const f32 d = (points[i] - a).lengthSq(); d > most) { most = d; pick[1] = i; }
            const Vec3 side = Vec3::cross(points[pick[1]] - a, n);
            f32 high = 1e-7f, low = -1e-7f;
            u32 found = 2, up = ~0u, down = ~0u;
            for (u32 i = 0; i < count; ++i)
            {
                const f32 d = Vec3::dot(points[i] - a, side);
                if (d > high) { high = d; up = i; }
                if (d < low) { low = d; down = i; }
            }
            if (up != ~0u) pick[found++] = up;
            if (down != ~0u) pick[found++] = down;
            m.count = found;
            for (u32 i = 0; i < found; ++i) { m.points[i] = points[pick[i]]; m.gaps[i] = gaps[pick[i]]; }
        }

        // Face `f` of `r` against the face of `o` that looks at it most. Points lie between the two; the normal points out of r.
        u32 clipFaces(const Poly& r, u32 f, const Poly& o, f32 margin, Vec3 (&points)[kMostClip], f32 (&gaps)[kMostClip])
        {
            const Vec3 n = r.normals[f];
            u32 against = 0;
            f32 least = 1e30f;
            for (u32 i = 0; i < o.faceCount; ++i) if (const f32 d = Vec3::dot(o.normals[i], n); d < least) { least = d; against = i; }
            Vec3 poly[kMostClip], next[kMostClip];
            u32 count = o.faces[against].count;
            for (u32 i = 0; i < count; ++i) poly[i] = o.points[o.loops[o.faces[against].first + i]];
            const ConvexHull::Face& face = r.faces[f];
            for (u32 s = 0; s < face.count && count; ++s)
            {
                const Vec3 a = r.points[r.loops[face.first + s]], b = r.points[r.loops[face.first + (s + 1) % face.count]];
                const Vec3 side = Vec3::cross(b - a, n);
                const f32 slack = 1e-6f * (std::abs(side.x) + std::abs(side.y) + std::abs(side.z));
                u32 kept = 0;
                f32 before = Vec3::dot(poly[count - 1] - a, side) - slack;
                for (u32 i = 0; i < count; ++i)
                {
                    const Vec3 &p = poly[(i + count - 1) % count], &q = poly[i];
                    const f32 now = Vec3::dot(q - a, side) - slack;
                    if ((before <= 0.0f) != (now <= 0.0f) && kept < kMostClip) next[kept++] = p + (q - p) * (before / (before - now));
                    if (now <= 0.0f && kept < kMostClip) next[kept++] = q;
                    before = now;
                }
                count = kept;
                std::copy(next, next + count, poly);
            }
            u32 kept = 0;
            for (u32 i = 0; i < count; ++i)
            {
                const f32 gap = Vec3::dot(n, poly[i]) - r.offsets[f];
                if (gap > margin) continue;
                points[kept] = poly[i] - n * (gap * 0.5f);
                gaps[kept++] = gap;
            }
            return kept;
        }

        struct Axis { f32 gap{ -1e30f }; u32 a{ 0 }, b{ 0 }; Vec3 normal{}; };  // normal out of the first

        // Edge against edge. Only pairs whose arcs on the sphere of normals cross are sides of the difference of the two.
        Axis edgeAxis(const Poly& a, const Poly& b, f32 margin, f32 sofar)
        {
            Axis best;
            Vec3 eb[kMostPoints * 3];
            const u32 countB = (std::min)(b.edgeCount, kMostPoints * 3);
            for (u32 j = 0; j < countB; ++j) eb[j] = b.points[b.edges[j].b] - b.points[b.edges[j].a];
            for (u32 i = 0; i < a.edgeCount; ++i)
            {
                const ConvexHull::Edge& x = a.edges[i];
                const Vec3 pa = a.points[x.a], da = a.points[x.b] - pa, n1 = a.normals[x.faceA], n2 = a.normals[x.faceB];
                for (u32 j = 0; j < countB; ++j)
                {
                    const Vec3& db = eb[j];
                    const f32 s1 = Vec3::dot(n1, db), s2 = Vec3::dot(n2, db);
                    if (s1 * s2 >= 0.0f) continue;
                    const ConvexHull::Edge& y = b.edges[j];
                    const Vec3 m1 = -b.normals[y.faceA], m2 = -b.normals[y.faceB];
                    const f32 t1 = Vec3::dot(m1, da), t2 = Vec3::dot(m2, da);
                    if (t1 * t2 >= 0.0f) continue;
                    Vec3 n = Vec3::cross(da, db);
                    const f32 l = n.length();
                    if (l < 1e-4f * std::sqrt(da.lengthSq() * db.lengthSq())) continue;  // parallel: a face does it
                    n = n / l;
                    // The crossing of both arcs: on this side of the sphere for one means the same side for the other.
                    if (Vec3::dot(n, n1 + n2) < 0.0f) n = -n;
                    if (Vec3::dot(n, m1 + m2) <= 0.0f) continue;
                    const f32 gap = Vec3::dot(n, b.points[y.a] - pa);
                    if (gap > best.gap) { best = { gap, i, j, n }; if (gap > margin) return best; }
                }
            }
            (void)sofar;
            return best;
        }

        // Two bodies with faces. Normal pushes a away from b.
        u32 collidePolys(const Poly& a, const Poly& b, f32 margin, Vec3& normal, Vec3 (&points)[kMostClip], f32 (&gaps)[kMostClip])
        {
            Axis fa, fb;
            for (u32 i = 0; i < a.faceCount; ++i)
                if (const f32 gap = lowest(b, a.normals[i]) - a.offsets[i]; gap > fa.gap) { fa = { gap, i, 0, a.normals[i] }; if (gap > margin) return 0; }
            for (u32 i = 0; i < b.faceCount; ++i)
                if (const f32 gap = lowest(a, b.normals[i]) - b.offsets[i]; gap > fb.gap) { fb = { gap, i, 0, b.normals[i] }; if (gap > margin) return 0; }
            const f32 face = (std::max)(fa.gap, fb.gap);
            const Axis e = edgeAxis(a, b, margin, face);
            if (e.gap > margin) return 0;
            if (e.gap > face + 0.002f + 0.05f * std::abs(face))
            {
                const Vec3 pa = a.points[a.edges[e.a].a], qa = a.points[a.edges[e.a].b], pb = b.points[b.edges[e.b].a], qb = b.points[b.edges[e.b].b];
                Vec3 ca{}, cb{};
                nearestOfSegments(pa, qa, pb, qb, ca, cb);
                normal = -e.normal;
                points[0] = (ca + cb) * 0.5f;
                gaps[0] = e.gap;
                return 1;
            }
            const bool onA = fa.gap > fb.gap + 0.0005f;
            normal = onA ? -fa.normal : fb.normal;
            return onA ? clipFaces(a, fa.a, b, margin, points, gaps) : clipFaces(b, fb.a, a, margin, points, gaps);
        }

        Nearest nearestOnPoly(const Poly& p, const Vec3& q)
        {
            Nearest best;
            u32 face = 0;
            f32 most = -1e30f;
            for (u32 i = 0; i < p.faceCount; ++i) if (const f32 d = Vec3::dot(p.normals[i], q) - p.offsets[i]; d > most) { most = d; face = i; }
            if (most <= 0.0f) return { q - p.normals[face] * most, p.normals[face], most };
            for (u32 i = 0; i < p.faceCount; ++i)
            {
                const f32 d = Vec3::dot(p.normals[i], q) - p.offsets[i];
                if (d <= 0.0f || d >= best.distance) continue;
                const Vec3 on = q - p.normals[i] * d;
                const ConvexHull::Face& f = p.faces[i];
                bool in = true;
                for (u32 s = 0; s < f.count; ++s)
                {
                    const Vec3 a = p.points[p.loops[f.first + s]], b = p.points[p.loops[f.first + (s + 1) % f.count]];
                    if (Vec3::dot(on - a, Vec3::cross(b - a, p.normals[i])) <= 0.0f) continue;
                    in = false;
                    const Vec3 c = nearestOnSegment(q, a, b);
                    if (const f32 l = (q - c).length(); l < best.distance) best = { c, l > 1e-7f ? (q - c) / l : p.normals[i], l };
                }
                if (in) best = { on, p.normals[i], d };
            }
            return best;
        }

        // Ball that sits on a line, against a body with faces. Normal pushes the capsule away.
        u32 collideCapsulePoly(const Vec3& p, const Vec3& q, f32 radius, const Poly& b, f32 margin, Vec3& normal, Vec3 (&points)[kMostClip], f32 (&gaps)[kMostClip])
        {
            const Vec3 line = q - p;
            f32 face = -1e30f;
            u32 on = 0;
            for (u32 i = 0; i < b.faceCount; ++i)
                if (const f32 gap = (std::min)(Vec3::dot(b.normals[i], p), Vec3::dot(b.normals[i], q)) - b.offsets[i]; gap > face) { face = gap; on = i; }
            if (face > radius + margin) return 0;
            f32 edge = -1e30f;
            Vec3 across{};
            u32 which = 0;
            const f32 long2 = line.lengthSq();
            if (long2 > 1e-10f)
                for (u32 i = 0; i < b.edgeCount; ++i)
                {
                    const ConvexHull::Edge& e = b.edges[i];
                    if (Vec3::dot(b.normals[e.faceA], line) * Vec3::dot(b.normals[e.faceB], line) >= 0.0f) continue;
                    const Vec3 d = b.points[e.b] - b.points[e.a];
                    Vec3 n = Vec3::cross(d, line);
                    const f32 l = n.length();
                    if (l < 1e-4f * std::sqrt(d.lengthSq() * long2)) continue;
                    n = n / l;
                    if (Vec3::dot(n, b.normals[e.faceA] + b.normals[e.faceB]) < 0.0f) n = -n;
                    if (const f32 gap = Vec3::dot(n, p - b.points[e.a]); gap > edge) { edge = gap; across = n; which = i; }
                }
            const auto lay = [&](u32 f) {  // the line on a face: two points
                Vec3 s = p, t = q;
                const ConvexHull::Face& face_ = b.faces[f];
                f32 from = 0.0f, to = 1.0f;
                for (u32 k = 0; k < face_.count; ++k)
                {
                    const Vec3 a = b.points[b.loops[face_.first + k]], c = b.points[b.loops[face_.first + (k + 1) % face_.count]], side = Vec3::cross(c - a, b.normals[f]);
                    const f32 d0 = Vec3::dot(p - a, side), d1 = Vec3::dot(q - a, side);
                    if (d0 > 0.0f && d1 > 0.0f) return 0u;
                    if (d0 > 0.0f) from = (std::max)(from, d0 / (d0 - d1));
                    else if (d1 > 0.0f) to = (std::min)(to, d0 / (d0 - d1));
                }
                if (from > to) return 0u;
                s = p + line * from;
                t = p + line * to;
                normal = b.normals[f];
                u32 n = 0;
                for (const Vec3& x : { s, t })
                {
                    const f32 above = Vec3::dot(normal, x) - b.offsets[f], gap = above - radius;
                    if (gap > margin || (n == 1 && (t - s).lengthSq() < 1e-8f)) continue;
                    points[n] = x - normal * (above - gap * 0.5f);
                    gaps[n++] = gap;
                }
                return n;
            };
            if ((std::max)(face, edge) <= 1e-5f)  // the line itself is inside
            {
                if (edge > face + 0.002f)
                {
                    Vec3 cl{}, ce{};
                    nearestOfSegments(p, q, b.points[b.edges[which].a], b.points[b.edges[which].b], cl, ce);
                    normal = across;
                    points[0] = ce;
                    gaps[0] = edge - radius;
                    return 1;
                }
                if (const u32 n = lay(on)) return n;
                const Vec3& deep = Vec3::dot(b.normals[on], p) < Vec3::dot(b.normals[on], q) ? p : q;
                normal = b.normals[on];
                points[0] = deep - normal * face;
                gaps[0] = face - radius;
                return 1;
            }
            // Outside: ends against the body, the line against its edges.
            Nearest best = nearestOnPoly(b, p);
            if (const Nearest other = nearestOnPoly(b, q); other.distance < best.distance) best = other;
            for (u32 i = 0; i < b.edgeCount && long2 > 1e-10f; ++i)
            {
                Vec3 cl{}, ce{};
                nearestOfSegments(p, q, b.points[b.edges[i].a], b.points[b.edges[i].b], cl, ce);
                if (const f32 l = (cl - ce).length(); l < best.distance - 1e-6f && l > 1e-7f) best = { ce, (cl - ce) / l, l };
            }
            if (best.distance > radius + margin) return 0;
            for (u32 i = 0; i < b.faceCount; ++i)
                if (Vec3::dot(b.normals[i], best.normal) > 0.99f && std::abs(Vec3::dot(b.normals[i], line)) < 0.2f * std::sqrt(long2)) if (const u32 n = lay(i)) return n;
            normal = best.normal;
            gaps[0] = best.distance - radius;
            points[0] = best.point + normal * (gaps[0] * 0.5f);
            return 1;
        }

        u32 collideBalls(const Vec3& a, f32 ra, const Vec3& b, f32 rb, f32 margin, Vec3& normal, Vec3& point, f32& gap)
        {
            const Vec3 d = a - b;
            const f32 l2 = d.lengthSq(), sum = ra + rb + margin;
            if (l2 >= sum * sum) return 0;
            const f32 l = std::sqrt(l2);
            normal = l > 1e-6f ? d / l : Vec3{ 0, 1, 0 };
            gap    = l - ra - rb;
            point  = b + normal * (rb + gap * 0.5f);
            return 1;
        }

        u32 collideCapsules(const Shape& a, const Shape& b, f32 margin, Manifold& m)
        {
            const Vec3 ta = a.axes[1] * (a.kind == Shape::Kind::Capsule ? a.halfHeight : 0.0f), tb = b.axes[1] * (b.kind == Shape::Kind::Capsule ? b.halfHeight : 0.0f);
            const Vec3 p1 = a.center - ta, q1 = a.center + ta, p2 = b.center - tb, q2 = b.center + tb;
            const f32 la = ta.length(), lb = tb.length();
            if (la > 1e-4f && lb > 1e-4f && std::abs(Vec3::dot(ta, tb)) > 0.995f * la * lb)  // side by side: two points, or they would roll
            {
                const Vec3 dir = ta / la;
                const f32 c = Vec3::dot(b.center - a.center, dir), low = (std::max)(-la, c - lb), high = (std::min)(la, c + lb);
                if (high - low > 0.05f * (std::min)(la, lb))
                {
                    m.count = 0;
                    for (const f32 t : { low, high })
                    {
                        const Vec3 at = a.center + dir * t;
                        Vec3 n{}, pt{};
                        f32 gap = 0;
                        if (!collideBalls(at, a.radius, nearestOnSegment(at, p2, q2), b.radius, margin, n, pt, gap)) continue;
                        if (m.count == 0) m.normal = n;
                        m.points[m.count] = pt;
                        m.gaps[m.count++] = gap;
                    }
                    return m.count ? 1 : 0;
                }
            }
            Vec3 ca{}, cb{};
            nearestOfSegments(p1, q1, p2, q2, ca, cb);
            m.count = collideBalls(ca, a.radius, cb, b.radius, margin, m.normal, m.points[0], m.gaps[0]);
            return m.count;
        }

        // Boxes among each other are most of what moves: the same as collidePolys, with what is known about boxes.
        u32 collideBoxes(const Shape& a, const Shape& b, f32 margin, Manifold& m)
        {
            f32 r[3][3], q[3][3];
            const Vec3 d = b.center - a.center;
            const Vec3 t = a.in(d);
            for (i32 i = 0; i < 3; ++i) for (i32 j = 0; j < 3; ++j) { r[i][j] = Vec3::dot(a.axes[i], b.axes[j]); q[i][j] = std::abs(r[i][j]); }
            f32 best = -1e30f;
            i32 kind = 0;
            for (i32 i = 0; i < 3; ++i)
            {
                const f32 gap = std::abs(t[i]) - a.half[i] - (b.half.x * q[i][0] + b.half.y * q[i][1] + b.half.z * q[i][2]);
                if (gap > margin) return 0;
                if (gap > best) { best = gap; kind = i; }
            }
            for (i32 j = 0; j < 3; ++j)
            {
                const f32 gap = std::abs(Vec3::dot(d, b.axes[j])) - b.half[j] - (a.half.x * q[0][j] + a.half.y * q[1][j] + a.half.z * q[2][j]);
                if (gap > margin) return 0;
                if (gap > best + 0.0005f) { best = gap; kind = 3 + j; }
            }
            f32 edge = -1e30f;
            i32 pair = 0;
            for (i32 i = 0; i < 3; ++i)
                for (i32 j = 0; j < 3; ++j)
                {
                    const f32 l2 = 1.0f - r[i][j] * r[i][j];
                    if (l2 < 1e-3f) continue;
                    const i32 i1 = (i + 1) % 3, i2 = (i + 2) % 3, j1 = (j + 1) % 3, j2 = (j + 2) % 3;
                    const f32 gap = (std::abs(t[i2] * r[i1][j] - t[i1] * r[i2][j]) - (a.half[i1] * q[i2][j] + a.half[i2] * q[i1][j] + b.half[j1] * q[i][j2] + b.half[j2] * q[i][j1])) / std::sqrt(l2);
                    if (gap > margin) return 0;
                    if (gap > edge) { edge = gap; pair = i * 3 + j; }
                }
            if (edge > best + 0.002f + 0.05f * std::abs(best))
            {
                Vec3 n = Vec3::cross(a.axes[pair / 3], b.axes[pair % 3]).normalized();
                if (Vec3::dot(n, d) > 0.0f) n = -n;  // out of b
                Vec3 pa = a.center, pb = b.center;
                for (i32 i = 0; i < 3; ++i)
                {
                    if (i != pair / 3) pa += a.axes[i] * (Vec3::dot(n, a.axes[i]) > 0.0f ? -a.half[i] : a.half[i]);
                    if (i != pair % 3) pb += b.axes[i] * (Vec3::dot(n, b.axes[i]) > 0.0f ? b.half[i] : -b.half[i]);
                }
                const Vec3 ea = a.axes[pair / 3] * a.half[pair / 3], eb = b.axes[pair % 3] * b.half[pair % 3];
                Vec3 ca{}, cb{};
                nearestOfSegments(pa - ea, pa + ea, pb - eb, pb + eb, ca, cb);
                m.normal = n;
                m.count  = 1;
                m.points[0] = (ca + cb) * 0.5f;
                m.gaps[0] = edge;
                return 1;
            }
            const bool onB = kind >= 3;
            const Shape &ref = onB ? b : a, &o = onB ? a : b;
            const i32 k = kind % 3, u = (k + 1) % 3, v = (k + 2) % 3;
            const Vec3 up = ref.axes[k] * (Vec3::dot(ref.axes[k], o.center - ref.center) >= 0.0f ? 1.0f : -1.0f);
            // The face of the other that looks at it, in the plane of this one
            i32 w = 0;
            f32 most = -1.0f;
            for (i32 i = 0; i < 3; ++i) if (const f32 c = std::abs(Vec3::dot(o.axes[i], up)); c > most) { most = c; w = i; }
            const Vec3 down = o.axes[w] * (Vec3::dot(o.axes[w], up) > 0.0f ? -o.half[w] : o.half[w]);
            const Vec3 e1 = o.axes[(w + 1) % 3] * o.half[(w + 1) % 3], e2 = o.axes[(w + 2) % 3] * o.half[(w + 2) % 3];
            const Vec3 mid = o.center + down - ref.center;
            Vec3 poly[12]{ mid + e1 + e2, mid - e1 + e2, mid - e1 - e2, mid + e1 - e2 }, next[12];
            u32 count = 4;
            for (const i32 side : { u, v })
                for (const f32 sign : { 1.0f, -1.0f })
                {
                    const Vec3 out = ref.axes[side] * sign;
                    const f32 limit = ref.half[side] * 1.0001f;
                    u32 kept = 0;
                    f32 before = Vec3::dot(poly[count - 1], out) - limit;
                    for (u32 i = 0; i < count; ++i)
                    {
                        const Vec3 &p = poly[(i + count - 1) % count], &c = poly[i];
                        const f32 now = Vec3::dot(c, out) - limit;
                        if ((before <= 0.0f) != (now <= 0.0f)) next[kept++] = p + (c - p) * (before / (before - now));
                        if (now <= 0.0f) next[kept++] = c;
                        before = now;
                    }
                    count = kept;
                    std::copy(next, next + count, poly);
                    if (!count) return 0;
                }
            Vec3 points[12];
            f32 gaps[12];
            u32 kept = 0;
            for (u32 i = 0; i < count; ++i)
            {
                const f32 gap = Vec3::dot(poly[i], up) - ref.half[k];
                if (gap > margin) continue;
                points[kept] = ref.center + poly[i] - up * (gap * 0.5f);
                gaps[kept++] = gap;
            }
            if (!kept) return 0;
            choose(onB ? up : -up, points, gaps, kept, m);
            return 1;
        }

        // Points of many triangles, joined where they look the same way.
        struct Gathered
        {
            struct Group { Vec3 normal{}; u32 count{ 0 }; Vec3 points[48]; f32 gaps[48]; f32 deepest{ 1e30f }; bool above{ false }; } groups[kMostManifolds * 2];
            u32 count{ 0 };

            void add(const Vec3& n, const Vec3& p, f32 gap, bool above = false)
            {
                Group* to = nullptr;
                for (u32 i = 0; i < count; ++i) if (groups[i].above == above && Vec3::dot(groups[i].normal, n) > 0.996f) { to = &groups[i]; break; }
                if (!to)
                {
                    if (count < kMostManifolds * 2) { to = &groups[count++]; to->count = 0; to->normal = n; to->deepest = 1e30f; to->above = above; }
                    else
                    {
                        to = std::max_element(groups, groups + count, [](const Group& a, const Group& b) { return a.deepest < b.deepest; });
                        if (to->deepest <= gap) return;
                        to->count = 0; to->normal = n; to->deepest = 1e30f; to->above = above;
                    }
                }
                to->deepest = (std::min)(to->deepest, gap);
                for (u32 i = 0; i < to->count; ++i) if ((to->points[i] - p).lengthSq() < 1e-6f) { if (gap < to->gaps[i]) { to->gaps[i] = gap; to->points[i] = p; } return; }
                if (to->count == 48) { Manifold m; choose(to->normal, to->points, to->gaps, 48, m); to->count = m.count; std::copy(m.points, m.points + m.count, to->points); std::copy(m.gaps, m.gaps + m.count, to->gaps); }
                to->points[to->count] = p;
                to->gaps[to->count++] = gap;
            }

            u32 finish(Manifold (&out)[kMostManifolds])
            {
                std::sort(groups, groups + count, [](const Group& a, const Group& b) { return a.deepest < b.deepest; });
                const u32 n = (std::min)(count, kMostManifolds);
                for (u32 i = 0; i < n; ++i) { choose(groups[i].normal, groups[i].points, groups[i].gaps, groups[i].count, out[i]); out[i].fromAbove = groups[i].above; }
                return n;
            }
        };

        AABB boxOf(const Vec3& a, const Vec3& b, f32 fat) { return { Vec3::min(a, b) - Vec3(fat), Vec3::max(a, b) + Vec3(fat) }; }

        // The box of a shape in the space of a mesh, before its scale.
        AABB intoMesh(const Shape& mesh, const AABB& box, f32 margin)
        {
            const Vec3 c = mesh.in((box.min + box.max) * 0.5f - mesh.origin), e = (box.max - box.min) * 0.5f + Vec3(margin);
            Vec3 h{};
            for (i32 i = 0; i < 3; ++i) h[i] = std::abs(mesh.axes[i].x) * e.x + std::abs(mesh.axes[i].y) * e.y + std::abs(mesh.axes[i].z) * e.z;
            const Vec3 a = (c - h) / mesh.scale, b = (c + h) / mesh.scale;
            return { Vec3::min(a, b), Vec3::max(a, b) };
        }

        struct Triangle { Vec3 p[3]; Vec3 normal; u8 sharp; };
        Triangle triangleOf(const Shape& m, u32 t)
        {
            const CollisionMesh& mesh = *m.mesh;
            Triangle r;
            for (u32 i = 0; i < 3; ++i) r.p[i] = m.origin + m.out(mesh.points[mesh.indices[t * 3 + i]] * m.scale);
            r.sharp = mesh.sharp[t];
            if (m.scale.x * m.scale.y * m.scale.z < 0.0f) { std::swap(r.p[1], r.p[2]); r.sharp = static_cast<u8>((r.sharp & 2u) | ((r.sharp & 1u) << 2) | ((r.sharp & 4u) >> 2)); }
            r.normal = Vec3::cross(r.p[1] - r.p[0], r.p[2] - r.p[0]).normalized();
            return r;
        }

        u32 collideWithMesh(const Shape& a, const Shape& m, f32 margin, Manifold (&out)[kMostManifolds], f32 sink)
        {
            static thread_local Gathered all;
            all.count = 0;
            PolyStore sa, sb;
            const bool round = a.kind == Shape::Kind::Ball || a.kind == Shape::Kind::Capsule;
            const Poly pa = round ? Poly{} : polyOf(a, sa);
            const Vec3 tip = a.axes[1] * (a.kind == Shape::Kind::Capsule ? a.halfHeight : 0.0f);
            const f32 fat = round ? a.radius : 0.0f;
            m.mesh->tree.query(intoMesh(m, a.bounds, margin), [&](u32 t) {
                const Triangle tri = triangleOf(m, t);
                const bool above = (tri.sharp & 8u) != 0;
                if (above && (sink < 0.0f || tri.normal.y < 0.3f)) return;
                const f32 plane = Vec3::dot(tri.normal, tri.p[0]);
                if (Vec3::dot(tri.normal, a.center) < plane - 1e-4f) return;  // it is behind: triangles have one side
                Vec3 n{}, points[kMostClip];
                f32 gaps[kMostClip];
                const Poly pb = polyOf(tri.p, tri.normal, sb);
                u32 count = round ? collideCapsulePoly(a.center - tip, a.center + tip, a.radius, pb, margin, n, points, gaps) : collidePolys(pa, pb, margin, n, points, gaps);
                if (!count) return;
                if (const f32 up = Vec3::dot(n, tri.normal); up < 0.9995f)
                {
                    // Hit from the side. Where the ground goes on behind that side there is nothing to hit: only the plane counts.
                    const Vec3 side = n - tri.normal * up;
                    f32 most = -1e30f;
                    u32 through = 0;
                    for (u32 i = 0; i < 3; ++i)
                    {
                        const Vec3 e = tri.p[(i + 1) % 3] - tri.p[i];
                        if (const f32 d = Vec3::dot(side, Vec3::cross(e, tri.normal)) / (std::max)(e.length(), 1e-9f); d > most) { most = d; through = i; }
                    }
                    if (up < 0.0f || !((tri.sharp >> through) & 1u))
                    {
                        if (round)
                        {
                            for (u32 i = 0; i < count; ++i)
                            {
                                const f32 over = Vec3::dot(tri.normal, points[i]) - plane;
                                const Vec3 c = nearestOnSegment(points[i], a.center - tip, a.center + tip);
                                gaps[i] = Vec3::dot(tri.normal, c) - plane - fat;
                                points[i] = points[i] - tri.normal * over;
                            }
                        }
                        else count = clipFaces(pb, 0, pa, margin, points, gaps);
                        n = tri.normal;
                    }
                }
                if (above)
                    for (u32 i = 0; i < count; ++i) if (gaps[i] < -sink) return;
                for (u32 i = 0; i < count; ++i) if (gaps[i] <= margin) all.add(n, points[i], gaps[i], above);
            });
            return all.finish(out);
        }
    }

    void Shape::measure()
    {
        switch (kind)
        {
        case Kind::Ball: bounds = { center - Vec3(radius), center + Vec3(radius) }; return;
        case Kind::Capsule:
        {
            const Vec3 t = axes[1] * halfHeight;
            const Vec3 e{ std::abs(t.x) + radius, std::abs(t.y) + radius, std::abs(t.z) + radius };
            bounds = { center - e, center + e };
            return;
        }
        case Kind::Hull:
        {
            bounds = { Vec3(1e30f), Vec3(-1e30f) };
            for (const Vec3& p : hull->points) { const Vec3 w = origin + out(p); bounds.min = Vec3::min(bounds.min, w); bounds.max = Vec3::max(bounds.max, w); }
            return;
        }
        case Kind::Box:
        case Kind::Mesh:
        {
            Vec3 c = center, h = half;
            if (kind == Kind::Mesh)
            {
                const Vec3 a = mesh->bounds.min * scale, b = mesh->bounds.max * scale;
                c = origin + out((a + b) * 0.5f);
                h = Vec3::max(a, b) - (a + b) * 0.5f;
            }
            Vec3 e{};
            for (i32 i = 0; i < 3; ++i) e[i] = std::abs(axes[0][i]) * h.x + std::abs(axes[1][i]) * h.y + std::abs(axes[2][i]) * h.z;
            bounds = { c - e, c + e };
            return;
        }
        }
    }

    f32 Shape::thinnest() const noexcept
    {
        switch (kind)
        {
        case Kind::Ball:
        case Kind::Capsule: return radius;
        case Kind::Box: return (std::min)({ half.x, half.y, half.z });
        case Kind::Hull:
        {
            f32 least = 1e30f;
            for (const ConvexHull::Face& f : hull->faces) least = (std::min)(least, f.offset - Vec3::dot(f.normal, hull->center));
            return (std::max)(least, 0.001f);
        }
        default: return 1e30f;
        }
    }

    u32 gather(const Vec3* points, const Vec3* normals, const f32* gaps, u32 n, Manifold (&out)[kMostManifolds])
    {
        static thread_local Gathered all;
        all.count = 0;
        for (u32 i = 0; i < n; ++i) all.add(normals[i], points[i], gaps[i]);
        return all.finish(out);
    }

    u32 collide(const Shape& a, const Shape& b, f32 margin, Manifold (&out)[kMostManifolds], f32 sink)
    {
        using enum Shape::Kind;
        if (a.fromAbove || b.fromAbove)  // T25.7
        {
            if (sink < 0.0f) return 0;
            Shape sa = a, sb = b;
            sa.fromAbove = sb.fromAbove = false;
            const u32 n = collide(sa, sb, margin, out, sink);
            u32 kept = 0;
            for (u32 i = 0; i < n; ++i)
            {
                bool holds = (b.fromAbove ? out[i].normal.y : -out[i].normal.y) > 0.7f;
                for (u32 k = 0; k < out[i].count; ++k) holds &= out[i].gaps[k] >= -sink;
                if (!holds) continue;
                if (kept != i) out[kept] = out[i];
                out[kept++].fromAbove = true;
            }
            return kept;
        }
        if (a.kind == Mesh && b.kind == Mesh) return 0;
        const bool roundA = a.kind == Ball || a.kind == Capsule, roundB = b.kind == Ball || b.kind == Capsule;
        const auto turn = [&](u32 n) { for (u32 i = 0; i < n; ++i) out[i].normal = -out[i].normal; return n; };
        for (Manifold& m : out) m.fromAbove = false;
        if (b.kind == Mesh) return collideWithMesh(a, b, margin, out, sink);
        if (a.kind == Mesh) return turn(collideWithMesh(b, a, margin, out, sink));
        if (roundA && roundB) return collideCapsules(a, b, margin, out[0]);
        if (a.kind == Box && b.kind == Box) return collideBoxes(a, b, margin, out[0]);
        if (roundB) return turn(collide(b, a, margin, out));
        Vec3 n{}, points[kMostClip];
        f32 gaps[kMostClip];
        u32 count = 0;
        PolyStore sa, sb;
        if (roundA)
        {
            if (a.kind == Ball)
            {
                const Nearest c = nearest(b, a.center, a.radius + margin);
                if (c.distance > a.radius + margin) return 0;
                out[0].normal    = c.normal;
                out[0].count     = 1;
                out[0].gaps[0]   = c.distance - a.radius;
                out[0].points[0] = c.point + c.normal * (out[0].gaps[0] * 0.5f);
                return 1;
            }
            const Vec3 tip = a.axes[1] * a.halfHeight;
            count = collideCapsulePoly(a.center - tip, a.center + tip, a.radius, polyOf(b, sb), margin, n, points, gaps);
        }
        else count = collidePolys(polyOf(a, sa), polyOf(b, sb), margin, n, points, gaps);
        if (!count) return 0;
        choose(n, points, gaps, count, out[0]);
        return 1;
    }

    Nearest nearest(const Shape& s, const Vec3& from, f32 reach)
    {
        Nearest r;
        const auto round = [&](const Vec3& c) {
            const Vec3 d = from - c;
            const f32 l = d.length();
            r.normal   = l > 1e-6f ? d / l : Vec3{ 0, 1, 0 };
            r.distance = l - s.radius;
            r.point    = c + r.normal * s.radius;
        };
        switch (s.kind)
        {
        case Shape::Kind::Ball: round(s.center); break;
        case Shape::Kind::Capsule: { const Vec3 t = s.axes[1] * s.halfHeight; round(nearestOnSegment(from, s.center - t, s.center + t)); break; }
        case Shape::Kind::Box:
        {
            const Vec3 l = s.in(from - s.center), c = Vec3::max(-s.half, Vec3::min(l, s.half)), d = l - c;
            if (const f32 len = d.length(); len > 1e-6f) { r.distance = len; r.normal = s.out(d / len); r.point = s.center + s.out(c); break; }
            i32 axis = 0;
            f32 least = 1e30f;
            for (i32 i = 0; i < 3; ++i) if (const f32 in = s.half[i] - std::abs(l[i]); in < least) { least = in; axis = i; }
            r.normal   = s.axes[axis] * (l[axis] >= 0.0f ? 1.0f : -1.0f);
            r.distance = -least;
            r.point    = from + r.normal * least;
            break;
        }
        case Shape::Kind::Hull: { PolyStore st; r = nearestOnPoly(polyOf(s, st), from); break; }
        case Shape::Kind::Mesh:
        {
            PolyStore st;
            f32 far_ = (std::min)(reach, (s.bounds.max - s.bounds.min).length() + (from - (s.bounds.min + s.bounds.max) * 0.5f).length());
            for (f32 look = (std::min)(far_, 1.0f); ; look = (std::min)(look * 4.0f, far_))  // a small box first
            {
                s.mesh->tree.query(intoMesh(s, { from, from }, look), [&](u32 t) {
                    const Triangle tri = triangleOf(s, t);
                    const Poly p = polyOf(tri.p, tri.normal, st);
                    const Vec3 on = from - tri.normal * (Vec3::dot(tri.normal, from) - st.offsets[0]);
                    Nearest n = nearestOnPoly(p, from);
                    if (n.distance <= 0.0f) n = { on, tri.normal, 0.0f };
                    if (n.distance < std::abs(r.distance)) { r = n; if (Vec3::dot(tri.normal, from) < st.offsets[0]) { r.distance = -n.distance; r.normal = tri.normal; } }
                });
                if (std::abs(r.distance) <= look || look >= far_) break;
            }
            break;
        }
        }
        return r;
    }

    bool cast(const Shape& s, const Vec3& from, const Vec3& way, f32 radius, f32& reach, Vec3& normal)
    {
        if (s.kind == Shape::Kind::Mesh)
        {
            const Vec3 o = s.in(from - s.origin) / s.scale, d = s.in(way) / s.scale;
            bool hit = false;
            const f32 fat = radius / (std::max)((std::min)({ std::abs(s.scale.x), std::abs(s.scale.y), std::abs(s.scale.z) }), 1e-6f);
            PolyStore st;
            s.mesh->tree.ray(o, d, reach, fat, [&](u32 t, f32& best) {
                const Triangle tri = triangleOf(s, t);
                const f32 toward = Vec3::dot(tri.normal, way), above = Vec3::dot(tri.normal, from - tri.p[0]);
                if (toward >= 0.0f || above < 0.0f) return;
                const f32 at = (radius - above) / toward;  // where the ball meets the plane
                if (at > best) return;
                const f32 begin = (std::max)(at, 0.0f);
                const Vec3 p = from + way * begin - tri.normal * (std::min)(radius, above);
                bool in = true;
                for (u32 i = 0; i < 3 && in; ++i) in = Vec3::dot(p - tri.p[i], Vec3::cross(tri.p[(i + 1) % 3] - tri.p[i], tri.normal)) <= 1e-7f;
                if (in) { best = begin; normal = tri.normal; hit = true; return; }
                if (radius <= 0.0f) return;
                // A side or a corner first: step up to it
                const Poly poly = polyOf(tri.p, tri.normal, st);
                f32 now = begin;
                for (u32 i = 0; i < 24; ++i)
                {
                    const Nearest n = nearestOnPoly(poly, from + way * now);
                    const f32 left = n.distance - radius, closing = -Vec3::dot(n.normal, way);
                    if (left < 1e-4f) { if (closing > 0.0f && now < best) { best = now; normal = n.normal; hit = true; } return; }
                    if (closing <= 1e-5f) return;
                    now += left / closing;
                    if (now > best) return;
                }
            });
            return hit;
        }
        if (s.kind == Shape::Kind::Ball || (s.kind == Shape::Kind::Box && radius <= 0.0f))
        {
            f32 t = 0.0f;
            if (s.kind == Shape::Kind::Ball)
            {
                const Ray ray{ from, way };
                if ((from - s.center).lengthSq() <= (s.radius + radius) * (s.radius + radius)) return false;
                if (!ray.intersectSphere(s.center, s.radius + radius, t) || t >= reach) return false;
                reach  = t;
                normal = (ray.at(t) - s.center).normalized();
                return true;
            }
            const Ray ray{ s.in(from - s.center), s.in(way) };
            if (!ray.intersectAABB({ -s.half, s.half }, t) || t >= reach) return false;
            if (t <= 0.0f && std::abs(ray.origin.x) < s.half.x && std::abs(ray.origin.y) < s.half.y && std::abs(ray.origin.z) < s.half.z) return false;  // from inside, as for all other shapes
            const Vec3 p = ray.at(t);
            f32 least = 1e30f;
            i32 axis = 0;
            for (i32 i = 0; i < 3; ++i) if (const f32 d = std::abs(s.half[i] - std::abs(p[i])); d < least) { least = d; axis = i; }
            reach  = t;
            normal = s.axes[axis] * (p[axis] >= 0.0f ? 1.0f : -1.0f);
            return true;
        }
        if (s.kind == Shape::Kind::Hull && radius <= 0.0f)
        {
            const Vec3 o = s.in(from - s.origin), d = s.in(way);
            f32 in = 0.0f, out_ = reach;
            const ConvexHull::Face* entered = nullptr;
            for (const ConvexHull::Face& f : s.hull->faces)
            {
                const f32 dist = f.offset - Vec3::dot(f.normal, o), v = Vec3::dot(f.normal, d);
                if (std::abs(v) < 1e-9f) { if (dist < 0.0f) return false; continue; }
                const f32 t = dist / v;
                if (v < 0.0f) { if (t > in) { in = t; entered = &f; } }
                else out_ = (std::min)(out_, t);
                if (in > out_) return false;
            }
            if (!entered || in >= reach) return false;
            reach  = in;
            normal = s.out(entered->normal);
            return true;
        }
        // Step by the distance to it: never past it, and there after a few steps.
        f32 now = 0.0f;
        for (u32 i = 0; i < 48; ++i)
        {
            const Nearest n = nearest(s, from + way * now);
            const f32 left = n.distance - radius, closing = -Vec3::dot(n.normal, way);
            if (left < 1e-4f)
            {
                if ((now == 0.0f && left < -1e-3f) || closing <= 0.0f || now >= reach) return false;
                reach  = now;
                normal = n.normal;
                return true;
            }
            if (closing <= 1e-5f) return false;
            now += left / closing;
            if (now >= reach) return false;
        }
        return false;
    }

    bool castShape(const Shape& moving, const Vec3& way, const Shape& other, f32& share, Vec3& point, Vec3& normal)
    {
        const f32 length = way.length();
        Shape s = moving;
        const auto put = [&](f32 at) { s.center = moving.center + way * at; s.origin = moving.origin + way * at; s.bounds = { moving.bounds.min + way * at, moving.bounds.max + way * at }; };
        Manifold m[kMostManifolds];
        const auto deepest = [&](f32 margin) {
            const u32 n = collide(s, other, margin, m);
            f32 gap = 1e30f;
            for (u32 i = 0; i < n; ++i) for (u32 k = 0; k < m[i].count; ++k) if (m[i].gaps[k] < gap) { gap = m[i].gaps[k]; point = m[i].points[k]; normal = m[i].normal; }
            return gap;
        };
        // Steps no longer than what cannot jump over anything, then halves.
        const f32 thin = (std::max)((std::min)(moving.thinnest(), other.thinnest()), 0.01f);
        const u32 steps = std::clamp(static_cast<u32>(std::ceil(length / thin)), 1u, 256u);
        f32 before = 0.0f;
        for (u32 i = 0; i <= steps; ++i)
        {
            const f32 at = static_cast<f32>(i) / static_cast<f32>(steps);
            if (at > share) return false;
            put(at);
            if (deepest(0.0f) > 0.0f) { before = at; continue; }
            f32 low = before, high = at;
            for (u32 k = 0; k < 12 && i > 0; ++k)
            {
                const f32 mid = (low + high) * 0.5f;
                put(mid);
                (deepest(0.0f) > 0.0f ? low : high) = mid;
            }
            put(high);
            (void)deepest(0.001f);
            share = high;
            return true;
        }
        return false;
    }
}
