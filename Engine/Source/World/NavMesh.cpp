// =====================================================================================
// T24.1: building the tiles of the navigation mesh, and questions about it.
//
// Rasterising into columns of spans, the clearance above and around them and tiles that
// are built apart follow the published idea of Recast (Mononen, "Recast: Navigation Mesh
// Generation"); no code of it is used. In place of contours and triangles the walkable
// cells are joined into rectangles that lie on a plane: portals, heights and the test
// whether something is inside stay trivial, and open ground is a few polygons per tile.
// =====================================================================================

#include "NavMesh.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace acheron::world::nav
{
    namespace
    {
        constexpr u32 kNone = 0xffffffffu;
        constexpr f32 kFlat = 0.1f;          // how far the ground may leave the plane of its polygon (m)
        constexpr u32 kSpansPerColumn = 8;

        struct Span { f32 bottom{ 0 }, top{ 0 }; bool walk{ false }; f32 riser{ 0 }; };  // riser: a steep triangle; ground this much lower in the same cell can still be stood on
        struct Column { std::array<Span, kSpansPerColumn> s; u32 count{ 0 }; bool all{ false }; };  // all: when it is full, spans are joined rather than left out

        // Sorts and joins what overlaps. The highest top decides whether one can stand on it.
        void tidy(Column& c)
        {
            std::sort(c.s.begin(), c.s.begin() + c.count, [](const Span& a, const Span& b) { return a.bottom < b.bottom; });
            u32 n = 0;
            for (u32 i = 0; i < c.count; ++i)
            {
                const Span s = c.s[i];
                if (n == 0 || s.bottom > c.s[n - 1].top + 0.02f) { c.s[n++] = s; continue; }
                Span& below = c.s[n - 1];
                if (s.top > below.top + 0.02f)
                {
                    below.walk  = s.walk || (below.walk && s.top - below.top <= s.riser);  // T25.1: the front of a step
                    below.riser = s.riser;
                }
                else if (s.top > below.top - (std::max)(0.02f, below.riser)) below.walk |= s.walk;
                below.top = (std::max)(below.top, s.top);
            }
            c.count = n;
        }
        void add(Column& c, f32 bottom, f32 top, bool walk, f32 riser = 0.0f)
        {
            if (c.count == kSpansPerColumn) tidy(c);
            if (c.count < kSpansPerColumn) c.s[c.count++] = { bottom, (std::max)(top, bottom + 0.02f), walk, riser };
            else if (c.all)  // T26.6: the two with the smallest gap between them become one
            {
                u32 near1 = 1;
                for (u32 i = 2; i < c.count; ++i) if (c.s[i].bottom - c.s[i - 1].top < c.s[near1].bottom - c.s[near1 - 1].top) near1 = i;
                c.s[near1 - 1].top = c.s[near1].top;
                for (u32 i = near1; i + 1 < c.count; ++i) c.s[i] = c.s[i + 1];
                c.s[c.count - 1] = { bottom, (std::max)(top, bottom + 0.02f), walk, riser };
                tidy(c);
            }
        }

        // The cells of a tile with a strip around it. Kept per thread: a tile needs some megabytes for a moment.
        struct Grid
        {
            u32 side{ 0 };          // cells per side with the strip
            i32 border{ 0 };
            f32 cs{ 0 };
            std::vector<Column> columns;
            struct Stand { f32 top{ 0 }; u32 cell{ 0 }, poly{ kNone }; u16 area{ 0 }; bool keep{ true }; };
            std::vector<Stand> stands;   // walkable spans, column by column
            std::vector<u32> first;      // of a column, side * side + 1
            std::vector<f32> corner;

            [[nodiscard]] f32 at(u32 i) const noexcept { return (static_cast<f32>(static_cast<i32>(i) - border) + 0.5f) * cs; }  // a cell's middle
            // The stand next to `s` in cell (x, z) that a step leads to, or none.
            [[nodiscard]] u32 beside(f32 top, u32 x, u32 z, f32 climb) const
            {
                const u32 c = z * side + x;
                u32 best = kNone;
                f32 away = climb;
                for (u32 i = first[c]; i < first[c + 1]; ++i)
                    if (stands[i].keep && std::abs(stands[i].top - top) <= away) { away = std::abs(stands[i].top - top); best = i; }
                return best;
            }
        };

        void rasterGround(Grid& g, const TileInput& in)
        {
            if (in.ground.empty() && !in.store) return;
            const u32 n = g.side + 1;
            g.corner.resize(static_cast<usize>(n) * n);
            constexpr f32 kNoGround = std::numeric_limits<f32>::quiet_NaN();
            const f32 before = -static_cast<f32>(g.border) * g.cs, after = static_cast<f32>(static_cast<i32>(g.side) - g.border) * g.cs;
            const bool holes = in.store && in.store->holesIn(in.origin.x + before - in.storeCorner.x, in.origin.z + before - in.storeCorner.z,
                                                             in.origin.x + after - in.storeCorner.x, in.origin.z + after - in.storeCorner.z);  // T26.10
            for (u32 z = 0; z < n; ++z)
                for (u32 x = 0; x < n; ++x)
                {
                    const f32 px = static_cast<f32>(static_cast<i32>(x) - g.border) * g.cs, pz = static_cast<f32>(static_cast<i32>(z) - g.border) * g.cs;
                    f32 h = kNoGround;
                    if (in.store)
                    {
                        const f64 wx = in.origin.x + px - in.storeCorner.x, wz = in.origin.z + pz - in.storeCorner.z, size = in.store->worldSize();
                        if (wx >= 0.0 && wz >= 0.0 && wx <= size && wz <= size && !(holes && in.store->hole(wx, wz))) h = static_cast<f32>(in.storeCorner.y - in.origin.y) + in.store->height(wx, wz);
                    }
                    else
                    {
                        const f32 fx = (px - in.groundX) / in.groundStep, fz = (pz - in.groundZ) / in.groundStep;
                        const f32 w = static_cast<f32>(in.groundWidth - 1), d = static_cast<f32>(in.groundDepth - 1);
                        if (fx >= -1e-3f && fz >= -1e-3f && fx <= w + 1e-3f && fz <= d + 1e-3f)
                        {
                            const u32 ix = (std::min)(static_cast<u32>((std::max)(fx, 0.0f)), in.groundWidth - 2), iz = (std::min)(static_cast<u32>((std::max)(fz, 0.0f)), in.groundDepth - 2);
                            const f32 tx = fx - static_cast<f32>(ix), tz = fz - static_cast<f32>(iz);
                            const f32* r = &in.ground[static_cast<usize>(iz) * in.groundWidth + ix];
                            const f32 a = r[0] + (r[1] - r[0]) * tx, b = r[in.groundWidth] + (r[in.groundWidth + 1] - r[in.groundWidth]) * tx;
                            h = a + (b - a) * tz;
                        }
                    }
                    g.corner[static_cast<usize>(z) * n + x] = h;
                }
            for (u32 z = 0; z < g.side; ++z)
                for (u32 x = 0; x < g.side; ++x)
                {
                    const f32* a = &g.corner[static_cast<usize>(z) * n + x];
                    const f32 h00 = a[0], h10 = a[1], h01 = a[n], h11 = a[n + 1], h = (h00 + h10 + h01 + h11) * 0.25f;
                    if (!std::isfinite(h)) continue;
                    const f32 dx = (h10 + h11 - h00 - h01) * 0.5f / g.cs, dz = (h01 + h11 - h00 - h10) * 0.5f / g.cs;
                    add(g.columns[static_cast<usize>(z) * g.side + x], in.air ? -1e6f : h - 0.2f, in.air ? (std::max)({ h00, h10, h01, h11 }) : h, 1.0f / std::sqrt(1.0f + dx * dx + dz * dz) >= in.minNormalY);
                }
        }

        // T25.1: a hull, column by column between its faces
        void rasterHull(Grid& g, const TileInput& in, const NavShape& c)
        {
            const physics::ConvexHull& hull = *c.hull;
            AABB box{ Vec3(1e30f), Vec3(-1e30f) };
            for (const Vec3& p : hull.points) { const Vec3 w = c.center + c.rotation.rotate(p); box.min = Vec3::min(box.min, w); box.max = Vec3::max(box.max, w); }
            const f32 thin = g.cs * 0.5f + 2e-3f;  // as wide as a cell at least, see rasterShape
            struct Side { Vec3 n; f32 d; };
            std::vector<Side> sides;
            for (const physics::ConvexHull::Face& f : hull.faces) { const Vec3 n = c.rotation.rotate(f.normal); sides.push_back({ n, f.offset + Vec3::dot(n, c.center) + (std::abs(n.y) < 0.4f ? thin * 0.5f : 0.0f) }); }
            const auto cell = [&](f32 v) { return static_cast<i32>(std::floor(v / g.cs)) + g.border; };
            const i32 last = static_cast<i32>(g.side) - 1;
            for (i32 z = (std::max)(cell(box.min.z), 0); z <= (std::min)(cell(box.max.z), last); ++z)
                for (i32 x = (std::max)(cell(box.min.x), 0); x <= (std::min)(cell(box.max.x), last); ++x)
                {
                    const f32 px = g.at(static_cast<u32>(x)), pz = g.at(static_cast<u32>(z));
                    f32 lo = box.min.y, hi = box.max.y, lies = 1.0f;
                    for (const Side& s : sides)
                    {
                        const f32 left = s.d - s.n.x * px - s.n.z * pz;
                        if (std::abs(s.n.y) < 1e-4f) { if (left < 0.0f) hi = -1e30f; continue; }
                        const f32 y = left / s.n.y;
                        if (s.n.y > 0.0f) { if (y < hi) { hi = y; lies = s.n.y; } }
                        else lo = (std::max)(lo, y);
                    }
                    if (hi > lo) add(g.columns[static_cast<usize>(z) * g.side + static_cast<usize>(x)], lo, hi, lies >= in.minNormalY);
                }
        }

        // Triangles, each cut to the cells it lies over: from the lowest to the highest place in the cell (as Recast by Mononen does it).
        void rasterMesh(Grid& g, const TileInput& in, const NavShape& c)
        {
            const physics::CollisionMesh& mesh = *c.mesh;
            const f32 low = g.at(0) - g.cs, high = g.at(g.side - 1) + g.cs;
            // The tile in the space of the mesh
            AABB look{ Vec3(1e30f), Vec3(-1e30f) };
            const Quat inv = c.rotation.conjugate();
            for (u32 i = 0; i < 8; ++i)
            {
                const Vec3 p = inv.rotate(Vec3{ (i & 1) ? high : low, (i & 2) ? 1e5f : -1e5f, (i & 4) ? high : low } - c.center) / c.half;
                look.min = Vec3::min(look.min, p);
                look.max = Vec3::max(look.max, p);
            }
            const bool turned = c.half.x * c.half.y * c.half.z < 0.0f;
            const auto cut = [](const Vec3* from, u32 n, Vec3* to, i32 axis, f32 at, bool above) {
                u32 kept = 0;
                for (u32 i = 0; i < n; ++i)
                {
                    const Vec3 &p = from[i], &q = from[(i + 1) % n];
                    const f32 dp = above ? at - p[axis] : p[axis] - at, dq = above ? at - q[axis] : q[axis] - at;
                    if (dp <= 0.0f) to[kept++] = p;
                    if ((dp < 0.0f && dq > 0.0f) || (dp > 0.0f && dq < 0.0f)) to[kept++] = p + (q - p) * (dp / (dp - dq));
                }
                return kept;
            };
            const auto cell = [&](f32 v) { return static_cast<i32>(std::floor(v / g.cs)) + g.border; };
            const i32 last = static_cast<i32>(g.side) - 1;
            mesh.tree.query(look, [&](u32 t) {
                Vec3 p[3];
                for (u32 i = 0; i < 3; ++i) p[i] = c.center + c.rotation.rotate(mesh.points[mesh.indices[t * 3 + i]] * c.half);
                Vec3 n = Vec3::cross(p[1] - p[0], p[2] - p[0]).normalized();
                if (turned) n = -n;
                const Vec3 a = Vec3::min(Vec3::min(p[0], p[1]), p[2]), b = Vec3::max(Vec3::max(p[0], p[1]), p[2]);
                for (i32 z = (std::max)(cell(a.z), 0); z <= (std::min)(cell(b.z), last); ++z)
                {
                    Vec3 r1[8], row[8];
                    const f32 z0 = g.at(static_cast<u32>(z)) - g.cs * 0.5f;
                    const u32 n1 = cut(p, 3, r1, 2, z0, true), nr = cut(r1, n1, row, 2, z0 + g.cs, false);
                    if (nr < 3) continue;
                    for (i32 x = (std::max)(cell(a.x), 0); x <= (std::min)(cell(b.x), last); ++x)
                    {
                        Vec3 c1[10], poly[12];
                        const f32 x0 = g.at(static_cast<u32>(x)) - g.cs * 0.5f;
                        const u32 n2 = cut(row, nr, c1, 0, x0, true), np = cut(c1, n2, poly, 0, x0 + g.cs, false);
                        if (np < 3) continue;
                        f32 lo = 1e30f, hi = -1e30f;
                        for (u32 i = 0; i < np; ++i) { lo = (std::min)(lo, poly[i].y); hi = (std::max)(hi, poly[i].y); }
                        const bool walk = n.y >= in.minNormalY;
                        // What looks down is a ceiling; what looks up has something below it
                        add(g.columns[static_cast<usize>(z) * g.side + static_cast<usize>(x)], walk ? (std::min)(lo, hi - 0.05f) : lo, walk ? (lo + hi) * 0.5f : hi, walk, walk ? 0.0f : in.maxClimb);
                    }
                }
            });
        }

        void rasterShape(Grid& g, const TileInput& in, const NavShape& c)
        {
            if (c.hull) { rasterHull(g, in, c); return; }
            if (c.mesh) { rasterMesh(g, in, c); return; }
            // Something thinner than a cell must not slip between the middles of two cells.
            const f32 thin = g.cs * 0.5f + 2e-3f;
            const Vec3 ax = c.rotation.rotate({ 1, 0, 0 }), ay = c.rotation.rotate({ 0, 1, 0 }), az = c.rotation.rotate({ 0, 0, 1 });
            const f32 radius = in.air ? c.radius + thin * 1.42f : (std::max)(c.radius, thin * 1.42f), shaft = (std::max)(c.height * 0.5f - c.radius, 0.0f);
            Vec3 half = c.half, reach{};
            if (c.shape == 0)
            {
                if (std::abs(ax.y) < 0.9f) half.x = (std::max)(half.x, thin);
                if (std::abs(ay.y) < 0.9f) half.y = (std::max)(half.y, thin);
                if (std::abs(az.y) < 0.9f) half.z = (std::max)(half.z, thin);
                if (in.air) half = c.half + Vec3{ std::abs(ax.x) + std::abs(ax.z), std::abs(ay.x) + std::abs(ay.z), std::abs(az.x) + std::abs(az.z) } * thin;  // T26.6: whatever of a cell it touches
                reach = { std::abs(ax.x) * half.x + std::abs(ay.x) * half.y + std::abs(az.x) * half.z, 0, std::abs(ax.z) * half.x + std::abs(ay.z) * half.y + std::abs(az.z) * half.z };
            }
            else reach = { radius + (c.shape == 2 ? std::abs(ay.x) * shaft : 0.0f), 0, radius + (c.shape == 2 ? std::abs(ay.z) * shaft : 0.0f) };

            const auto cell = [&](f32 v) { return static_cast<i32>(std::floor(v / g.cs)) + g.border; };
            const i32 last = static_cast<i32>(g.side) - 1;
            const i32 x0 = (std::max)(cell(c.center.x - reach.x), 0), x1 = (std::min)(cell(c.center.x + reach.x), last);
            const i32 z0 = (std::max)(cell(c.center.z - reach.z), 0), z1 = (std::min)(cell(c.center.z + reach.z), last);
            const Quat inv = c.rotation.conjugate();
            const Vec3 up = inv.rotate({ 0, 1, 0 });

            for (i32 z = z0; z <= z1; ++z)
                for (i32 x = x0; x <= x1; ++x)
                {
                    Column& col = g.columns[static_cast<usize>(z) * g.side + static_cast<usize>(x)];
                    const f32 px = g.at(static_cast<u32>(x)) - c.center.x, pz = g.at(static_cast<u32>(z)) - c.center.z;
                    if (c.shape == 0)
                    {
                        const Vec3 o = inv.rotate({ px, 0, pz });
                        f32 lo = -1e30f, hi = 1e30f, lies = 0.0f;  // lies: how much the face on top looks up
                        for (i32 a = 0; a < 3; ++a)
                        {
                            if (std::abs(up[a]) < 1e-5f) { if (std::abs(o[a]) > half[a] - 1e-3f) hi = -1e30f; continue; }
                            const f32 t0 = (-half[a] - o[a]) / up[a], t1 = (half[a] - o[a]) / up[a];
                            lo = (std::max)(lo, (std::min)(t0, t1));
                            if ((std::max)(t0, t1) < hi) { hi = (std::max)(t0, t1); lies = std::abs(up[a]); }
                        }
                        if (hi > lo) add(col, c.center.y + lo, c.center.y + hi, lies >= in.minNormalY);
                        continue;
                    }
                    // A ball, or balls along the shaft of a capsule close enough to look like one.
                    const u32 balls = c.shape == 1 || shaft <= 0.0f ? 1u : (std::min)(2u + static_cast<u32>(2.0f * shaft / (radius * 0.5f)), 24u);
                    f32 lo = 1e30f, hi = -1e30f, rise = 0;
                    for (u32 b = 0; b < balls; ++b)
                    {
                        const f32 s = balls == 1 ? 0.0f : -shaft + 2.0f * shaft * static_cast<f32>(b) / static_cast<f32>(balls - 1);
                        const f32 dx = px - ay.x * s, dz = pz - ay.z * s, d2 = radius * radius - dx * dx - dz * dz;
                        if (d2 <= 0.0f) continue;
                        const f32 h = std::sqrt(d2);
                        lo = (std::min)(lo, ay.y * s - h);
                        if (ay.y * s + h > hi) { hi = ay.y * s + h; rise = h / radius; }
                    }
                    if (hi > lo) add(col, c.center.y + lo, c.center.y + hi, rise >= in.minNormalY);
                }
        }

        // Where an agent can stand: high enough above, and its middle at least its radius away from walls and drops.
        void findStands(Grid& g, const TileInput& in)
        {
            g.stands.clear();
            g.first.assign(static_cast<usize>(g.side) * g.side + 1, 0);
            for (u32 c = 0; c < g.side * g.side; ++c)
            {
                g.first[c] = static_cast<u32>(g.stands.size());
                Column& col = g.columns[c];
                tidy(col);
                for (u32 i = 0; i < col.count; ++i)
                    if (col.s[i].walk && (i + 1 == col.count || col.s[i + 1].bottom - col.s[i].top >= in.agentHeight)) g.stands.push_back({ col.s[i].top, c });
            }
            g.first[static_cast<usize>(g.side) * g.side] = static_cast<u32>(g.stands.size());

            const f32 cells = in.agentRadius / g.cs - 1e-3f;
            const i32 reach = static_cast<i32>(std::ceil(cells + 0.5f)), side = static_cast<i32>(g.side);
            std::vector<u8> gone(g.stands.size(), 0);
            constexpr i32 kX[4] = { -1, 1, 0, 0 }, kZ[4] = { 0, 0, -1, 1 };
            for (const Grid::Stand& s : g.stands)
            {
                const i32 x = static_cast<i32>(s.cell % g.side), z = static_cast<i32>(s.cell / g.side);
                for (u32 d = 0; d < 4; ++d)
                {
                    const i32 bx = x + kX[d], bz = z + kZ[d];
                    if (bx < 0 || bz < 0 || bx >= side || bz >= side) continue;  // the strip is wide enough for the tile itself
                    if (g.beside(s.top, static_cast<u32>(bx), static_cast<u32>(bz), in.maxClimb) != kNone) continue;
                    for (i32 qz = (std::max)(bz - reach, 0); qz <= (std::min)(bz + reach, side - 1); ++qz)
                        for (i32 qx = (std::max)(bx - reach, 0); qx <= (std::min)(bx + reach, side - 1); ++qx)
                        {
                            const f32 dx = (std::max)(static_cast<f32>(std::abs(qx - bx)) - 0.5f, 0.0f), dz = (std::max)(static_cast<f32>(std::abs(qz - bz)) - 0.5f, 0.0f);
                            if (dx * dx + dz * dz >= cells * cells) continue;
                            // As far up or down as steps lead on this short way, but never to another floor (T25.1: the hollow inside of a mesh).
                            const f32 near_ = (std::min)(in.maxClimb * static_cast<f32>(std::abs(qx - x) + std::abs(qz - z)), in.agentHeight * 0.5f) + 0.02f;
                            const u32 c = static_cast<u32>(qz) * g.side + static_cast<u32>(qx);
                            for (u32 i = g.first[c]; i < g.first[c + 1]; ++i)
                                if (std::abs(g.stands[i].top - s.top) <= near_) gone[i] = 1;
                        }
                }
            }
            for (usize i = 0; i < gone.size(); ++i) g.stands[i].keep = !gone[i];

            for (usize a = 0; a < in.areas.size(); ++a)
            {
                const NavArea& area = in.areas[a];
                const Quat inv = area.rotation.conjugate();
                for (Grid::Stand& s : g.stands)
                {
                    if (!s.keep) continue;
                    const Vec3 p = inv.rotate(Vec3{ g.at(s.cell % g.side), s.top, g.at(s.cell / g.side) } - area.center);
                    if (std::abs(p.x) > area.half.x || std::abs(p.y) > area.half.y + 0.2f || std::abs(p.z) > area.half.z) continue;
                    if (area.blocked) s.keep = false;
                    else s.area = static_cast<u16>(a + 1);
                }
            }
        }

        // A run of heights stays on a line as long as some slope passes within kFlat of all of them.
        struct Slope
        {
            f32 lo{ -1e30f }, hi{ 1e30f };
            bool take(f32 rise, f32 way)
            {
                const f32 a = (std::max)(lo, (rise - kFlat) / way), b = (std::min)(hi, (rise + kFlat) / way);
                if (a > b) return false;
                lo = a;
                hi = b;
                return true;
            }
            [[nodiscard]] f32 middle() const { return lo < -1e29f ? 0.0f : (lo <= 0.0f && hi >= 0.0f ? 0.0f : (lo + hi) * 0.5f); }
        };

        // The rectangle from `seed` that first grows along one axis, then along the other. Cells in `out`, line by line.
        struct Patch { u32 length{ 0 }, lines{ 0 }; f32 slopeAlong{ 0 }, slopeAcross{ 0 }; };
        Patch growPatch(const Grid& g, u32 seed, bool alongX, u32 end, f32 climb, std::vector<u32>& out)
        {
            out.clear();
            const Grid::Stand& s = g.stands[seed];
            const u32 sx = s.cell % g.side, sz = s.cell / g.side;
            const auto fits = [&](u32 i) { return i != kNone && g.stands[i].poly == kNone && g.stands[i].area == s.area; };
            Patch p;
            Slope along, across;
            out.push_back(seed);
            for (u32 k = 1; (alongX ? sx : sz) + k < end; ++k)
            {
                const u32 i = g.beside(g.stands[out.back()].top, alongX ? sx + k : sx, alongX ? sz : sz + k, climb);
                if (!fits(i) || !along.take(g.stands[i].top - s.top, static_cast<f32>(k) * g.cs)) break;
                out.push_back(i);
            }
            p.length = static_cast<u32>(out.size());
            p.slopeAlong = along.middle();
            for (p.lines = 1; (alongX ? sz : sx) + p.lines < end; ++p.lines)
            {
                const usize start = out.size();
                Slope next = across;
                for (u32 k = 0; k < p.length; ++k)
                {
                    const u32 i = g.beside(g.stands[out[start - p.length + k]].top, alongX ? sx + k : sx + p.lines, alongX ? sz + p.lines : sz + k, climb);
                    if (!fits(i) || (k > 0 && std::abs(g.stands[i].top - g.stands[out.back()].top) > climb) ||
                        !next.take(g.stands[i].top - s.top - p.slopeAlong * static_cast<f32>(k) * g.cs, static_cast<f32>(p.lines) * g.cs))
                    {
                        out.resize(start);
                        break;
                    }
                    out.push_back(i);
                }
                if (out.size() == start) break;
                across = next;
            }
            p.slopeAcross = across.middle();
            return p;
        }

        void makePolys(Grid& g, const TileInput& in, Tile& t)
        {
            const u32 b = static_cast<u32>(g.border), end = b + in.cells;
            std::vector<u32> wide, deep;
            for (u32 seed = 0; seed < g.stands.size(); ++seed)
            {
                Grid::Stand& s = g.stands[seed];
                const u32 x = s.cell % g.side, z = s.cell / g.side;
                if (!s.keep || s.poly != kNone || x < b || z < b || x >= end || z >= end) continue;
                const Patch px = growPatch(g, seed, true, end, in.maxClimb, wide);
                const Patch pz = growPatch(g, seed, false, end, in.maxClimb, deep);
                const bool alongX = wide.size() >= deep.size();
                const Patch& p = alongX ? px : pz;
                const u32 id = static_cast<u32>(t.polys.size());
                for (const u32 i : alongX ? wide : deep) g.stands[i].poly = id;

                Poly q;
                q.x0 = static_cast<f32>(x - b) * g.cs;
                q.z0 = static_cast<f32>(z - b) * g.cs;
                q.x1 = q.x0 + static_cast<f32>(alongX ? p.length : p.lines) * g.cs;
                q.z1 = q.z0 + static_cast<f32>(alongX ? p.lines : p.length) * g.cs;
                q.slopeX = alongX ? p.slopeAlong : p.slopeAcross;
                q.slopeZ = alongX ? p.slopeAcross : p.slopeAlong;
                q.y = s.top - (q.slopeX + q.slopeZ) * 0.5f * g.cs;
                if (s.area) q.cost = in.areas[s.area - 1u].cost;
                t.polys.push_back(q);
            }

            // Edges between two polygons that a step leads over, cell by cell, then joined to portals.
            struct Edge { u32 a, b; u8 axis; u32 line, at; f32 y; };  // axis 0: from a to b along x
            std::vector<Edge> edges;
            for (const Grid::Stand& s : g.stands)
            {
                if (s.poly == kNone) continue;
                const u32 x = s.cell % g.side, z = s.cell / g.side;
                for (u8 axis = 0; axis < 2; ++axis)
                {
                    if ((axis ? z : x) + 1 >= end) continue;
                    const u32 i = g.beside(s.top, axis ? x : x + 1, axis ? z + 1 : z, in.maxClimb);
                    if (i == kNone || g.stands[i].poly == s.poly || g.stands[i].poly == kNone) continue;
                    edges.push_back({ s.poly, g.stands[i].poly, axis, (axis ? z : x) + 1 - b, (axis ? x : z) - b, (s.top + g.stands[i].top) * 0.5f });
                }
            }
            // Is the vertex between four cells a corner of the ground? Not when one can walk around it from cell to cell.
            const auto corner = [&](u32 vx, u32 vz, f32 top) {
                const u32 a = g.beside(top, vx - 1, vz - 1, in.maxClimb), c = g.beside(top, vx, vz - 1, in.maxClimb), d = g.beside(top, vx - 1, vz, in.maxClimb), e = g.beside(top, vx, vz, in.maxClimb);
                if (a == kNone || c == kNone || d == kNone || e == kNone) return true;
                const f32 hi = (std::max)({ g.stands[a].top, g.stands[c].top, g.stands[d].top, g.stands[e].top }), lo = (std::min)({ g.stands[a].top, g.stands[c].top, g.stands[d].top, g.stands[e].top });
                return hi - lo > in.maxClimb;
            };
            std::sort(edges.begin(), edges.end(), [](const Edge& l, const Edge& r) {
                if (l.a != r.a) return l.a < r.a;
                if (l.b != r.b) return l.b < r.b;
                if (l.axis != r.axis) return l.axis < r.axis;
                if (l.line != r.line) return l.line < r.line;
                return l.at < r.at;
            });
            for (usize i = 0; i < edges.size();)
            {
                usize j = i + 1;
                while (j < edges.size() && edges[j].a == edges[i].a && edges[j].b == edges[i].b && edges[j].axis == edges[i].axis && edges[j].line == edges[i].line &&
                       edges[j].at == edges[j - 1].at + 1) ++j;
                const Edge& e = edges[i];
                const f32 line = static_cast<f32>(e.line) * g.cs, lo = static_cast<f32>(e.at) * g.cs, hi = static_cast<f32>(edges[j - 1].at + 1) * g.cs;
                const Vec3 p0 = e.axis ? Vec3{ lo, e.y, line } : Vec3{ line, e.y, lo }, p1 = e.axis ? Vec3{ hi, edges[j - 1].y, line } : Vec3{ line, edges[j - 1].y, hi };
                // Left is towards +z when walking to +x, and towards -x when walking to +z.
                const Vec3 &left = e.axis ? p0 : p1, &right = e.axis ? p1 : p0;
                const bool atLo = e.axis ? corner(e.at + b, e.line + b, e.y) : corner(e.line + b, e.at + b, e.y);
                const u32 far_ = edges[j - 1].at + 1 + b;
                const bool atHi = e.axis ? corner(far_, e.line + b, edges[j - 1].y) : corner(e.line + b, far_, edges[j - 1].y);
                const bool atLeft = e.axis ? atLo : atHi, atRight = e.axis ? atHi : atLo;
                t.links.push_back({ left, right, e.a, e.b, static_cast<u8>(e.axis ? 3 : 1), static_cast<u8>((atLeft ? 1 : 0) | (atRight ? 2 : 0)) });
                t.links.push_back({ right, left, e.b, e.a, static_cast<u8>(e.axis ? 2 : 0), static_cast<u8>((atRight ? 1 : 0) | (atLeft ? 2 : 0)) });
                i = j;
            }
            std::sort(t.links.begin(), t.links.end(), [](const Link& l, const Link& r) { return l.from != r.from ? l.from < r.from : l.to != r.to ? l.to < r.to : l.left.x + l.left.z < r.left.x + r.left.z; });
            for (u32 i = 0; i < t.links.size(); ++i)
            {
                Poly& q = t.polys[t.links[i].from];
                if (q.linkCount++ == 0) q.firstLink = i;
            }

            const f32 size = static_cast<f32>(in.cells) * g.cs;
            for (u32 i = 0; i < t.polys.size(); ++i)
            {
                Poly& q = t.polys[i];
                const auto touch = [&](u32 side, bool on, f32 lo, f32 hi, f32 yLo, f32 yHi) {
                    if (!on) return;
                    q.onBorder |= static_cast<u8>(1u << side);
                    const u32 line = side & 1u ? end : b, from = b + static_cast<u32>(std::lround(lo / g.cs)), to = b + static_cast<u32>(std::lround(hi / g.cs));
                    t.border[side].push_back({ lo, hi, yLo, yHi, i, side < 2 ? corner(line, from, yLo) : corner(from, line, yLo), side < 2 ? corner(line, to, yHi) : corner(to, line, yHi) });
                };
                touch(0, q.x0 < 1e-3f, q.z0, q.z1, q.heightAt(q.x0, q.z0), q.heightAt(q.x0, q.z1));
                touch(1, q.x1 > size - 1e-3f, q.z0, q.z1, q.heightAt(q.x1, q.z0), q.heightAt(q.x1, q.z1));
                touch(2, q.z0 < 1e-3f, q.x0, q.x1, q.heightAt(q.x0, q.z0), q.heightAt(q.x1, q.z0));
                touch(3, q.z1 > size - 1e-3f, q.x0, q.x1, q.heightAt(q.x0, q.z1), q.heightAt(q.x1, q.z1));
            }
            for (auto& side : t.border) std::sort(side.begin(), side.end(), [](const BorderSeg& l, const BorderSeg& r) { return l.lo < r.lo; });
        }
    } // namespace

    Tile buildNavTile(const TileInput& in)
    {
        Tile t;
        t.tx = in.tx;
        t.tz = in.tz;
        t.origin = in.origin;
        t.hash = in.hash;
        t.serial = in.serial;
        if (in.ground.empty() && !in.store && in.shapes.empty()) return t;

        static thread_local Grid g;
        g.border = static_cast<i32>(in.border());
        g.side = in.cells + 2 * in.border();
        g.cs = in.cellSize;
        g.columns.resize(static_cast<usize>(g.side) * g.side);
        for (Column& c : g.columns) { c.count = 0; c.all = false; }
        rasterGround(g, in);
        for (const NavShape& s : in.shapes) rasterShape(g, in, s);
        findStands(g, in);
        makePolys(g, in, t);
        return t;
    }

    void rasterSolids(const TileInput& in, SolidColumns& out)
    {
        static thread_local Grid g;
        g.border = static_cast<i32>(in.border());
        g.side = in.cells + 2 * in.border();
        g.cs = in.cellSize;
        g.columns.resize(static_cast<usize>(g.side) * g.side);
        for (Column& c : g.columns) { c.count = 0; c.all = true; }
        rasterGround(g, in);
        for (const NavShape& s : in.shapes) rasterShape(g, in, s);
        out.side = g.side;
        out.border = g.border;
        out.first.assign(1, 0);
        out.spans.clear();
        for (const Column& c : g.columns)
        {
            for (u32 i = 0; i < c.count; ++i) out.spans.push_back({ c.s[i].bottom, c.s[i].top });
            out.first.push_back(static_cast<u32>(out.spans.size()));
        }
    }

    // =====================================================================================
    // NavMesh
    // =====================================================================================
    std::vector<Link>::const_iterator NavMesh::firstAcross(const Tile& t, u32 side, u32 poly)
    {
        return std::lower_bound(t.across[side].begin(), t.across[side].end(), poly, [](const Link& l, u32 p) { return l.from < p; });
    }

    void NavMesh::join(Tile& t, u32 side)
    {
        links -= static_cast<u32>(t.across[side].size());
        t.across[side].clear();
        const Tile* n = tile(neighbour(t, side));
        if (!n) return;
        const auto yAt = [](const BorderSeg& s, f32 at) { return s.yLo + (s.yHi - s.yLo) * (at - s.lo) / (s.hi - s.lo); };
        const f32 line = (side & 1u) ? m_settings.tileSize : 0.0f;
        for (const BorderSeg& a : t.border[side])
            for (const BorderSeg& b : n->border[side ^ 1u])
            {
                if (b.lo >= a.hi) break;
                const f32 lo = (std::max)(a.lo, b.lo), hi = (std::min)(a.hi, b.hi), mid = (lo + hi) * 0.5f;
                if (hi - lo < 0.01f || std::abs(yAt(a, mid) - yAt(b, mid)) > m_settings.agentMaxClimb + 2.0f * kFlat) continue;
                const Vec3 p0 = side < 2 ? Vec3{ line, yAt(a, lo), lo } : Vec3{ lo, yAt(a, lo), line };
                const Vec3 p1 = side < 2 ? Vec3{ line, yAt(a, hi), hi } : Vec3{ hi, yAt(a, hi), line };
                const bool highIsLeft = side == 1 || side == 2;
                const bool cornerLo = (a.lo >= lo - 1e-3f && a.cornerLo) || (b.lo >= lo - 1e-3f && b.cornerLo), cornerHi = (a.hi <= hi + 1e-3f && a.cornerHi) || (b.hi <= hi + 1e-3f && b.cornerHi);
                const bool atLeft = highIsLeft ? cornerHi : cornerLo, atRight = highIsLeft ? cornerLo : cornerHi;
                t.across[side].push_back({ highIsLeft ? p1 : p0, highIsLeft ? p0 : p1, a.poly, b.poly, static_cast<u8>(side), static_cast<u8>((atLeft ? 1 : 0) | (atRight ? 2 : 0)) });
            }
        std::sort(t.across[side].begin(), t.across[side].end(), [](const Link& l, const Link& r) { return l.from != r.from ? l.from < r.from : l.to < r.to; });
        links += static_cast<u32>(t.across[side].size());
    }

    void NavMesh::remove(u32 key)
    {
        const auto it = m_tiles.find(key);
        if (it == m_tiles.end()) return;
        const std::unique_ptr<Tile> old = std::move(it->second);
        m_tiles.erase(it);
        polys -= static_cast<u32>(old->polys.size());
        links -= static_cast<u32>(old->links.size());
        for (u32 side = 0; side < 4; ++side)
        {
            links -= static_cast<u32>(old->across[side].size());
            if (const auto n = m_tiles.find(neighbour(*old, side)); n != m_tiles.end()) join(*n->second, side ^ 1u);
        }
    }

    void NavMesh::install(Tile&& t)
    {
        const u32 key = tileKey(t.tx, t.tz);
        std::unique_ptr<Tile>& place = m_tiles[key];
        if (place)
        {
            polys -= static_cast<u32>(place->polys.size());
            links -= static_cast<u32>(place->links.size());
            for (const auto& a : place->across) links -= static_cast<u32>(a.size());
        }
        place = std::make_unique<Tile>(std::move(t));
        polys += static_cast<u32>(place->polys.size());
        links += static_cast<u32>(place->links.size());
        for (u32 side = 0; side < 4; ++side)
        {
            join(*place, side);
            if (const auto n = m_tiles.find(neighbour(*place, side)); n != m_tiles.end()) join(*n->second, side ^ 1u);
        }
    }

    PolyRef NavMesh::polyAt(const DVec3& p, f32 up, f32 down) const
    {
        const u32 key = keyAt(p);
        const Tile* t = tile(key);
        if (!t) return 0;
        const f32 x = static_cast<f32>(p.x - t->origin.x), y = static_cast<f32>(p.y - t->origin.y), z = static_cast<f32>(p.z - t->origin.z);
        PolyRef best = 0;
        f32 away = 1e30f;
        for (u32 i = 0; i < t->polys.size(); ++i)
        {
            const Poly& q = t->polys[i];
            if (x < q.x0 || x > q.x1 || z < q.z0 || z > q.z1) continue;
            const f32 d = q.heightAt(x, z) - y;
            if (d > up || d < -down || std::abs(d) >= away) continue;
            away = std::abs(d);
            best = polyRef(key, i);
        }
        return best;
    }

    PolyRef NavMesh::nearest(const DVec3& p, f32 reach, f32 up, f32 down, DVec3& on) const
    {
        PolyRef best = 0;
        f32 bestD = reach * reach;
        const auto index = [&](f64 v) { return static_cast<i32>(std::floor(v / m_settings.tileSize)); };
        for (i32 tz = index(p.z - reach); tz <= index(p.z + reach); ++tz)
            for (i32 tx = index(p.x - reach); tx <= index(p.x + reach); ++tx)
            {
                const u32 key = tileKey(tx, tz);
                const Tile* t = tile(key);
                if (!t) continue;
                const f32 x = static_cast<f32>(p.x - t->origin.x), y = static_cast<f32>(p.y - t->origin.y), z = static_cast<f32>(p.z - t->origin.z);
                for (u32 i = 0; i < t->polys.size(); ++i)
                {
                    const Poly& q = t->polys[i];
                    const f32 cx = std::clamp(x, q.x0, q.x1), cz = std::clamp(z, q.z0, q.z1);
                    const f32 side = (x - cx) * (x - cx) + (z - cz) * (z - cz);
                    if (side > bestD) continue;
                    const f32 h = q.heightAt(cx, cz), dy = h - y;
                    if (dy > up || dy < -down) continue;
                    // Of two floors the one at its own height wins, also when the other is as near.
                    const f32 d = side + dy * dy * 0.05f;
                    if (d >= bestD) continue;
                    bestD = d;
                    best = polyRef(key, i);
                    on = t->origin + DVec3{ cx, h, cz };
                }
            }
        return best;
    }

    DVec3 NavMesh::closestOn(PolyRef ref, const DVec3& p) const
    {
        const Tile* t = nullptr;
        const Poly* q = poly(ref, &t);
        if (!q) return p;
        const f32 x = std::clamp(static_cast<f32>(p.x - t->origin.x), q->x0, q->x1), z = std::clamp(static_cast<f32>(p.z - t->origin.z), q->z0, q->z1);
        return t->origin + DVec3{ x, q->heightAt(x, z), z };
    }

    bool NavMesh::stillOn(PolyRef ref, const DVec3& p, f32 up, f32 down) const
    {
        const DVec3 on = closestOn(ref, p);
        if (!poly(ref)) return false;
        const f64 dy = on.y - p.y;
        return std::abs(on.x - p.x) < 0.02 && std::abs(on.z - p.z) < 0.02 && dy <= up && dy >= -down;
    }

    bool NavMesh::walk(DVec3& p, PolyRef& ref, const DVec3& way, bool slide) const
    {
        f64 rx = way.x, rz = way.z;
        bool met = false;
        for (u32 step = 0; step < 64; ++step)
        {
            const Tile* t = nullptr;
            const Poly* q = poly(ref, &t);
            if (!q) { ref = 0; return true; }
            f64 x = std::clamp(p.x - t->origin.x, static_cast<f64>(q->x0), static_cast<f64>(q->x1));
            f64 z = std::clamp(p.z - t->origin.z, static_cast<f64>(q->z0), static_cast<f64>(q->z1));
            const f64 tx = rx > 0.0 ? (q->x1 - x) / rx : rx < 0.0 ? (q->x0 - x) / rx : 1e30, tz = rz > 0.0 ? (q->z1 - z) / rz : rz < 0.0 ? (q->z0 - z) / rz : 1e30;
            const f64 s = (std::min)({ tx, tz, 1.0 });
            x += rx * s;
            z += rz * s;
            rx *= 1.0 - s;
            rz *= 1.0 - s;
            p = t->origin + DVec3{ x, q->heightAt(static_cast<f32>(x), static_cast<f32>(z)), z };
            if (s >= 1.0) return met;

            // A way that touches a corner goes past it, whatever rounding says: 5 mm beside a portal is through it.
            bool alongX = tx <= tz;
            PolyRef next = 0;
            const auto through = [&] {
                const u8 side = alongX ? (rx > 0.0 ? 1 : 0) : (rz > 0.0 ? 3 : 2);
                f64& at = alongX ? z : x;
                f64 best = 0.005, onto = at;
                waysOut(ref, [&](PolyRef to, const Link& l, const Tile&) {
                    if (l.side != side) return;
                    const f64 a = alongX ? l.left.z : l.left.x, b = alongX ? l.right.z : l.right.x, c = std::clamp(at, (std::min)(a, b), (std::max)(a, b));
                    if (std::abs(c - at) >= best) return;
                    best = std::abs(c - at);
                    onto = c;
                    next = to;
                });
                at = onto;
            };
            through();
            // What is left of the way in this direction is rounding: it runs along the edge.
            if (f64& blocked = alongX ? rx : rz; !next && std::abs(blocked) < 0.005) { met |= std::abs(blocked) > 2e-4; blocked = 0.0; continue; }
            if (!next)
            {
                // Along an edge or over a corner: any polygon that touches this place, reached over portals that touch it, and that the way goes on in.
                const f64 l = std::hypot(rx, rz), ahead = (std::min)(l, 0.02);
                const DVec3 here = t->origin + DVec3{ x, 0, z };
                std::array<PolyRef, 12> near_{ ref };
                u32 count = 1;
                for (u32 k = 0; k < count && !next && l > 1e-6; ++k)
                    waysOut(near_[k], [&](PolyRef to, const Link& e, const Tile& from) {
                        if (next || count == near_.size() || std::find(near_.begin(), near_.begin() + count, to) != near_.begin() + count) return;
                        const DVec3 c = here - from.origin;
                        if (c.x < (std::min)(e.left.x, e.right.x) - 0.005 || c.x > (std::max)(e.left.x, e.right.x) + 0.005 || c.z < (std::min)(e.left.z, e.right.z) - 0.005 || c.z > (std::max)(e.left.z, e.right.z) + 0.005) return;
                        near_[count++] = to;
                        const Tile* there = nullptr;
                        const Poly* n = poly(to, &there);
                        const DVec3 on = here + DVec3{ rx, 0, rz } * (ahead / l) - there->origin;
                        const bool outX = on.x < n->x0 - 1e-4 || on.x > n->x1 + 1e-4, outZ = on.z < n->z0 - 1e-4 || on.z > n->z1 + 1e-4;
                        if ((outX && std::abs(rx) > 0.005) || (outZ && std::abs(rz) > 0.005)) return;
                        // Rounding only, but it must go, or it leads straight back.
                        if (std::abs(rx) < 0.005 && (on.x < n->x0 || on.x > n->x1)) rx = 0.0;
                        if (std::abs(rz) < 0.005 && (on.z < n->z0 || on.z > n->z1)) rz = 0.0;
                        next = to;
                    });
            }
            if (next)
            {
                p = t->origin + DVec3{ x, q->heightAt(static_cast<f32>(x), static_cast<f32>(z)), z };
                ref = next;
                continue;
            }
            met = true;
            if (!slide) return true;
            (alongX ? rx : rz) = 0.0;
            if (std::abs(rx) + std::abs(rz) < 1e-7) return true;
        }
        return true;
    }
} // namespace acheron::world::nav
