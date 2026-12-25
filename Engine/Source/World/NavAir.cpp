// T26.6: ways through air and water (see NavAir.h), and who flies and swims along them.
#include "NavigationImpl.h"
#include <Acheron/Core/Logger.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <numbers>

namespace acheron::world
{
    namespace nav
    {
        namespace
        {
            constexpr f32 kDeep = 1e6f;
            [[nodiscard]] i32 floorDiv(i32 a, i32 b) noexcept { return a >= 0 ? a / b : -((-a + b - 1) / b); }
            [[nodiscard]] u64 idOf(u32 tile, i32 root, u32 x, u32 y, u32 z, u32 level) noexcept
            {
                return (static_cast<u64>(tile) << 32) | (static_cast<u64>(static_cast<u32>(root + 128) & 0xffu) << 24) | (static_cast<u64>(level) << 18) | (x << 12) | (y << 6) | z;
            }
        }

        AirLayer airLayer(u32 layer) noexcept
        {
            constexpr AirLayer kSizes[kAirSizes] = { { 0.5f, 64 }, { 1.0f, 64 }, { 2.0f, 32 }, { 4.0f, 16 } };
            AirLayer l = kSizes[layer % kAirSizes];
            l.water = layer >= kAirSizes;
            return l;
        }
        u32 airLayerOf(f32 radius, bool water) noexcept
        {
            u32 i = 0;
            while (i + 1 < kAirSizes && radius > airLayer(i).radius + 1e-3f) ++i;
            return i + (water ? kAirSizes : 0);
        }

        // ---- building ------------------------------------------------------------------------------
        AirTile buildAirTile(const AirInput& input)
        {
            const TileInput& in = input.in;
            const AirLayer layer = airLayer(input.layer);
            AirTile t;
            t.tx = in.tx;
            t.tz = in.tz;
            t.layer = input.layer;
            t.serial = in.serial;
            t.hash = in.hash;

            static thread_local SolidColumns raw;
            rasterSolids(in, raw);
            const u32 n = in.cells;
            const f32 cs = in.cellSize, r = layer.radius;
            const i32 wide = static_cast<i32>(std::ceil(r / cs)) + 1;

            // What is solid in each column, wider by the radius, in whole cells [lo, hi).
            struct Part { i32 lo, hi; };
            static thread_local std::vector<Part> parts, column;
            static thread_local std::vector<u32> first;
            parts.clear();
            first.assign(static_cast<usize>(n) * n + 1, 0);
            i32 lowest = 0x3fffffff, highest = -0x3fffffff;
            const i32 deep = -static_cast<i32>(kDeep / cs), high = -deep;
            struct Reach { i32 x, z; f32 up; };
            std::vector<Reach> reach;
            for (i32 z = -wide; z <= wide; ++z)
                for (i32 x = -wide; x <= wide; ++x)
                {
                    const f32 dx = static_cast<f32>((std::max)(std::abs(x) - 1, 0)) * cs, dz = static_cast<f32>((std::max)(std::abs(z) - 1, 0)) * cs, d2 = r * r - dx * dx - dz * dz;
                    if (d2 > 0.0f) reach.push_back({ x, z, std::sqrt(d2) });
                }
            for (u32 z = 0; z < n; ++z)
                for (u32 x = 0; x < n; ++x)
                {
                    column.clear();
                    for (const Reach& k : reach)
                    {
                        const usize c = static_cast<usize>(static_cast<i32>(z) + raw.border + k.z) * raw.side + static_cast<usize>(static_cast<i32>(x) + raw.border + k.x);
                        for (u32 i = raw.first[c]; i < raw.first[c + 1]; ++i)
                        {
                            const auto [bottom, top] = raw.spans[i];
                            column.push_back({ bottom < -kDeep * 0.5f ? deep : static_cast<i32>(std::floor((bottom - k.up) / cs)), static_cast<i32>(std::ceil((top + k.up) / cs)) });
                        }
                    }
                    if (layer.water)
                    {
                        WaterPoint w;
                        // From far above: the sea is still from there.
                        if (input.water) w = input.water->sample(in.origin + DVec3{ (x + 0.5) * cs, static_cast<f64>(input.water->highest()) + 300.0 - in.origin.y, (z + 0.5) * cs });
                        column.push_back({ w.wet ? static_cast<i32>(std::floor((w.level - static_cast<f32>(in.origin.y) - r) / cs)) : deep, high });
                    }
                    std::sort(column.begin(), column.end(), [](const Part& a, const Part& b) { return a.lo < b.lo; });
                    const usize begin = parts.size();
                    for (const Part& p : column)
                        if (parts.size() > begin && p.lo <= parts.back().hi) parts.back().hi = (std::max)(parts.back().hi, p.hi);
                        else parts.push_back(p);
                    for (usize i = begin; i < parts.size(); ++i)
                    {
                        if (parts[i].lo > deep) lowest = (std::min)(lowest, parts[i].lo);
                        if (parts[i].hi > deep && parts[i].hi < high) { lowest = (std::min)(lowest, parts[i].hi); highest = (std::max)(highest, parts[i].hi); }
                        if (parts[i].lo > deep) highest = (std::max)(highest, parts[i].lo);
                    }
                    first[static_cast<usize>(z) * n + x + 1] = static_cast<u32>(parts.size());
                }

            // Below and above everything: one column speaks for all, unless they differ (the rim of a landscape); then it is shut.
            const auto ends = [&](bool up) {
                u32 kind = 0;
                for (usize c = 0; c < static_cast<usize>(n) * n; ++c)
                {
                    const bool shut = first[c + 1] > first[c] && (up ? parts[first[c + 1] - 1].hi >= high : parts[first[c]].lo <= deep);
                    kind |= shut ? 2u : 1u;
                }
                return kind == 1u ? AirTile::kFree : AirTile::kBlocked;
            };
            t.below = ends(false);
            t.above = ends(true);
            if (lowest > highest) { t.y0 = 0; return t; }

            const i32 size = static_cast<i32>(n);
            t.y0 = (std::max)(floorDiv(lowest, size) - 1, -127);
            const i32 y1 = (std::min)(floorDiv(highest, size) + 1, 127);
            // From above down: most cubes are known from their columns alone.
            const auto make = [&](const auto& self, u32 x, i32 y, u32 z, u32 s) -> u32 {
                bool someFree = false, someShut = false;
                for (u32 cz = z; cz < z + s && !(someFree && someShut); ++cz)
                    for (u32 cx = x; cx < x + s && !(someFree && someShut); ++cx)
                    {
                        const usize c = static_cast<usize>(cz) * n + cx;
                        bool shut = false, open = true;
                        for (u32 i = first[c]; i < first[c + 1]; ++i)
                        {
                            if (parts[i].hi <= y || parts[i].lo >= y + static_cast<i32>(s)) continue;
                            open = false;
                            shut = parts[i].lo <= y && parts[i].hi >= y + static_cast<i32>(s);
                            break;
                        }
                        someFree |= !shut;
                        someShut |= !open;
                    }
                if (!someShut) return AirTile::kFree;
                if (!someFree || s == 1) return AirTile::kBlocked;
                const u32 h = s / 2;
                u32 part[8];
                bool free8 = true, shut8 = true;
                for (u32 i = 0; i < 8; ++i)
                {
                    part[i] = self(self, x + (i & 1 ? h : 0), y + static_cast<i32>(i & 2 ? h : 0), z + (i & 4 ? h : 0), h);
                    free8 &= part[i] == AirTile::kFree;
                    shut8 &= part[i] == AirTile::kBlocked;
                }
                if (free8) return AirTile::kFree;
                if (shut8) return AirTile::kBlocked;
                const u32 at = static_cast<u32>(t.nodes.size());
                t.nodes.insert(t.nodes.end(), part, part + 8);
                return at;
            };
            for (i32 y = t.y0; y <= y1; ++y) t.roots.push_back(make(make, 0, y * size, 0, n));
            return t;
        }

        // ---- questions -------------------------------------------------------------------------------
        AirCube AirSpace::at(u32 layer, const DVec3& p) const
        {
            AirCube c;
            const u32 tile = tileAt(p);
            const auto it = tiles.find(key(layer, tile));
            if (it == tiles.end()) { c.known = false; return c; }
            const AirTile& t = *it->second;
            const i32 root = static_cast<i32>(std::floor(p.y / tileSize));
            const DVec3 corner{ static_cast<f64>(t.tx) * tileSize, static_cast<f64>(root) * tileSize, static_cast<f64>(t.tz) * tileSize };
            u32 node = root < t.y0 ? t.below : root - t.y0 >= static_cast<i32>(t.roots.size()) ? t.above : t.roots[static_cast<usize>(root - t.y0)];
            u32 level = 0, x = 0, y = 0, z = 0;
            f32 size = tileSize;
            const Vec3 in = (p - corner).toFloat();
            Vec3 lo{};
            while (node < AirTile::kBlocked)
            {
                size *= 0.5f;
                ++level;
                const u32 i = (in.x >= lo.x + size ? 1u : 0u) | (in.y >= lo.y + size ? 2u : 0u) | (in.z >= lo.z + size ? 4u : 0u);
                x = x * 2 + (i & 1); y = y * 2 + (i >> 1 & 1); z = z * 2 + (i >> 2);
                lo += Vec3{ i & 1 ? size : 0.0f, i & 2 ? size : 0.0f, i & 4 ? size : 0.0f };
                node = t.nodes[node + i];
            }
            c.free = node == AirTile::kFree;
            c.lo   = corner + DVec3(lo);
            c.size = size;
            c.id   = idOf(tile, root, x, y, z, level);
            return c;
        }

        bool AirSpace::clear(u32 layer, const DVec3& a, const DVec3& b) const
        {
            const DVec3 way = b - a;
            const f64 length = way.length();
            if (length < 1e-6) return free(layer, a);
            const DVec3 d = way * (1.0 / length);
            f64 t = 0.0;
            for (u32 i = 0; i < 4096; ++i)
            {
                const DVec3 p = a + d * t;
                const AirCube c = at(layer, p);
                if (!c.free) return false;
                f64 out = 1e30;
                const auto axis = [&](f64 from, f64 dir, f64 lo) { if (dir > 1e-9) out = (std::min)(out, (lo + c.size - from) / dir); else if (dir < -1e-9) out = (std::min)(out, (lo - from) / dir); };
                axis(a.x, d.x, c.lo.x);
                axis(a.y, d.y, c.lo.y);
                axis(a.z, d.z, c.lo.z);
                if (out >= length) return true;
                t = (std::max)(out, t) + 1e-3;
                if (t >= length) return free(layer, b);
            }
            return false;
        }

        bool AirSpace::nearestFree(u32 layer, const DVec3& p, f32 reach, DVec3& out) const
        {
            if (free(layer, p)) { out = p; return true; }
            const AirLayer l = airLayer(layer);
            const f32 cs = tileSize / static_cast<f32>(l.cells);
            const f64 up = l.water ? -1.0 : 1.0;
            for (f32 h = cs * 0.5f; h <= l.radius * 2.0f + cs * 2.0f; h += cs * 0.5f)
                if (free(layer, p + DVec3{ 0, up * h, 0 })) { out = p + DVec3{ 0, up * h, 0 }; return true; }
            for (f32 h = cs; h <= reach; h += cs)
                for (i32 y = 1; y >= -1; --y)
                    for (u32 k = 0; k < 16; ++k)
                    {
                        const f64 a = k * std::numbers::pi / 8.0;
                        const DVec3 q = p + DVec3{ std::sin(a) * h, up * y * h, std::cos(a) * h };
                        if (free(layer, q)) { out = q; return true; }
                    }
            return false;
        }

        void AirSpace::beside(u32 layer, const AirCube& cube, u32 face, std::vector<AirCube>& out, std::vector<u32>& missing) const
        {
            out.clear();
            const u32 axis = face / 2;
            const bool high = face & 1;
            const f64 half = cube.size * 0.5;
            DVec3 p = cube.lo + DVec3{ half, half, half };
            (axis == 0 ? p.x : axis == 1 ? p.y : p.z) += (high ? 1.0 : -1.0) * (half + 0.01);
            const u32 tile = tileAt(p);
            const auto it = tiles.find(key(layer, tile));
            if (it == tiles.end()) { if (std::ranges::find(missing, tile) == missing.end()) missing.push_back(tile); return; }
            const AirTile& t = *it->second;
            const i32 root = static_cast<i32>(std::floor(p.y / tileSize));
            if (std::abs(root) > 120) return;
            const u32 top = root < t.y0 ? t.below : root - t.y0 >= static_cast<i32>(t.roots.size()) ? t.above : t.roots[static_cast<usize>(root - t.y0)];
            const DVec3 corner{ static_cast<f64>(t.tx) * tileSize, static_cast<f64>(root) * tileSize, static_cast<f64>(t.tz) * tileSize };
            const Vec3 lo = (cube.lo - corner).toFloat(), hi = lo + Vec3{ cube.size, cube.size, cube.size };
            const f32 plane = high ? hi[static_cast<i32>(axis)] : lo[static_cast<i32>(axis)];
            const auto go = [&](const auto& self, u32 node, const Vec3& at, f32 size, u32 level, u32 x, u32 y, u32 z) -> void {
                if (node == AirTile::kBlocked) return;
                for (i32 k = 0; k < 3; ++k)
                {
                    if (k == static_cast<i32>(axis)) { if (high ? std::abs(at[k] - plane) > 1e-3f && !(at[k] < plane && at[k] + size > plane + 1e-3f) : std::abs(at[k] + size - plane) > 1e-3f && !(at[k] < plane - 1e-3f && at[k] + size > plane)) return; }
                    else if (at[k] >= hi[k] - 1e-3f || at[k] + size <= lo[k] + 1e-3f) return;
                }
                if (node == AirTile::kFree) { out.push_back({ true, true, corner + DVec3(at), size, idOf(tile, root, x, y, z, level) }); return; }
                const f32 h = size * 0.5f;
                for (u32 i = 0; i < 8; ++i)
                    self(self, t.nodes[node + i], at + Vec3{ i & 1 ? h : 0.0f, i & 2 ? h : 0.0f, i & 4 ? h : 0.0f }, h, level + 1, x * 2 + (i & 1), y * 2 + (i >> 1 & 1), z * 2 + (i >> 2));
            };
            go(go, top, {}, tileSize, 0, 0, 0, 0);
        }

        // ---- the search --------------------------------------------------------------------------------
        void AirSearch::begin(const AirSpace& space, u32 layer, const DVec3& start, const DVec3& goal, u32 maxCubes)
        {
            m_layer = layer;
            m_maxCubes = maxCubes;
            m_start = start;
            m_goal = (goal - start).toFloat();
            m_nodes.clear();
            m_byId.clear();
            m_heap.clear();
            m_missing.clear();
            m_looked = 0;
            m_found = false;
            const AirCube a = space.at(layer, start), b = space.at(layer, goal);
            m_goalId = b.free ? b.id : 0;
            m_over = !a.free;
            m_best = 0;
            m_bestLeft = m_goal.length();
            if (!a.free) return;
            m_nodes.push_back({ a.id, a });
            m_byId.emplace(a.id, 0);
            m_heap.push_back({ m_bestLeft, 0 });
        }

        bool AirSearch::step(const AirSpace& space, u32& budget)
        {
            const auto later = [](const std::pair<f32, u32>& a, const std::pair<f32, u32>& b) { return a.first != b.first ? a.first > b.first : a.second > b.second; };
            while (!m_over)
            {
                if (budget == 0) return false;
                if (m_heap.empty()) { m_over = true; break; }
                std::pop_heap(m_heap.begin(), m_heap.end(), later);
                const u32 i = m_heap.back().second;
                m_heap.pop_back();
                if (m_nodes[i].closed) continue;
                m_nodes[i].closed = true;
                if (const f32 left = (m_goal - m_nodes[i].entry).length(); left < m_bestLeft) { m_bestLeft = left; m_best = i; }
                if (m_nodes[i].id == m_goalId) { m_best = i; m_found = m_over = true; break; }
                if (m_nodes.size() >= m_maxCubes) { m_over = true; break; }
                const AirCube cube = m_nodes[i].cube;
                const Vec3 from = m_nodes[i].entry, lo = (cube.lo - m_start).toFloat(), hi = lo + Vec3{ cube.size, cube.size, cube.size };
                const f32 g0 = m_nodes[i].g;
                for (u32 face = 0; face < 6; ++face)
                {
                    space.beside(m_layer, cube, face, m_beside, m_missing);
                    const i32 axis = static_cast<i32>(face / 2);
                    const f32 plane = face & 1 ? hi[axis] : lo[axis];
                    m_looked += static_cast<u32>(m_beside.size()) + 1;
                    budget -= (std::min)(budget, static_cast<u32>(m_beside.size()) + 1);
                    // Where the straight line to the goal goes through the plane of this face
                    const Vec3 d = m_goal - from;
                    const f32 t = std::abs(d[axis]) > 1e-4f ? (plane - from[axis]) / d[axis] : -1.0f;
                    const Vec3 through = t >= 0.0f && t <= 1.0f ? from + d * t : from;
                    for (const AirCube& next : m_beside)
                    {
                        const auto [it, fresh] = m_byId.try_emplace(next.id, static_cast<u32>(m_nodes.size()));
                        if (fresh) { m_nodes.push_back({ next.id, next }); m_nodes.back().g = 1e30f; }
                        Node& n = m_nodes[it->second];
                        if (n.closed) continue;
                        const Vec3 a = (next.lo - m_start).toFloat();
                        Vec3 entry{};
                        for (i32 k = 0; k < 3; ++k)
                        {
                            if (k == axis) { entry[k] = plane; continue; }
                            const f32 l = (std::max)(lo[k], a[k]), h = (std::min)(hi[k], a[k] + next.size), in = (h - l) * 0.15f;  // not at the very edge
                            entry[k] = std::clamp(through[k], l + in, h - in);
                        }
                        const f32 g = g0 + (entry - from).length();
                        if (g >= n.g) continue;
                        n.g = g;
                        n.entry = entry;
                        n.parent = i;
                        m_heap.push_back({ g + (m_goal - entry).length() * 1.1f, it->second });  // a little greedy: open air has very many ways of one length
                        std::push_heap(m_heap.begin(), m_heap.end(), later);
                    }
                }
            }
            return true;
        }

        void AirSearch::result(const AirSpace& space, std::vector<DVec3>& points) const
        {
            points.clear();
            if (m_nodes.empty()) return;
            std::vector<DVec3> way;
            if (m_found) way.push_back(m_start + DVec3(m_goal));
            for (u32 i = m_best; i != 0xffffffffu; i = m_nodes[i].parent) way.push_back(m_start + DVec3(m_nodes[i].entry));
            std::reverse(way.begin(), way.end());
            // Pulled straight: from each corner to the farthest place that is seen from it, found by doubling and halving.
            usize i = 0;
            while (i + 1 < way.size())
            {
                usize good = i + 1, step = 1;
                while (good + step < way.size() && space.clear(m_layer, way[i], way[good + step])) { good += step; step *= 2; }
                for (; step > 0; step /= 2) while (good + step < way.size() && space.clear(m_layer, way[i], way[good + step])) good += step;
                i = good;
                points.push_back(way[i]);
            }
            // The corners may lie a little beside the shortest way: each is drawn towards the line between its neighbours as far as that is free.
            for (u32 round = 0; round < 2; ++round)
                for (usize k = 0; k + 1 < points.size(); ++k)
                {
                    const DVec3 a = k ? points[k - 1] : m_start, b = points[k + 1], ab = b - a;
                    const f64 l2 = ab.lengthSq();
                    if (l2 < 1e-6) continue;
                    const DVec3 on = a + ab * std::clamp(((points[k].x - a.x) * ab.x + (points[k].y - a.y) * ab.y + (points[k].z - a.z) * ab.z) / l2, 0.0, 1.0);
                    for (const f64 share : { 1.0, 0.5, 0.25 })
                    {
                        const DVec3 q = points[k] + (on - points[k]) * share;
                        if (space.clear(m_layer, a, q) && space.clear(m_layer, q, b)) { points[k] = q; break; }
                    }
                }
            // A way pulled straight grazes every corner. A little air there, outwards, and nobody has to fly along an edge.
            const f32 air = airLayer(m_layer).radius + 0.3f;
            for (usize k = 0; k + 1 < points.size(); ++k)
            {
                const DVec3 a = k ? points[k - 1] : m_start, b = points[k + 1];
                const Vec3 from = (points[k] - a).toFloat(), to = (points[k] - b).toFloat();
                const Vec3 out = from * (1.0f / (std::max)(from.length(), 1e-3f)) + to * (1.0f / (std::max)(to.length(), 1e-3f));
                if (out.lengthSq() < 1e-4f) continue;
                const Vec3 n = out.normalized();
                for (const f32 share : { 1.0f, 0.6f, 0.3f })
                {
                    const DVec3 q = points[k] + DVec3(n * (air * share));
                    if (space.clear(m_layer, a, q) && space.clear(m_layer, q, b)) { points[k] = q; break; }
                }
            }
        }
    } // namespace nav

    using namespace nav;

    namespace
    {
        f64 nowMs() { return std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
        constexpr f32 kAhead = 2.5f;  // s within which flyers see that they would meet
        constexpr u32 kUnused = 900;  // frames until a tile nobody needs goes
    }

    // =====================================================================================
    // Tiles
    // =====================================================================================
    void Navigation::Impl::airWant(u32 layer, u32 tile)
    {
        const u64 key = AirSpace::key(layer, tile);
        Slot& s = airSlots[key];
        s.lastNeeded = frame;
        if (s.ready || s.building || s.waiting) return;
        s.waiting = true;
        airWaiting.push_back(key);
    }
    bool Navigation::Impl::airReady(u32 layer, u32 tile)
    {
        const auto it = airSlots.find(AirSpace::key(layer, tile));
        if (it == airSlots.end() || !it->second.ready) return false;
        it->second.lastNeeded = frame;
        return true;
    }
    void Navigation::Impl::airAgain(u32 tile)
    {
        if (airSlots.empty()) return;
        // The walls of this tile reach into its neighbours, for a large flyer some metres.
        for (i32 z = -1; z <= 1; ++z)
            for (i32 x = -1; x <= 1; ++x)
                for (u32 layer = 0; layer < kAirLayers; ++layer)
                    if (const auto it = airSlots.find(AirSpace::key(layer, tileKey(tileX(tile) + x, tileZ(tile) + z))); it != airSlots.end() && !it->second.waiting) { it->second.waiting = true; airWaiting.push_back(it->first); }
    }

    void Navigation::Impl::airTiles(JobSystem* jobs)
    {
        // As with the ground: a few started, a few taken per frame.
        const NavSettings& set = owner.m_settings;
        u32 started = 0;
        for (usize i = 0, n = (std::min)(airWaiting.size(), usize{ 64 }); i < n && started < set.startsPerFrame && airBuilding < set.maxBuildsInFlight; ++i)
        {
            const u64 key = airWaiting.front();
            airWaiting.pop_front();
            const auto it = airSlots.find(key);
            if (it == airSlots.end()) continue;
            Slot& s = it->second;
            const u32 layer = static_cast<u32>(key >> 32), tile = static_cast<u32>(key);
            std::shared_ptr<TileInput> in;
            if (s.building || (s.ready && jobs && frame - s.lastStart < 20) || !(in = gather(tile, s, layer))) { airWaiting.push_back(key); continue; }
            s.waiting = false;
            if (airLayer(layer).water && water)  // a sea that rises, a lake that was moved
                for (const DVec3 at : { DVec3{ 0.1, 0, 0.1 }, DVec3{ 0.9, 0, 0.1 }, DVec3{ 0.5, 0, 0.5 }, DVec3{ 0.1, 0, 0.9 }, DVec3{ 0.9, 0, 0.9 } })
                {
                    const WaterPoint w = water->sample(in->origin + DVec3{ at.x * set.tileSize, static_cast<f64>(water->highest()) + 300.0, at.z * set.tileSize });
                    in->hash = (in->hash ^ (w.wet ? static_cast<u64>(std::lround(w.level * 100.0f)) + 7 : 3)) * 1099511628211ull;
                }
            if (s.ready && s.hash == in->hash) continue;
            in->serial = s.serial = ++serial;
            s.lastStart = frame;
            s.building = true;
            ++airBuilding;
            ++started;
            auto input = std::make_shared<AirInput>();
            input->in = std::move(*in);
            input->layer = layer;
            input->water = airLayer(layer).water ? water : nullptr;
            const auto build = [input, to = finished] {
                const f64 t0 = nowMs();
                AirTile t;
                try { t = buildAirTile(*input); }
                catch (const std::exception& ex)
                {
                    ACH_LOG_ERROR("Navigation", "Air tile {} {} could not be built: {}", input->in.tx, input->in.tz, ex.what());
                    t = {};
                    t.tx = input->in.tx; t.tz = input->in.tz; t.layer = input->layer; t.serial = input->in.serial; t.hash = input->in.hash;
                    t.below = t.above = AirTile::kBlocked;
                }
                t.buildMs = nowMs() - t0;
                {
                    std::scoped_lock lock(to->mutex);
                    to->air.push_back(std::move(t));
                }
                to->inFlight.fetch_sub(1, std::memory_order_release);
            };
            finished->inFlight.fetch_add(1, std::memory_order_relaxed);
            if (jobs) (void)jobs->enqueue(build);
            else build();
        }

        {
            std::scoped_lock lock(finished->mutex);
            for (AirTile& t : finished->air) airArrived.push_back(std::move(t));
            finished->air.clear();
        }
        NavStats& st = owner.m_stats;
        for (AirTile& t : airArrived)
        {
            const u64 key = AirSpace::key(t.layer, tileKey(t.tx, t.tz));
            const auto it = airSlots.find(key);
            if (it == airSlots.end() || it->second.serial != t.serial) continue;
            it->second.building = false;
            --airBuilding;
            it->second.ready = true;
            it->second.hash = t.hash;
            ++st.airBuiltTotal;
            st.airBuildMsAvg += (t.buildMs - st.airBuildMsAvg) / st.airBuiltTotal;
            air.tiles[key] = std::make_unique<AirTile>(std::move(t));
        }
        airArrived.clear();

        if (frame % 64 == 0)
            std::erase_if(airSlots, [&](const auto& s) {
                if (s.second.building || frame - s.second.lastNeeded < kUnused) return false;
                air.tiles.erase(s.first);
                return true;
            });
    }

    // =====================================================================================
    // Ways
    // =====================================================================================
    // Everything the straight way comes through, with what is beside it. True: all of it is there.
    bool Navigation::Impl::airCorridor(u32 layer, const DVec3& a, const DVec3& b)
    {
        const f64 size = owner.m_settings.tileSize;
        const u32 count = static_cast<u32>((std::min)(std::ceil(std::hypot(b.x - a.x, b.z - a.z) / (size * 0.75)), 128.0));
        bool all = true;
        for (u32 i = 0; i <= count; ++i)
        {
            const DVec3 p = count ? a + (b - a) * (static_cast<f64>(i) / count) : a;
            const u32 t = air.tileAt(p);
            const f64 fx = p.x / size - std::floor(p.x / size), fz = p.z / size - std::floor(p.z / size);
            const i32 sx = fx < 0.5 ? -1 : 1, sz = fz < 0.5 ? -1 : 1;  // the four tiles around it
            for (u32 k = 0; k < 4; ++k)
            {
                const u32 key = tileKey(tileX(t) + (k & 1 ? sx : 0), tileZ(t) + (k & 2 ? sz : 0));
                if (!airReady(layer, key)) { airWant(layer, key); all = false; }
            }
        }
        return all;
    }

    void Navigation::Impl::airSearches(Scene& scene)
    {
        u32 budget = owner.m_settings.airNodesPerFrame;
        ecs::Registry& reg = scene.registry();
        const auto agentOf = [&](EntityId e, FlyerComponent*& f) {
            f = scene.isValid(e) ? reg.tryGet<FlyerComponent>(e) : nullptr;
            NavAgentComponent* a = f ? reg.tryGet<NavAgentComponent>(e) : nullptr;
            return a && a->state == NavAgentState::Moving && a->requestSerial != a->pathSerial ? a : nullptr;
        };
        for (usize turns = airAsking.size() + 1; turns > 0 && budget > 0; --turns)
        {
            FlyerComponent* f = nullptr;
            NavAgentComponent* a = nullptr;
            if (!airSearching)
            {
                if (airAsking.empty()) return;
                const EntityId e = airAsking.front();
                airAsking.pop_front();
                if (!(a = agentOf(e, f))) { if (f) f->asking = false; continue; }
                const u32 layer = airLayerOf(a->radius, f->medium == FlyerMedium::Water);
                const DVec3 pos = scene.transform(e).worldPosition;
                a->askedGoal = a->goal;
                if (!airCorridor(layer, pos, a->goal)) { airAsking.push_back(e); continue; }
                f->from = pos;
                f->to = a->goal;
                const f32 reach = airLayer(layer).radius * 3.0f + 6.0f;
                const bool ok = air.nearestFree(layer, pos, reach, f->from) && air.nearestFree(layer, a->goal, reach, f->to);
                airSearch.begin(air, layer, f->from, ok ? f->to : f->from, 30000);
                f->reachable = ok;
                airSearching = e;
                airSearchLayer = layer;
            }
            a = agentOf(airSearching, f);
            if (!a) { if (f) f->asking = false; airSearching = {}; continue; }
            if (!airSearch.step(air, budget)) return;
            const EntityId e = airSearching;
            airSearching = {};
            // A tile it wanted to go through is not there yet: once it is, again.
            if (!airSearch.reached() && !airSearch.missing().empty() && f->retries < 6)
            {
                ++f->retries;
                for (const u32 t : airSearch.missing()) airWant(airSearchLayer, t);
                airAsking.push_back(e);
                continue;
            }
            f->retries = 0;
            f->asking = false;
            a->pathSerial = a->requestSerial;
            ++owner.m_stats.paths;
            const DVec3 pos = scene.transform(e).worldPosition;
            if (!f->reachable || (!airSearch.reached() && airSearch.looked() < 4))
            {
                a->path.clear();
                a->pathReady = false;
                a->state = NavAgentState::Failed;
                ++owner.m_stats.pathFailedTotal;
                owner.m_events.push_back({ Event::Kind::Failed, e });
                continue;
            }
            airSearch.result(air, a->path);
            a->pathPartial = !airSearch.reached();
            if (a->path.empty()) a->path.push_back(f->to);
            if ((f->from - pos).lengthSq() > 1e-4) a->path.insert(a->path.begin(), f->from);  // it stands on something: up first
            if (f->landing && !a->pathPartial) a->path.push_back(f->touch);
            a->pathIndex = 0;
            a->pathReady = true;
            a->pathRest = 0.0f;
            for (usize i = 1; i < a->path.size(); ++i) a->pathRest += static_cast<f32>((a->path[i] - a->path[i - 1]).length());
        }
    }

    // =====================================================================================
    // Flying and swimming
    // =====================================================================================
    void Navigation::Impl::fly(Scene& scene, JobSystem* jobs, f32 dt)
    {
        ecs::Registry& reg = scene.registry();
        NavStats& st = owner.m_stats;
        flyers.clear();
        bool swims = false;
        reg.each<FlyerComponent, NavAgentComponent, TransformComponent>([&](EntityId e, FlyerComponent& f, NavAgentComponent& a, TransformComponent& t) {
            if (scene.localPlayer() > 0 && reg.has<NetworkComponent>(e)) return;
            flyers.push_back({ e, &f, &a, &t, t.worldPosition, a.velocity.toFloat(), {}, airLayerOf(a.radius, f.medium == FlyerMedium::Water), !scene.parentOf(e) });
            swims |= f.medium == FlyerMedium::Water;
        });
        st.flyers = static_cast<u32>(flyers.size());
        if (flyers.empty())
        {
            if (airSlots.empty() || airBuilding) { if (airBuilding) airTiles(jobs); return; }
            airSlots.clear(); airWaiting.clear(); air.tiles.clear(); airAsking.clear(); airSearching = {};
            return;
        }
        const f64 t0 = nowMs();
        air.tileSize = owner.m_settings.tileSize;
        if (swims && (!water || frame % 120 == 0))
        {
            auto w = std::make_shared<WaterField>();
            w->update(scene, scene.playTime());
            water = std::move(w);
            for (auto& [key, s] : airSlots) if (airLayer(static_cast<u32>(key >> 32)).water && s.ready && !s.waiting) { s.waiting = true; airWaiting.push_back(key); }
        }
        airTiles(jobs);
        for (Flyer& w : flyers)
        {
            NavAgentComponent& a = *w.a;
            if ((w.e.index + frame) % 32 == 0) (void)airCorridor(w.layer, w.pos, w.pos);
            if (a.state != NavAgentState::Moving) continue;
            const f64 left = (a.goal - w.pos).length();
            const bool moved = (a.goal - a.askedGoal).length() > (std::max)(0.3, left * 0.1);
            if (!w.f->asking && (a.wait -= dt) <= 0.0f && (!a.pathReady || moved))
            {
                w.f->asking = true;
                w.f->retries = 0;
                a.wait = 0.25f;
                ++a.requestSerial;
                airAsking.push_back(w.e);
            }
        }
        const f64 t1 = nowMs();
        airSearches(scene);
        const f64 t2 = nowMs();
        if (dt > 0.0f) flyAll(scene, dt);
        st.flying = static_cast<u32>(std::count_if(flyers.begin(), flyers.end(), [](const Flyer& w) { return w.a->state == NavAgentState::Moving; }));
        st.airTiles = static_cast<u32>(air.tiles.size());
        st.lastAirStreamMs = t1 - t0;
        st.lastAirPathMs = t2 - t1;
        st.lastAirMs = nowMs() - t0;
    }

    void Navigation::Impl::flyAll(Scene& scene, f32 dt)
    {
        // ---- where each wants to go ----
        for (Flyer& w : flyers)
        {
            NavAgentComponent& a = *w.a;
            FlyerComponent& f = *w.f;
            w.free = air.free(w.layer, w.pos);
            w.wish = {};
            if (a.state != NavAgentState::Moving) { a.pathLeft = 0.0f; continue; }
            if (!a.pathReady || a.path.empty()) continue;
            const u32 last = static_cast<u32>(a.path.size()) - 1;
            // Along the way: as soon as the next corner is seen, it goes there.
            const auto distance = [&](const DVec3& p) { return static_cast<f32>((p - w.pos).length()); };
            if (a.pathIndex < last)
            {
                const bool toTouch = f.landing && !a.pathPartial && a.pathIndex + 1 == last;
                const DVec3 &here = a.path[a.pathIndex], &next = a.path[a.pathIndex + 1];
                if (toTouch ? distance(here) < 0.6f : (distance(here) < 0.3f || (w.free && air.clear(w.layer, w.pos, next))))
                {
                    ++a.pathIndex;
                    a.pathRest = (std::max)(a.pathRest - static_cast<f32>((next - here).length()), 0.0f);
                }
            }
            const bool docking = f.landing && !a.pathPartial && a.pathIndex == last;
            DVec3 aim = a.path[a.pathIndex];
            f32 away = distance(aim);
            a.pathLeft = away + a.pathRest;
            if (w.free && !docking && away > 0.5f && !air.clear(w.layer, w.pos, aim)) a.pathReady = false;  // pushed aside, or something was built there: ask again, and on meanwhile

            const f32 speed = (std::max)(a.speed, 0.05f), ahead = std::clamp(speed * 0.6f, 1.0f, 10.0f);
            if (w.free && a.pathIndex < last && away < ahead && !(f.landing && a.pathIndex + 1 == last))  // around the corner in a curve
            {
                const DVec3 on = a.path[a.pathIndex + 1] - aim;
                const f64 l = on.length();
                if (l > 1e-3)
                {
                    const DVec3 q = aim + on * ((std::min)(static_cast<f64>(ahead - away), l) / l);
                    if (air.clear(w.layer, w.pos, q)) { aim = q; away = distance(q); }
                }
            }
            const bool there = a.pathIndex == last && (docking ? away < (std::max)(0.05f, w.v.length() * dt) : away < (std::max)(a.stopDistance, 0.05f));
            if (there)
            {
                a.state = NavAgentState::Arrived;
                a.pathReady = false;
                a.path.clear();
                f.landed = docking;
                f.landing = false;
                if (docking) { place(scene, w, f.touch); w.pos = f.touch; w.v = {}; w.wish = {}; }
                owner.m_events.push_back({ Event::Kind::Arrived, w.e });
                continue;
            }
            f.landed = false;
            f32 pace = (std::min)(speed, std::sqrt(2.0f * a.acceleration * (std::max)(a.pathLeft - a.stopDistance * 0.5f, 0.0f)) + 0.2f);
            if (docking || !w.free) pace = (std::min)(pace, 0.6f + away * 1.2f);  // down and up without haste
            const Vec3 to = (aim - w.pos).toFloat();
            const Vec3 dir = to * (1.0f / (std::max)(away, 1e-4f));
            // It cannot turn on the spot: slower, so that the curve still hits the place.
            if (const f32 v = w.v.length(); v > 0.5f)
            {
                const f32 c = std::clamp(Vec3::dot(w.v, dir) / v, -1.0f, 1.0f), s = std::sqrt((std::max)(1.0f - c * c, 0.0f));
                if (c < 0.94f) pace = (std::min)(pace, (std::max)(f.turn * kDegToRad * away / (2.0f * (c > 0.0f ? (std::max)(s, 0.1f) : 1.0f)), speed * 0.12f));
            }
            w.wish = dir * pace;
        }

        // ---- out of each other's way: whoever would meet within some seconds goes aside, the sooner the stronger ----
        static thread_local std::vector<u32> order;
        order.resize(flyers.size());
        for (u32 i = 0; i < order.size(); ++i) order[i] = i;
        std::sort(order.begin(), order.end(), [&](u32 a, u32 b) { return flyers[a].pos.x != flyers[b].pos.x ? flyers[a].pos.x < flyers[b].pos.x : a < b; });
        f32 widest = 0.0f, fastest = 0.0f;
        for (const Flyer& w : flyers) { widest = (std::max)(widest, w.a->radius); fastest = (std::max)(fastest, w.v.length()); }
        const f32 reach = (std::min)(widest * 2.0f + fastest * 2.0f * kAhead, 40.0f);
        for (usize i = 0; i < order.size() && owner.m_settings.avoidance; ++i)
            for (usize k = i + 1; k < order.size() && flyers[order[k]].pos.x - flyers[order[i]].pos.x < reach; ++k)
            {
                Flyer &a = flyers[order[i]], &b = flyers[order[k]];
                if (a.f->medium != b.f->medium || !a.a->avoidance || !b.a->avoidance) continue;
                const Vec3 p = (b.pos - a.pos).toFloat();
                const f32 r = a.a->radius + b.a->radius + 0.2f, d2 = p.lengthSq();
                if (d2 > reach * reach) continue;
                Vec3 push{};
                if (d2 < r * r)  // too near already
                {
                    const f32 d = std::sqrt(d2);
                    push = (d > 1e-3f ? p * (-1.0f / d) : Vec3{ 1, 0, 0 }) * ((r - d) / r * 4.0f + 1.0f);
                }
                else
                {
                    const Vec3 v = a.v - b.v;  // a towards b
                    const f32 vv = v.lengthSq(), pv = Vec3::dot(p, v), disc = pv * pv - vv * (d2 - r * r);
                    if (vv < 1e-3f || pv <= 0.0f || disc <= 0.0f) continue;
                    const f32 t = (pv - std::sqrt(disc)) / vv;
                    if (t > kAhead) continue;
                    Vec3 n = v * t - p;  // from b to a, when they meet
                    n = n * (1.0f / (std::max)(n.length(), 1e-3f));
                    if (Vec3::dot(n, v) * Vec3::dot(n, v) > vv * 0.9f)  // head on: each to its right, one up, one down
                    {
                        const Vec3 side = Vec3::cross({ 0, 1, 0 }, v);
                        n += side * (0.8f / (std::max)(side.length(), 1e-3f)) + Vec3{ 0, a.e.index < b.e.index ? 0.5f : -0.5f, 0 };
                        n = n.normalized();
                    }
                    push = n * ((1.0f - t / kAhead) * (std::max)(std::sqrt(vv), 1.0f) * 0.9f);
                }
                a.aside += push;
                b.aside -= push;
            }

        // ---- on ----
        for (Flyer& w : flyers)
        {
            NavAgentComponent& a = *w.a;
            FlyerComponent& f = *w.f;
            if (!f.posed)
            {
                const Vec3 ahead = w.t->world.transformVector({ 0, 0, 1 });
                f.heading = std::atan2(ahead.x, ahead.z);
                f.posed = true;
            }
            if (f.landed && a.state != NavAgentState::Moving) { a.velocity = {}; f.pitch = f.roll = 0.0f; continue; }
            const bool docking = f.landing && a.pathReady && a.pathIndex + 1 == a.path.size();
            Vec3 want = w.wish;
            if (w.free && !docking) want += w.aside;
            const f32 most = (std::max)(a.speed, 0.05f) * 1.15f;
            if (const f32 l = want.length(); l > most) want = want * (most / l);

            // The way it moves turns, and its speed changes, no faster than it can.
            const f32 v0 = w.v.length(), v1 = want.length();
            Vec3 v = want;
            if (v0 > 0.3f && v1 > 1e-3f)
            {
                const Vec3 d0 = w.v * (1.0f / v0), d1 = want * (1.0f / v1);
                const f32 angle = std::acos(std::clamp(Vec3::dot(d0, d1), -1.0f, 1.0f)), can = f.turn * kDegToRad * dt;
                Vec3 d = d1;
                if (angle > can)
                {
                    Vec3 aside = d1 - d0 * Vec3::dot(d0, d1);
                    if (aside.lengthSq() < 1e-6f) aside = Vec3::cross({ 0, 1, 0 }, d0);
                    if (aside.lengthSq() < 1e-6f) aside = { 1, 0, 0 };
                    d = d0 * std::cos(can) + aside.normalized() * std::sin(can);
                }
                v = d * std::clamp(v1, v0 - a.acceleration * dt * 1.5f, v0 + a.acceleration * dt);
            }
            else if (v1 < 1e-3f) v = w.v * ((std::max)(v0 - a.acceleration * dt, 0.0f) / (std::max)(v0, 1e-3f));
            else v = want * ((std::min)(v1, v0 + a.acceleration * dt) / v1);

            // What leads to a wall within half a second fades before it gets there; the way to the next corner is free, so this is only for
            // wide curves and for making room.
            constexpr f32 kSee = 0.5f;
            if (w.free && !docking && v.lengthSq() > 0.25f)
            {
                const f32 see = (std::min)(kSee, a.pathLeft > 0.0f ? (std::max)(a.pathLeft / (std::max)(v.length(), 0.1f), 0.1f) : kSee);
                if (!air.clear(w.layer, w.pos, w.pos + DVec3(v * see)))
                    for (i32 k = 0; k < 3; ++k)
                    {
                        Vec3 one{};
                        one[k] = v[k];
                        if (std::abs(v[k]) < 0.05f || air.clear(w.layer, w.pos, w.pos + DVec3(one * see))) continue;
                        // How far it is to there, by halves; then no faster than one can stop on that way.
                        f32 lo = 0.0f, hi = see;
                        for (u32 i = 0; i < 5; ++i) { const f32 mid = (lo + hi) * 0.5f; (air.clear(w.layer, w.pos, w.pos + DVec3(one * mid)) ? lo : hi) = mid; }
                        const f32 room = lo * std::abs(v[k]), can = std::sqrt(2.0f * a.acceleration * 2.0f * room);
                        const f32 least = (std::max)(can, std::abs(w.v[k]) - 4.0f * a.acceleration * dt);
                        v[k] = std::clamp(v[k], -least, least);
                    }
            }
            // Never out of free space. What a cube takes away is slid along.
            DVec3 to = w.pos + DVec3(v) * static_cast<f64>(dt);
            if (w.free && !docking && !air.clear(w.layer, w.pos, to))
            {
                const Vec3 tries[] = { { v.x, 0, v.z }, { v.x, v.y, 0 }, { 0, v.y, v.z }, { 0, v.y, 0 }, { v.x, 0, 0 }, { 0, 0, v.z } };
                Vec3 best{};
                for (const Vec3& u : tries) if (u.lengthSq() > best.lengthSq() && air.clear(w.layer, w.pos, w.pos + DVec3(u) * static_cast<f64>(dt))) best = u;
                v = best;
                to = w.pos + DVec3(v) * static_cast<f64>(dt);
            }
            if (docking)
                if (const f64 left = (f.touch - w.pos).length(); left <= static_cast<f64>(v.length()) * dt) to = f.touch;
            a.velocity = DVec3(v);
            place(scene, w, to);

            // ---- how it holds itself: nose along the way, leaning into curves ----
            const f32 level = std::hypot(v.x, v.z), all = v.length();
            f32 turned = 0.0f;
            if (level > 0.25f && !(docking && level < 1.0f))
            {
                const f32 by = std::remainder(std::atan2(v.x, v.z) - f.heading, 2.0f * kPi), can = f.turn * 1.5f * kDegToRad * dt;
                turned = std::clamp(by * (1.0f - std::exp(-10.0f * dt)), -can, can);
                f.heading = std::remainder(f.heading + turned, 2.0f * kPi);
            }
            const f32 tilt = f.tilt * kDegToRad;
            const f32 nose = all > 0.5f ? std::clamp(std::atan2(v.y, (std::max)(level, all * 0.3f)), -tilt * 1.2f, tilt * 1.2f) * (std::min)(all / (std::max)(a.speed * 0.4f, 0.1f), 1.0f) : 0.0f;
            const f32 bank = std::clamp(std::atan(turned / dt * all / 9.81f), -tilt, tilt);
            const f32 ease = 1.0f - std::exp(-5.0f * dt);
            f.pitch += (nose - f.pitch) * ease;
            f.roll  += (bank - f.roll) * ease;
            if (w.root) w.t->rotation = (Quat::fromAxisAngle({ 0, 1, 0 }, f.heading) * Quat::fromAxisAngle({ 1, 0, 0 }, -f.pitch) * Quat::fromAxisAngle({ 0, 0, 1 }, -f.roll)).normalized();
        }
    }

    bool Navigation::landAt(Scene& scene, EntityId entity, const DVec3& ground)
    {
        auto* f = scene.isValid(entity) ? scene.registry().tryGet<FlyerComponent>(entity) : nullptr;
        if (!f || !moveTo(scene, entity, ground)) return false;
        auto& a = scene.registry().get<NavAgentComponent>(entity);
        a.state = NavAgentState::Moving;
        a.pathReady = false;
        f->landing = true;
        f->touch = ground;
        return true;
    }

    bool Navigation::airFree(const DVec3& at, f32 radius, bool water) const { return m_impl->air.free(airLayerOf(radius, water), at); }
} // namespace acheron::world
