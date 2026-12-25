#include <Acheron/World/Sprites.h>
#include <Acheron/Content/TextureCooker.h>
#include <Acheron/Core/JsonFields.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Physics/CollisionShapes.h>
#include <algorithm>
#include <bit>
#include <charconv>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>

namespace acheron::world
{
    using content::MeshData;
    using content::Vertex;

    template <typename F> void describe(F& f, SpriteAnimation& v) { f("name", v.name); f("frames", v.frames); f("speed", v.speed); f("loops", v.loops); }
    template <typename F> void describe(F& f, TileKind& v) { f("frame", v.frame); f("shape", v.shape); f("material", v.material); }
    template <typename F> void describe(F& f, TileEdges& v) { f("name", v.name); f("first", v.first); }
    template <typename F> void describe(F& f, SpriteSheet& v)
    {
        f("image", v.image); f("normals", v.normals); f("glow", v.glow); f("frameWidth", v.frameWidth); f("frameHeight", v.frameHeight); f("margin", v.margin); f("spacing", v.spacing);
        f("pixelsPerMetre", v.pixelsPerMetre); f("pivotX", v.pivotX); f("pivotY", v.pivotY); f("pixels", v.pixels); f("lit", v.lit); f("castShadows", v.castShadows); f("cutoff", v.cutoff);
        f("animations", v.animations); f("tiles", v.tiles); f("edges", v.edges);
    }

    // =================================================================================
    // Sheets
    // =================================================================================
    const SpriteAnimation* SpriteSheet::animation(std::string_view name) const
    {
        for (const SpriteAnimation& a : animations) if (a.name == name) return &a;
        return nullptr;
    }
    const TileKind* SpriteSheet::tile(i32 frame) const
    {
        for (const TileKind& t : tiles) if (t.frame == frame) return &t;
        return nullptr;
    }
    i32 SpriteSheet::columns(u32 w) const { return (std::max)((static_cast<i32>(w) - margin + spacing) / (frameWidth + spacing), 0); }
    i32 SpriteSheet::rows(u32 h) const { return (std::max)((static_cast<i32>(h) - margin + spacing) / (frameHeight + spacing), 0); }

    std::string writeSpriteSheet(const SpriteSheet& s) { return json::writeFields(s, "AcheronSprite"); }
    std::optional<SpriteSheet> readSpriteSheet(const std::string& text, std::string& error)
    {
        auto s = json::readFields<SpriteSheet>(text, "AcheronSprite", "a sprite sheet", error);
        if (!s) return s;
        s->frameWidth  = std::clamp(s->frameWidth, 1, 8192);
        s->frameHeight = std::clamp(s->frameHeight, 1, 8192);
        s->margin  = std::clamp(s->margin, 0, 4096);
        s->spacing = std::clamp(s->spacing, 0, 4096);
        s->pixelsPerMetre = std::clamp(s->pixelsPerMetre, 0.1f, 100000.0f);
        s->cutoff = std::clamp(s->cutoff, 0.004f, 1.0f);
        for (TileKind& t : s->tiles) t.shape = static_cast<TileShape>(std::clamp(static_cast<i32>(t.shape), 0, 5));
        return s;
    }

    // =================================================================================
    // Outlines
    // =================================================================================
    namespace
    {
        using Loop = std::vector<Vec2>;

        f32 cross(const Vec2& a, const Vec2& b, const Vec2& c) { return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x); }  // above 0: turns right, as y goes down
        f32 areaOf(const Loop& l)
        {
            f64 a = 0.0;
            for (usize i = 0, j = l.size() - 1; i < l.size(); j = i++) a += static_cast<f64>(l[j].x) * l[i].y - static_cast<f64>(l[i].x) * l[j].y;
            return static_cast<f32>(a * 0.5);
        }
        bool holds(const Loop& l, const Vec2& p)
        {
            bool in = false;
            for (usize i = 0, j = l.size() - 1; i < l.size(); j = i++)
                if ((l[i].y > p.y) != (l[j].y > p.y) && p.x < (l[j].x - l[i].x) * (p.y - l[i].y) / (l[j].y - l[i].y) + l[i].x) in = !in;
            return in;
        }
        bool same(const Vec2& a, const Vec2& b) { return a.x == b.x && a.y == b.y; }

        // Along the sides of the pixels. What only touches at a corner stays apart.
        std::vector<Loop> stepOutline(const std::vector<u8>& on, i32 w, i32 h)
        {
            const auto at = [&](i32 x, i32 y) { return x >= 0 && y >= 0 && x < w && y < h && on[static_cast<usize>(y) * w + x]; };
            // From each corner of the grid: whether a side leaves to the right, down, left, up. The solid is on the right hand.
            std::vector<u8> sides(static_cast<usize>(w + 1) * (h + 1), 0);
            const auto side = [&](i32 x, i32 y) -> u8& { return sides[static_cast<usize>(y) * (w + 1) + x]; };
            for (i32 y = 0; y < h; ++y)
                for (i32 x = 0; x < w; ++x)
                {
                    if (!at(x, y)) continue;
                    if (!at(x, y - 1)) side(x, y) |= 1;
                    if (!at(x + 1, y)) side(x + 1, y) |= 2;
                    if (!at(x, y + 1)) side(x + 1, y + 1) |= 4;
                    if (!at(x - 1, y)) side(x, y + 1) |= 8;
                }
            constexpr i32 dx[4] = { 1, 0, -1, 0 }, dy[4] = { 0, 1, 0, -1 };
            std::vector<Loop> loops;
            for (i32 y = 0; y <= h; ++y)
                for (i32 x = 0; x <= w; ++x)
                    while (side(x, y))
                    {
                        Loop l;
                        i32 px = x, py = y, way = std::countr_zero(side(x, y)), before = -1;
                        do
                        {
                            side(px, py) &= static_cast<u8>(~(1u << way));
                            if (way != before) l.push_back({ static_cast<f32>(px), static_cast<f32>(py) });
                            before = way;
                            px += dx[way]; py += dy[way];
                            const u8 next = side(px, py);
                            for (const i32 turn : { 1, 0, 3 }) if (next >> ((before + turn) & 3) & 1) { way = (before + turn) & 3; break; }  // right first
                        } while (px != x || py != y || (side(px, py) >> way & 1 && way != before && ((before + 1) & 3) == way));
                        if (l.size() > 3)
                        {
                            const auto straight = [&](usize i) { const Vec2 &a = l[(i + l.size() - 1) % l.size()], &b = l[i], &c = l[(i + 1) % l.size()]; return cross(a, b, c) == 0.0f; };
                            if (straight(0)) l.erase(l.begin());
                        }
                        loops.push_back(std::move(l));
                    }
            return loops;
        }

        // Between the middles of the pixels, where the opacity crosses the limit (marching squares, Lorensen and Cline 1987 in two dimensions).
        std::vector<Loop> smoothOutline(const std::vector<f32>& a, i32 w, i32 h, f32 limit)
        {
            const auto get = [&](i32 x, i32 y) { return x >= 0 && y >= 0 && x < w && y < h ? a[static_cast<usize>(y) * w + x] : -1.0f; };
            // A crossing is named by the side of the grid it is on: two for each corner.
            const auto name = [&](i32 x, i32 y, bool down) { return (static_cast<u32>(y + 1) * static_cast<u32>(w + 2) + static_cast<u32>(x + 1)) * 2 + (down ? 1u : 0u); };
            const auto place = [&](u32 n) {
                const i32 x = static_cast<i32>(n / 2 % static_cast<u32>(w + 2)) - 1, y = static_cast<i32>(n / 2 / static_cast<u32>(w + 2)) - 1;
                const bool down = n & 1;
                const f32 p = get(x, y), q = down ? get(x, y + 1) : get(x + 1, y);
                f32 t = p < 0.0f || q < 0.0f ? 0.5f : std::clamp((limit - p) / (q - p), 0.02f, 0.98f);  // to the edge of the picture, not beyond
                return down ? Vec2{ static_cast<f32>(x) + 0.5f, static_cast<f32>(y) + 0.5f + t } : Vec2{ static_cast<f32>(x) + 0.5f + t, static_cast<f32>(y) + 0.5f };
            };
            std::unordered_map<u32, u32> next;  // the solid is on the right hand
            for (i32 y = -1; y < h; ++y)
                for (i32 x = -1; x < w; ++x)
                {
                    const u32 in = (get(x, y) >= limit ? 1u : 0u) | (get(x + 1, y) >= limit ? 2u : 0u) | (get(x + 1, y + 1) >= limit ? 4u : 0u) | (get(x, y + 1) >= limit ? 8u : 0u);
                    if (in == 0 || in == 15) continue;
                    const u32 top = name(x, y, false), right = name(x + 1, y, true), low = name(x, y + 1, false), left = name(x, y, true);
                    switch (in)
                    {
                    case 1: next[top] = left; break;
                    case 2: next[right] = top; break;
                    case 3: next[right] = left; break;
                    case 4: next[low] = right; break;
                    case 5: next[top] = left; next[low] = right; break;
                    case 6: next[low] = top; break;
                    case 7: next[low] = left; break;
                    case 8: next[left] = low; break;
                    case 9: next[top] = low; break;
                    case 10: next[right] = top; next[left] = low; break;
                    case 11: next[right] = low; break;
                    case 12: next[left] = right; break;
                    case 13: next[top] = right; break;
                    case 14: next[left] = top; break;
                    }
                }
            std::vector<u32> names;
            names.reserve(next.size());
            for (const auto& [from, to] : next) names.push_back(from);
            std::ranges::sort(names);
            std::vector<Loop> loops;
            for (const u32 from : names)
            {
                Loop l;
                for (u32 n = from;;)
                {
                    const auto it = next.find(n);
                    if (it == next.end()) break;
                    l.push_back(place(n));
                    n = it->second;
                    next.erase(it);
                }
                if (l.size() > 2) loops.push_back(std::move(l));
            }
            return loops;
        }

        // Douglas and Peucker 1973.
        void simplify(Loop& l, f32 off)
        {
            if (l.size() < 5) return;
            std::vector<u8> keep(l.size() + 1, 0);
            usize far_ = 0;
            f32 most = -1.0f;
            for (usize i = 1; i < l.size(); ++i) if (const f32 d = (l[i].x - l[0].x) * (l[i].x - l[0].x) + (l[i].y - l[0].y) * (l[i].y - l[0].y); d > most) { most = d; far_ = i; }
            l.push_back(l[0]);
            keep[0] = keep[far_] = keep[l.size() - 1] = 1;
            std::vector<std::pair<usize, usize>> todo{ { 0, far_ }, { far_, l.size() - 1 } };
            while (!todo.empty())
            {
                const auto [a, b] = todo.back();
                todo.pop_back();
                const f32 dx = l[b].x - l[a].x, dy = l[b].y - l[a].y, len = (std::max)(std::sqrt(dx * dx + dy * dy), 1e-6f);
                usize worst = 0;
                f32 d = off;
                for (usize i = a + 1; i < b; ++i) if (const f32 e = std::abs((l[i].x - l[a].x) * dy - (l[i].y - l[a].y) * dx) / len; e > d) { d = e; worst = i; }
                if (!worst) continue;
                keep[worst] = 1;
                todo.push_back({ a, worst });
                todo.push_back({ worst, b });
            }
            Loop out;
            for (usize i = 0; i + 1 < l.size(); ++i) if (keep[i]) out.push_back(l[i]);
            l = std::move(out);
        }

        // Ears cut off one by one; holes are first joined to the outside by a double line (Eberly, "Triangulation by Ear Clipping").
        void cutEars(std::span<const Vec2> p, std::vector<u32> poly, std::vector<std::vector<u32>> holes, std::vector<u32>& out, bool everyCorner = false)
        {
            const auto rightmost = [&](const std::vector<u32>& l) { return static_cast<usize>(std::ranges::max_element(l, {}, [&](u32 i) { return p[i].x; }) - l.begin()); };
            std::ranges::sort(holes, [&](const std::vector<u32>& a, const std::vector<u32>& b) { return p[a[rightmost(a)]].x > p[b[rightmost(b)]].x; });
            for (const std::vector<u32>& hole : holes)
            {
                const usize start = rightmost(hole);
                const Vec2 m = p[hole[start]];
                f32 best = 1e30f;
                usize to = poly.size();
                Vec2 hit{};
                for (usize i = 0; i < poly.size(); ++i)
                {
                    const Vec2 &a = p[poly[i]], &b = p[poly[(i + 1) % poly.size()]];
                    if (a.y > m.y || b.y < m.y || a.y == b.y) continue;  // only sides that go down there have the solid on their left
                    const f32 x = a.x + (b.x - a.x) * (m.y - a.y) / (b.y - a.y);
                    if (x < m.x || x >= best) continue;
                    best = x;
                    hit  = { x, m.y };
                    to   = a.x > b.x ? i : (i + 1) % poly.size();
                }
                if (to == poly.size()) continue;
                // Corners in between that would be cut: the one nearest to the line wins.
                Vec2 q = p[poly[to]];
                f32 flat = 1e30f, near_ = 1e30f;
                if (!same(q, hit))
                    for (usize i = 0; i < poly.size(); ++i)
                    {
                        const Vec2 c = p[poly[i]];
                        const Vec2 &a = p[poly[(i + poly.size() - 1) % poly.size()]], &b = p[poly[(i + 1) % poly.size()]];
                        if (cross(a, c, b) > 0.0f && !same(c, q)) continue;
                        const f32 s0 = cross(m, hit, c), s1 = cross(hit, q, c), s2 = cross(q, m, c);
                        if (!((s0 >= 0 && s1 >= 0 && s2 >= 0) || (s0 <= 0 && s1 <= 0 && s2 <= 0)) || c.x < m.x) continue;
                        const f32 slope = std::abs(c.y - m.y) / (std::max)(c.x - m.x, 1e-6f), d = (c.x - m.x) * (c.x - m.x) + (c.y - m.y) * (c.y - m.y);
                        if (slope < flat - 1e-6f || (slope < flat + 1e-6f && d < near_)) { flat = slope; near_ = d; to = i; }
                    }
                std::vector<u32> more;
                for (usize i = 0; i <= hole.size(); ++i) more.push_back(hole[(start + i) % hole.size()]);
                more.push_back(poly[to]);
                poly.insert(poly.begin() + static_cast<std::ptrdiff_t>(to) + 1, more.begin(), more.end());
            }

            std::vector<u32> next(poly.size()), last(poly.size());
            for (u32 i = 0; i < poly.size(); ++i) { next[i] = (i + 1) % static_cast<u32>(poly.size()); last[i] = (i + static_cast<u32>(poly.size()) - 1) % static_cast<u32>(poly.size()); }
            std::vector<u32> bent;  // corners that turn left: only they can lie in an ear
            const auto turn = [&](u32 i) { return cross(p[poly[last[i]]], p[poly[i]], p[poly[next[i]]]); };
            for (u32 i = 0; i < poly.size(); ++i) if (turn(i) <= 0.0f) bent.push_back(i);
            std::vector<u8> gone(poly.size(), 0);
            u32 left = static_cast<u32>(poly.size()), i = 0, tried = 0;
            while (left > 3)
            {
                const Vec2 &a = p[poly[last[i]]], &b = p[poly[i]], &c = p[poly[next[i]]];
                const f32 t = cross(a, b, c);
                bool ear = t > 0.0f;
                if (ear)
                    for (const u32 k : bent)
                    {
                        if (gone[k] || k == last[i] || k == i || k == next[i]) continue;
                        const Vec2& q = p[poly[k]];
                        if (same(q, a) || same(q, b) || same(q, c)) continue;
                        if (cross(a, b, q) >= 0.0f && cross(b, c, q) >= 0.0f && cross(c, a, q) >= 0.0f) { ear = false; break; }
                    }
                const bool stuck = tried > left;  // nothing left but lines
                if (!ear && !stuck && t != 0.0f) { i = next[i]; ++tried; continue; }
                if (!ear && !stuck && t == 0.0f)
                {
                    // A corner on a straight line: only a spike or a doubled point may go, or the neighbour would lose a corner.
                    if (!same(a, b) && !same(b, c) && !same(a, c)) { i = next[i]; ++tried; continue; }
                }
                if (ear || everyCorner || (stuck && t > 0.0f)) out.insert(out.end(), { poly[last[i]], poly[i], poly[next[i]] });
                gone[i] = 1;
                next[last[i]] = next[i];
                last[next[i]] = last[i];
                --left;
                tried = 0;
                i = next[next[i]];
            }
            if (left == 3 && (turn(i) > 0.0f || everyCorner)) out.insert(out.end(), { poly[last[i]], poly[i], poly[next[i]] });
        }

        void triangulate(const Loop& outside, const std::vector<const Loop*>& holes, FlatMesh& out)
        {
            const auto addLoop = [&](const Loop& l) { std::vector<u32> n(l.size()); for (usize i = 0; i < l.size(); ++i) { n[i] = static_cast<u32>(out.points.size()); out.points.push_back(l[i]); } return n; };
            std::vector<u32> poly = addLoop(outside);
            std::vector<std::vector<u32>> inner;
            for (const Loop* h : holes) inner.push_back(addLoop(*h));
            cutEars(out.points, std::move(poly), std::move(inner), out.indices);
        }
    }

    void triangulatePolygon(std::span<const Vec2> points, std::vector<u32> outside, std::vector<std::vector<u32>> holes, std::vector<u32>& triangles)
    {
        if (outside.size() < 3) return;
        std::erase_if(holes, [](const std::vector<u32>& h) { return h.size() < 3; });
        cutEars(points, std::move(outside), std::move(holes), triangles, true);
    }

    namespace
    {
        // Pixels as rectangles that know each other's corners, so no gap opens between them. More triangles than an outline needs, but holes that
        // touch at their corners are no trouble.
        void rectangles(std::vector<u8> on, i32 w, i32 h, FlatMesh& out)
        {
            struct R { i32 x0, y0, x1, y1; };
            std::vector<R> all;
            std::vector<u8> corner(static_cast<usize>(w + 1) * (h + 1), 0);
            const auto at = [&](i32 x, i32 y) -> u8& { return on[static_cast<usize>(y) * w + x]; };
            const auto mark = [&](i32 x, i32 y) -> u8& { return corner[static_cast<usize>(y) * (w + 1) + x]; };
            for (i32 y = 0; y < h; ++y)
                for (i32 x = 0; x < w; ++x)
                {
                    if (!at(x, y)) continue;
                    R r{ x, y, x + 1, y + 1 };
                    while (r.x1 < w && at(r.x1, y)) ++r.x1;
                    for (bool full = true; r.y1 < h && full;)
                    {
                        for (i32 k = r.x0; k < r.x1; ++k) full &= at(k, r.y1) != 0;
                        r.y1 += full;
                    }
                    for (i32 b = r.y0; b < r.y1; ++b) for (i32 a = r.x0; a < r.x1; ++a) at(a, b) = 0;
                    mark(r.x0, r.y0) = mark(r.x1, r.y0) = mark(r.x0, r.y1) = mark(r.x1, r.y1) = 1;
                    all.push_back(r);
                }
            for (const R& r : all)
            {
                Loop l;
                const auto add = [&](i32 x, i32 y) { if (mark(x, y)) l.push_back({ static_cast<f32>(x), static_cast<f32>(y) }); };
                for (i32 x = r.x0; x < r.x1; ++x) add(x, r.y0);
                for (i32 y = r.y0; y < r.y1; ++y) add(r.x1, y);
                for (i32 x = r.x1; x > r.x0; --x) add(x, r.y1);
                for (i32 y = r.y1; y > r.y0; --y) add(r.x0, y);
                triangulate(l, {}, out);
            }
        }
        f32 areaOf(const FlatMesh& m)
        {
            f32 a = 0.0f;
            for (usize i = 0; i + 2 < m.indices.size(); i += 3) a += cross(m.points[m.indices[i]], m.points[m.indices[i + 1]], m.points[m.indices[i + 2]]) * 0.5f;
            return a;
        }
    }

    FlatMesh cutOut(const FlatImage& image, u32 x0, u32 y0, u32 width, u32 height, f32 cutoff, bool pixels)
    {
        FlatMesh out;
        if (!image.rgba || x0 + width > image.width || y0 + height > image.height || !width || !height) return out;
        const auto alpha = [&](u32 x, u32 y) { return image.rgba[(static_cast<usize>(y0 + y) * image.width + x0 + x) * 4 + 3]; };
        const f32 limit = cutoff * 255.0f;
        usize solid = 0;
        std::vector<u8> on(static_cast<usize>(width) * height);
        for (u32 y = 0; y < height; ++y) for (u32 x = 0; x < width; ++x) solid += on[static_cast<usize>(y) * width + x] = static_cast<f32>(alpha(x, y)) >= limit;
        if (!solid) return out;
        if (solid == on.size())
        {
            const f32 w = static_cast<f32>(width), h = static_cast<f32>(height);
            out.points  = { { 0, 0 }, { w, 0 }, { w, h }, { 0, h } };
            out.indices = { 0, 1, 2, 0, 2, 3 };
            return out;
        }
        std::vector<Loop> loops;
        if (pixels) loops = stepOutline(on, static_cast<i32>(width), static_cast<i32>(height));
        else
        {
            std::vector<f32> a(on.size());
            for (u32 y = 0; y < height; ++y) for (u32 x = 0; x < width; ++x) a[static_cast<usize>(y) * width + x] = alpha(x, y);
            loops = smoothOutline(a, static_cast<i32>(width), static_cast<i32>(height), (std::max)(limit, 0.5f));
            for (Loop& l : loops) simplify(l, 0.3f);
            std::erase_if(loops, [](const Loop& l) { return l.size() < 3 || std::abs(areaOf(l)) < 0.75f; });  // specks
        }
        std::vector<f32> area(loops.size());
        for (usize i = 0; i < loops.size(); ++i) area[i] = areaOf(loops[i]);
        std::vector<std::vector<const Loop*>> holes(loops.size());
        for (usize i = 0; i < loops.size(); ++i)
        {
            if (area[i] > 0.0f) continue;
            usize in = loops.size();
            const Vec2 &a = loops[i][0], &b = loops[i][1];
            const f32 len = (std::max)(std::sqrt((b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y)), 1e-6f);
            const Vec2 probe{ (a.x + b.x) * 0.5f - (b.y - a.y) / len * 0.01f, (a.y + b.y) * 0.5f + (b.x - a.x) / len * 0.01f };  // a little into the solid
            for (usize k = 0; k < loops.size(); ++k) if (area[k] > 0.0f && holds(loops[k], probe) && (in == loops.size() || area[k] < area[in])) in = k;
            if (in < loops.size()) holes[in].push_back(&loops[i]);
        }
        for (usize i = 0; i < loops.size(); ++i) if (area[i] > 0.0f) triangulate(loops[i], holes[i], out);
        if (pixels && std::abs(areaOf(out) - static_cast<f32>(solid)) > 0.01f) { out = {}; rectangles(std::move(on), static_cast<i32>(width), static_cast<i32>(height), out); }
        return out;
    }

    // =================================================================================
    // Tile maps
    // =================================================================================
    void TileGrid::set(i32 x, i32 y, u16 tile)
    {
        if (std::abs(x) > 8000 || std::abs(y) > 8000) return;
        if (x < x0 || y < y0 || x >= x0 + width || y >= y0 + height)
        {
            if (!tile) return;
            TileGrid n;
            n.x0 = width ? (std::min)(x0, x) : x;
            n.y0 = height ? (std::min)(y0, y) : y;
            n.width  = (width ? (std::max)(x0 + width, x + 1) : x + 1) - n.x0;
            n.height = (height ? (std::max)(y0 + height, y + 1) : y + 1) - n.y0;
            n.cells.assign(static_cast<usize>(n.width) * n.height, 0);
            for (i32 r = 0; r < height; ++r) std::copy_n(cells.begin() + static_cast<std::ptrdiff_t>(r) * width, width, n.cells.begin() + static_cast<std::ptrdiff_t>(r + y0 - n.y0) * n.width + (x0 - n.x0));
            *this = std::move(n);
        }
        cells[static_cast<usize>(y - y0) * width + (x - x0)] = tile;
    }
    void TileGrid::trim()
    {
        i32 ax = 1 << 30, ay = 1 << 30, bx = -(1 << 30), by = -(1 << 30);
        for (i32 y = y0; y < y0 + height; ++y) for (i32 x = x0; x < x0 + width; ++x) if (get(x, y)) { ax = (std::min)(ax, x); bx = (std::max)(bx, x); ay = (std::min)(ay, y); by = (std::max)(by, y); }
        if (bx < ax) { *this = {}; return; }
        if (ax == x0 && ay == y0 && bx == x0 + width - 1 && by == y0 + height - 1) return;
        TileGrid n;
        n.x0 = ax; n.y0 = ay; n.width = bx - ax + 1; n.height = by - ay + 1;
        for (i32 y = ay; y <= by; ++y) for (i32 x = ax; x <= bx; ++x) n.cells.push_back(get(x, y));
        *this = std::move(n);
    }
    std::string TileGrid::encode() const
    {
        if (cells.empty()) return {};
        std::string out = std::format("{} {} {} {}", x0, y0, width, height);
        for (usize i = 0; i < cells.size();)
        {
            usize n = 1;
            while (i + n < cells.size() && cells[i + n] == cells[i]) ++n;
            out += n > 1 ? std::format(" {}*{}", n, cells[i]) : std::format(" {}", cells[i]);
            i += n;
        }
        return out;
    }
    TileGrid TileGrid::decode(std::string_view text)
    {
        TileGrid g;
        const char *p = text.data(), *end = p + text.size();
        const auto number = [&](auto& v) { while (p < end && *p == ' ') ++p; const auto r = std::from_chars(p, end, v); p = r.ptr; return r.ec == std::errc{}; };
        if (!number(g.x0) || !number(g.y0) || !number(g.width) || !number(g.height) || g.width <= 0 || g.height <= 0 || static_cast<i64>(g.width) * g.height > 16'000'000) return {};
        const usize all = static_cast<usize>(g.width) * g.height;
        g.cells.reserve(all);
        for (u32 n = 0; g.cells.size() < all && number(n);)
        {
            u32 times = 1;
            if (p < end && *p == '*') { ++p; times = n; if (!number(n)) break; }
            g.cells.insert(g.cells.end(), (std::min)(static_cast<usize>(times), all - g.cells.size()), static_cast<u16>(n));
        }
        g.cells.resize(all, 0);
        return g;
    }

    void paintTile(TileGrid& grid, const SpriteSheet& sheet, i32 columns, i32 x, i32 y, u16 tile, i32 edges)
    {
        const auto setOf = [&](u16 t) {
            if (t && columns > 0) for (i32 i = 0; i < static_cast<i32>(sheet.edges.size()); ++i)
            {
                const i32 dx = (t - 1) % columns - sheet.edges[i].first % columns, dy = (t - 1) / columns - sheet.edges[i].first / columns;
                if (dx >= 0 && dy >= 0 && dx < 4 && dy < 4) return i;
            }
            return -1; };
        const auto fit = [&](i32 cx, i32 cy) {
            const i32 s = setOf(grid.get(cx, cy));
            if (s < 0) return;
            // A slope goes on into the ground below it and behind its high side.
            const auto slope = [&](u16 t, bool up, bool down) { const TileKind* k = t ? sheet.tile(t - 1) : nullptr; return k && ((up && k->shape == TileShape::SlopeUp) || (down && k->shape == TileShape::SlopeDown)); };
            const u16 above = grid.get(cx, cy + 1), right = grid.get(cx + 1, cy), left = grid.get(cx - 1, cy);
            const i32 mask = (setOf(above) == s || slope(above, true, true) ? 1 : 0) | (setOf(right) == s || slope(right, false, true) ? 2 : 0) | (setOf(grid.get(cx, cy - 1)) == s ? 4 : 0) | (setOf(left) == s || slope(left, true, false) ? 8 : 0);
            grid.set(cx, cy, static_cast<u16>(sheet.edges[s].first + mask % 4 + mask / 4 * columns + 1));
        };
        grid.set(x, y, tile && edges >= 0 && edges < static_cast<i32>(sheet.edges.size()) ? static_cast<u16>(sheet.edges[edges].first + 1) : tile);
        fit(x, y); fit(x, y + 1); fit(x + 1, y); fit(x, y - 1); fit(x - 1, y);
    }

    f32 tileSize(const SpriteSheet& s) { return static_cast<f32>(s.frameWidth) / s.pixelsPerMetre; }

    MeshData tileCollision(const TileGrid& grid, const SpriteSheet& sheet, f32 thickness)
    {
        std::unordered_map<i32, TileShape> shapes;
        for (const TileKind& t : sheet.tiles) shapes[t.frame] = t.shape;
        const auto shape = [&](i32 x, i32 y) {
            const u16 t = grid.get(x, y);
            if (!t) return TileShape::Nothing;
            const auto it = shapes.find(t - 1);
            return it == shapes.end() ? TileShape::Nothing : it->second;
        };
        // How far up a side of a tile is solid.
        const auto leftOf  = [](TileShape s) { return s == TileShape::Full || s == TileShape::SlopeDown ? 2 : s == TileShape::LowerHalf ? 1 : 0; };
        const auto rightOf = [](TileShape s) { return s == TileShape::Full || s == TileShape::SlopeUp ? 2 : s == TileShape::LowerHalf ? 1 : 0; };
        const auto lowOf   = [](TileShape s) { return s != TileShape::Nothing && s != TileShape::Platform; };

        const f32 w = tileSize(sheet), h = static_cast<f32>(sheet.frameHeight) / sheet.pixelsPerMetre, z = thickness * 0.5f;
        MeshData m;
        const auto wall = [&](Vec2 a, Vec2 b, bool fromAbove) {  // in tiles; the solid is on the right of a -> b, y goes up
            const Vec3 p{ a.x * w, a.y * h, 0 }, q{ b.x * w, b.y * h, 0 };
            const Vec3 n = Vec3{ -(q.y - p.y), q.x - p.x, 0 }.normalized();
            const u32 at = static_cast<u32>(m.vertices.size());
            for (const Vec3& c : { p + Vec3{ 0, 0, -z }, q + Vec3{ 0, 0, -z }, q + Vec3{ 0, 0, z }, p + Vec3{ 0, 0, z } })
                m.vertices.push_back({ c, n, Vec4((q - p).normalized(), fromAbove ? physics::kFromAboveMark : 1.0f), {} });
            if (Vec3::dot(Vec3::cross(m.vertices[at + 1].position - m.vertices[at].position, m.vertices[at + 2].position - m.vertices[at].position), n) > 0.0f) m.indices.insert(m.indices.end(), { at, at + 1, at + 2, at, at + 2, at + 3 });
            else m.indices.insert(m.indices.end(), { at, at + 2, at + 1, at, at + 3, at + 2 });
        };
        // Runs of level edges: floors, ceilings, half floors and platforms; then upright ones.
        for (i32 y = grid.y0; y <= grid.y0 + grid.height; ++y)
            for (const i32 kind : { 0, 1, 2, 3 })
            {
                i32 start = 0;
                bool open = false;
                for (i32 x = grid.x0; x <= grid.x0 + grid.width; ++x)
                {
                    const TileShape here = shape(x, y), under = shape(x, y - 1);
                    const bool now = kind == 0 ? under == TileShape::Full && !lowOf(here) : kind == 1 ? lowOf(here) && under != TileShape::Full : kind == 2 ? here == TileShape::LowerHalf : under == TileShape::Platform && !lowOf(here);
                    if (now && !open) start = x;
                    if (!now && open)
                    {
                        const f32 a = static_cast<f32>(start), b = static_cast<f32>(x), t = static_cast<f32>(y) + (kind == 2 ? 0.5f : 0.0f);
                        if (kind == 1) wall({ b, t }, { a, t }, false);
                        else wall({ a, t }, { b, t }, kind == 3);
                    }
                    open = now;
                }
            }
        for (i32 x = grid.x0; x <= grid.x0 + grid.width; ++x)
            for (const bool facesRight : { false, true })
            {
                f32 start = 0.0f, top = 0.0f;
                bool open = false;
                const auto close = [&] { if (open) { if (facesRight) wall({ static_cast<f32>(x), top }, { static_cast<f32>(x), start }, false); else wall({ static_cast<f32>(x), start }, { static_cast<f32>(x), top }, false); } open = false; };
                for (i32 y = grid.y0; y <= grid.y0 + grid.height; ++y)
                {
                    const i32 l = rightOf(shape(x - 1, y)), r = leftOf(shape(x, y));
                    const i32 low = facesRight ? r : l, high = facesRight ? l : r;
                    if (high <= low) { close(); continue; }
                    const f32 a = static_cast<f32>(y) + 0.5f * static_cast<f32>(low), b = static_cast<f32>(y) + 0.5f * static_cast<f32>(high);
                    if (open && a != top) close();
                    if (!open) { start = a; open = true; }
                    top = b;
                }
                close();
            }
        for (i32 y = grid.y0; y < grid.y0 + grid.height; ++y)
            for (i32 x = grid.x0; x < grid.x0 + grid.width; ++x)
            {
                const TileShape s = shape(x, y);
                const f32 a = static_cast<f32>(x), b = static_cast<f32>(y);
                if (s == TileShape::SlopeUp) wall({ a, b }, { a + 1, b + 1 }, false);
                if (s == TileShape::SlopeDown) wall({ a, b + 1 }, { a + 1, b }, false);
            }
        return m;
    }

    // =================================================================================
    // What is seen
    // =================================================================================
    namespace
    {
        constexpr u32 kRoom = 8;  // pixels around each frame in the texture: neighbours do not shine through when it is far away

        // The frames of an image, each with its edge repeated around it. What is not opaque gets the colour of what is.
        std::vector<u8> spread(const std::vector<u8>& rgba, u32 w, const SpriteSheet& s, i32 columns, i32 rows, u32& outW, u32& outH)
        {
            const u32 cw = static_cast<u32>(s.frameWidth) + 2 * kRoom, ch = static_cast<u32>(s.frameHeight) + 2 * kRoom;
            outW = cw * columns; outH = ch * rows;
            std::vector<u8> out(static_cast<usize>(outW) * outH * 4);
            for (i32 r = 0; r < rows; ++r)
                for (i32 c = 0; c < columns; ++c)
                {
                    const u32 sx = static_cast<u32>(s.margin + c * (s.frameWidth + s.spacing)), sy = static_cast<u32>(s.margin + r * (s.frameHeight + s.spacing));
                    for (u32 y = 0; y < ch; ++y)
                        for (u32 x = 0; x < cw; ++x)
                        {
                            const u32 fx = static_cast<u32>(std::clamp(static_cast<i32>(x) - static_cast<i32>(kRoom), 0, s.frameWidth - 1)), fy = static_cast<u32>(std::clamp(static_cast<i32>(y) - static_cast<i32>(kRoom), 0, s.frameHeight - 1));
                            std::copy_n(&rgba[(static_cast<usize>(sy + fy) * w + sx + fx) * 4], 4, &out[(static_cast<usize>(r * ch + y) * outW + c * cw + x) * 4]);
                        }
                }
            std::vector<u8> known(static_cast<usize>(outW) * outH);
            for (usize i = 0; i < known.size(); ++i) known[i] = out[i * 4 + 3] >= 128;
            for (u32 pass = 0; pass < kRoom; ++pass)
            {
                std::vector<u8> more = known;
                for (u32 y = 0; y < outH; ++y)
                    for (u32 x = 0; x < outW; ++x)
                    {
                        const usize i = static_cast<usize>(y) * outW + x;
                        if (known[i]) continue;
                        u32 sum[3]{}, n = 0;
                        const auto take = [&](usize k) { if (known[k]) { for (u32 q = 0; q < 3; ++q) sum[q] += out[k * 4 + q]; ++n; } };
                        if (x % cw > 0) take(i - 1);
                        if (x % cw + 1 < cw) take(i + 1);
                        if (y % ch > 0) take(i - outW);
                        if (y % ch + 1 < ch) take(i + outW);
                        if (!n) continue;
                        for (u32 q = 0; q < 3; ++q) out[i * 4 + q] = static_cast<u8>(sum[q] / n);
                        more[i] = 1;
                    }
                known.swap(more);
            }
            for (usize i = 0; i < known.size(); ++i) out[i * 4 + 3] = 255;
            return out;
        }

        void frameMesh(const content::SpriteAsset& a, const FlatMesh& flat, i32 frame, const Vec3& at, bool flip, bool back, MeshData& m)
        {
            const SpriteSheet& s = *a.sheet;
            const content::SpriteLook& k = *a.look;
            const f32 per = 1.0f / s.pixelsPerMetre, fw = static_cast<f32>(s.frameWidth), fh = static_cast<f32>(s.frameHeight);
            const f32 u0 = static_cast<f32>(frame % k.columns) * (fw + 2 * kRoom) + kRoom, v0 = static_cast<f32>(frame / k.columns) * (fh + 2 * kRoom) + kRoom;
            const u32 first = static_cast<u32>(m.vertices.size());
            for (const Vec2& p : flat.points)
            {
                Vertex v;
                v.position = at + Vec3{ (flip ? fw - p.x : p.x) * per, (fh - p.y) * per, 0.0f };
                v.normal   = { 0, 0, back ? 1.0f : -1.0f };
                v.tangent  = { flip ? -1.0f : 1.0f, 0.0f, 0.0f, back != flip ? 1.0f : -1.0f };
                v.uv       = { (u0 + p.x) / static_cast<f32>(k.atlasWidth), (v0 + p.y) / static_cast<f32>(k.atlasHeight) };
                m.vertices.push_back(v);
            }
            for (usize i = 0; i + 2 < flat.indices.size(); i += 3)
            {
                const u32 p = first + flat.indices[i], q = first + flat.indices[i + 1], r = first + flat.indices[i + 2];
                if (flip == back) m.indices.insert(m.indices.end(), { p, q, r });
                else m.indices.insert(m.indices.end(), { p, r, q });
            }
        }

        const FlatMesh& flatOf(content::SpriteAsset& a, i32 frame)
        {
            content::SpriteLook& k = *a.look;
            if (k.flats.size() < static_cast<usize>(k.columns) * k.rows) k.flats.resize(static_cast<usize>(k.columns) * k.rows);
            auto& f = k.flats[frame];
            if (!f)
            {
                const SpriteSheet& s = *a.sheet;
                f = std::make_shared<FlatMesh>(cutOut({ k.rgba.data(), k.width, k.height }, static_cast<u32>(s.margin + frame % k.columns * (s.frameWidth + s.spacing)), static_cast<u32>(s.margin + frame / k.columns * (s.frameHeight + s.spacing)),
                                                      static_cast<u32>(s.frameWidth), static_cast<u32>(s.frameHeight), s.cutoff, s.pixels));
            }
            return *f;
        }

        // One mesh for each frame and side. 0: there is nothing in it.
        u64 meshOf(content::AssetDatabase& assets, content::SpriteAsset& a, i32 frame, bool flip)
        {
            content::SpriteLook& k = *a.look;
            auto& known = k.meshes[static_cast<u32>(frame) * 2 + (flip ? 1u : 0u)];
            if (known.revision == a.revision) return known.mesh;
            known.revision = a.revision;
            const SpriteSheet& s = *a.sheet;
            const Vec3 at{ -(flip ? 1.0f - s.pivotX : s.pivotX) * static_cast<f32>(s.frameWidth) / s.pixelsPerMetre, -s.pivotY * static_cast<f32>(s.frameHeight) / s.pixelsPerMetre, 0.0f };
            MeshData m;
            const FlatMesh& flat = flatOf(a, frame);
            frameMesh(a, flat, frame, at, flip, false, m);
            frameMesh(a, flat, frame, at, flip, true, m);
            if (m.indices.empty()) return known.mesh = 0;
            const std::string path = std::format("generated://building/sprites/{:016x}/{}{}", a.id, frame, flip ? "f" : "");
            const u64 id = content::AssetDatabase::idFromPath(path);
            return known.mesh = assets.mesh(id) ? (assets.updateMesh(id, std::move(m), false) ? id : 0) : assets.addMesh(path, std::format("{} {}", a.name, frame), std::move(m), false);
        }

        u32 bits(const Vec3& c, f32 glow)
        {
            const auto b = [](f32 v) { return static_cast<u32>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); };
            return b(c.x) | b(c.y) << 8 | b(c.z) << 16 | static_cast<u32>(std::clamp(glow, 0.0f, 25.5f) * 10.0f + 0.5f) << 24;
        }
        u64 materialOf(content::AssetDatabase& assets, content::SpriteAsset& a, const Vec3& tint, f32 glow)
        {
            content::SpriteLook& k = *a.look;
            const u32 key = bits(tint, glow);
            auto& known = k.materials[key];
            if (known.revision == a.revision) return known.mesh;
            const SpriteSheet& s = *a.sheet;
            content::MaterialAsset m;
            m.name      = a.name;
            m.roughness = 0.9f;
            m.baseColor = s.lit ? tint : Vec3{};
            m.baseColorTexture.id = s.lit ? k.texture : 0;
            m.normalTexture.id    = k.normals;
            if (!s.lit) { m.emissive = tint; m.emissiveIntensity = 1.0f + glow; m.emissiveTexture.id = k.texture; }
            else if (glow > 0.0f || k.glow) { m.emissive = tint; m.emissiveIntensity = k.glow ? 1.0f + glow : glow; m.emissiveTexture.id = k.glow ? k.glow : k.texture; }
            if (s.pixels) m.flags |= content::kMaterialPixels;
            const std::string path = std::format("generated://building/sprites/{:016x}/m{:08x}", a.id, key);
            u64 id = content::AssetDatabase::idFromPath(path);
            if (content::MaterialAsset* old = assets.material(id))
            {
                m.id = old->id; m.path = old->path; m.tableIndex = old->tableIndex;
                *old = std::move(m);
            }
            else id = assets.addMaterial(path, std::move(m));
            known = { id, a.revision };
            return id;
        }
    }

    std::vector<u8> spriteFile(const content::AssetDatabase& assets, const std::string& path)
    {
        if (path.empty()) return {};
        std::ifstream f(std::filesystem::path(assets.contentRoot()) / path, std::ios::binary);
        return { std::istreambuf_iterator<char>(f), {} };
    }

    bool updateSpriteAsset(content::AssetDatabase& assets, u64 id, const std::string& text, std::string& error, const std::vector<std::vector<u8>>* files)
    {
        content::SpriteAsset* a = assets.sprite(id);
        if (!a) { error = "there is no such asset"; return false; }
        auto sheet = readSpriteSheet(text, error);
        if (!sheet) return false;
        std::vector<std::vector<u8>> bytes;
        if (files) bytes = *files;
        else for (const std::string* f : { &sheet->image, &sheet->normals, &sheet->glow }) bytes.push_back(spriteFile(assets, *f));
        bytes.resize(3);

        u64 made = 0x5B21;
        for (const auto& b : bytes) made = content::hashBytes(b.data(), b.size(), made);
        const i32 cut[] = { sheet->frameWidth, sheet->frameHeight, sheet->margin, sheet->spacing };
        made = content::hashBytes(cut, sizeof(cut), made);
        auto look = a->look;
        if (!look || look->hash != made)
        {
            auto n = std::make_shared<content::SpriteLook>();
            n->hash = made;
            const char* names[] = { "image", "normals", "glow" };
            u64* to[] = { &n->texture, &n->normals, &n->glow };
            for (u32 i = 0; i < 3; ++i)
            {
                if (bytes[i].empty()) { if (const std::string& f = i == 0 ? sheet->image : i == 1 ? sheet->normals : sheet->glow; !f.empty()) { error = std::format("'{}' is not there", f); if (i == 0) return false; } continue; }
                std::vector<u8> rgba;
                u32 w = 0, h = 0;
                if (!content::decodeImageMemory(bytes[i].data(), bytes[i].size(), rgba, w, h)) { error = std::format("the {} cannot be read", names[i]); return false; }
                if (i == 0)
                {
                    n->width = w; n->height = h;
                    n->columns = sheet->columns(w); n->rows = sheet->rows(h);
                    if (n->columns < 1 || n->rows < 1 || static_cast<i64>(n->columns) * n->rows > 65000) { error = std::format("frames of {} x {} do not fit into {} x {} pixels", sheet->frameWidth, sheet->frameHeight, w, h); return false; }
                    if (n->columns * (sheet->frameWidth + 2 * static_cast<i32>(kRoom)) > 16384 || n->rows * (sheet->frameHeight + 2 * static_cast<i32>(kRoom)) > 16384) { error = "too many frames for one texture"; return false; }
                }
                else if (w != n->width || h != n->height) { error = std::format("the {} are not as large as the image", names[i]); continue; }
                const std::vector<u8> atlas = spread(rgba, w, *sheet, n->columns, n->rows, n->atlasWidth, n->atlasHeight);
                *to[i] = assets.addTextureUncooked(std::format("generated://building/sprites/{:016x}/{}{:x}", id, names[i], made), std::format("{} {}", a->name, names[i]), atlas.data(), n->atlasWidth, n->atlasHeight, i != 1);
                if (i == 0) n->rgba = std::move(rgba);
            }
            if (bytes[0].empty()) { if (error.empty()) error = "it has no image yet"; if (!sheet->image.empty()) return false; n->columns = n->rows = 0; }
            if (a->look) { n->meshes = a->look->meshes; n->materials = a->look->materials; }  // the ids stay
            look = std::move(n);
        }
        else if (a->sheet && (a->sheet->cutoff != sheet->cutoff || a->sheet->pixels != sheet->pixels)) look->flats.clear();
        a->json  = text;
        a->sheet = std::make_shared<const SpriteSheet>(std::move(*sheet));
        a->look  = std::move(look);
        ++a->revision;
        return true;
    }

    u64 loadSpriteFile(content::AssetDatabase& assets, const std::string& path)
    {
        const std::vector<u8> bytes = spriteFile(assets, path);
        if (bytes.empty()) return 0;
        const u64 id = assets.addSprite(path, {});
        std::string error;
        if (!updateSpriteAsset(assets, id, std::string(bytes.begin(), bytes.end()), error) || !error.empty()) ACH_LOG_WARN("Sprites", "{}: {}", path, error);
        return id;
    }

    u32 scanSprites(content::AssetDatabase& assets)
    {
        namespace fs = std::filesystem;
        std::error_code ec;
        std::vector<std::string> files;
        for (auto it = fs::recursive_directory_iterator(assets.contentRoot() + "Content/Sprites", ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
            if (const std::string f = it->path().generic_string().substr(assets.contentRoot().size()); f.ends_with(kSpriteExtension)) files.push_back(f);
        std::ranges::sort(files);
        u32 n = 0;
        for (const std::string& f : files) n += loadSpriteFile(assets, f) != 0;
        return n;
    }

    // =================================================================================
    // Running
    // =================================================================================
    namespace
    {
        // The animation of what a character does, if the sheet has one by that name: Idle, Walk, Run, Jump, Fall, Climb, Swim.
        const SpriteAnimation* byMotion(const SpriteSheet& s, const CharacterControllerComponent& c)
        {
            const f32 pace = std::sqrt(c.velocity.x * c.velocity.x + c.velocity.z * c.velocity.z);
            const auto first = [&](std::initializer_list<const char*> names) -> const SpriteAnimation* { for (const char* n : names) if (const auto* a = s.animation(n)) return a; return nullptr; };
            if (c.swimming) return first({ "Swim", "Fall", "Idle" });
            if (!c.grounded && c.coyoteTimer <= 0.0f) return c.velocity.y > 0.0f ? first({ "Jump", "Fall", "Idle" }) : first({ "Fall", "Jump", "Idle" });
            if (pace > c.moveSpeed * 1.2f) return first({ "Run", "Walk", "Idle" });
            if (pace > 0.15f) return first({ "Walk", "Run", "Idle" });
            return first({ "Idle", "Walk" });
        }
    }

    void SpriteSystem::update(Scene& scene, content::AssetDatabase& assets, const SpriteEye& eye, f32 dt, bool playing)
    {
        ecs::Registry& reg = scene.registry();
        m_sprites = m_maps = 0;
        ++m_frame;
        const auto began = std::chrono::steady_clock::now();
        const auto show = [&](EntityId e, u64 mesh, u64 material, bool shadows) {
            if (!reg.has<MeshRendererComponent>(e)) reg.emplace<MeshRendererComponent>(e);
            MeshRendererComponent& mr = reg.get<MeshRendererComponent>(e);
            if (mr.mesh.id != mesh) mr.mesh.id = mesh;
            if (mr.material.id != material) mr.material.id = material;
            mr.castShadows = shadows;
        };
        static thread_local std::vector<EntityId> todo;
        todo.clear();
        reg.each<SpriteComponent, TransformComponent>([&](EntityId e, const SpriteComponent&, const TransformComponent&) { todo.push_back(e); });
        for (const EntityId e : todo)
        {
            ++m_sprites;
            SpriteComponent& sp = reg.get<SpriteComponent>(e);
            content::SpriteAsset* a = assets.sprite(sp.sheet.id);
            if (!a || !a->look || !a->look->columns) { show(e, 0, 0, false); continue; }
            const SpriteSheet& s = *a->sheet;
            const i32 count = a->look->columns * a->look->rows;
            if (!sp.made)  // all of them at once: no long frame when it first jumps
            {
                sp.made = true;
                for (const SpriteAnimation& an : s.animations) for (const i32 f : an.frames) if (f >= 0 && f < count) { (void)meshOf(assets, *a, f, false); (void)meshOf(assets, *a, f, true); }
            }
            TransformComponent& tr = reg.get<TransformComponent>(e);

            const SpriteAnimation* an = s.animation(sp.animation);
            bool flip = sp.flip;
            if (sp.byMotion && playing)
            {
                EntityId who = e;
                while (scene.isValid(who) && !reg.has<CharacterControllerComponent>(who)) who = scene.parentOf(who);
                if (scene.isValid(who))
                {
                    const CharacterControllerComponent& c = reg.get<CharacterControllerComponent>(who);
                    if (const SpriteAnimation* now = byMotion(s, c); now && !sp.once) { an = now; if (sp.animation != now->name) { sp.animation = now->name; sp.time = 0.0f; } }
                    const f32 across = Vec3::dot(Vec3{ std::sin(c.yaw), 0.0f, std::cos(c.yaw) }, eye.right);
                    if (std::abs(across) > 0.2f && (c.facing || std::abs(c.velocity.x) + std::abs(c.velocity.z) > 0.1f)) sp.flip = across < 0.0f;
                    flip = sp.flip;
                }
            }
            i32 frame = sp.frame;
            if (an && !an->frames.empty())
            {
                if (playing && sp.playing) sp.time += dt * sp.speed;
                const f32 at = (std::max)(sp.time, 0.0f) * an->speed;
                const i32 n = static_cast<i32>(an->frames.size());
                i32 i = static_cast<i32>(at);
                sp.finished = !an->loops && i >= n;
                if (sp.finished && sp.once) sp.once = false;  // the motion takes over again
                i = an->loops ? i % n : (std::min)(i, n - 1);
                if (an->loops && at > 1e6f) sp.time = 0.0f;
                frame = an->frames[i];
            }
            frame = std::clamp(frame, 0, count - 1);
            sp.shown = frame;
            show(e, meshOf(assets, *a, frame, flip), materialOf(assets, *a, sp.color, sp.glow), s.castShadows);

            // The picture of a character does not turn edge-on with it.
            const SpriteFacing facing = sp.facing == SpriteFacing::Fixed && sp.byMotion && playing ? SpriteFacing::Upright : sp.facing;
            if (facing != SpriteFacing::Fixed)
            {
                // The picture looks against z: it is turned so that z goes away from the eye.
                Vec3 ahead = eye.forward;
                if (!eye.flat) ahead = (tr.worldPosition - eye.position).toFloat();
                if (facing == SpriteFacing::Upright) ahead.y = 0.0f;
                if (ahead.lengthSq() > 1e-6f)
                {
                    ahead = ahead.normalized();
                    const f32 yaw = std::atan2(ahead.x, ahead.z), pitch = -std::asin(std::clamp(ahead.y, -1.0f, 1.0f));
                    Quat want = Quat::fromAxisAngle({ 0, 1, 0 }, yaw) * Quat::fromAxisAngle({ 1, 0, 0 }, pitch);
                    for (EntityId p = scene.parentOf(e); scene.isValid(p); p = scene.parentOf(p)) want = reg.get<TransformComponent>(p).rotation.conjugate() * want;
                    tr.rotation = want.normalized();
                }
            }
        }

        todo.clear();
        reg.each<TileMapComponent, TransformComponent>([&](EntityId e, const TileMapComponent&, const TransformComponent&) { todo.push_back(e); });
        for (const EntityId e : todo)
        {
            ++m_maps;
            TileMapComponent& tm = reg.get<TileMapComponent>(e);
            content::SpriteAsset* a = assets.sprite(tm.sheet.id);
            const u64 uuid = scene.uuid(e);
            Map& m = m_of[uuid];
            m.seen = m_frame;
            if (!m.number) { if (m_free.empty()) m.number = ++m_numbers; else { m.number = m_free.back(); m_free.pop_back(); } }
            if (!a || !a->look || !a->look->columns) { show(e, 0, 0, false); tm.solidMesh = 0; m.hash = 0; continue; }
            u64 hash = content::hashBytes(tm.tiles.data(), tm.tiles.size(), 0x711E);
            const auto mix = [&](const auto& v) { hash = content::hashBytes(&v, sizeof(v), hash); };
            mix(a->id); mix(a->revision); mix(tm.thickness); mix(tm.solid);
            if (m.hash != hash)
            {
                m.hash = hash;
                const TileGrid grid = TileGrid::decode(tm.tiles);
                const SpriteSheet& s = *a->sheet;
                const f32 w = tileSize(s), h = static_cast<f32>(s.frameHeight) / s.pixelsPerMetre;
                const i32 count = a->look->columns * a->look->rows;
                const auto store = [&](const char* what, MeshData data, u64& to) {
                    if (data.indices.empty()) { to = 0; return; }
                    const std::string path = std::format("generated://building/tiles/{}{}", what, m.number);
                    const u64 id = content::AssetDatabase::idFromPath(path);
                    to = assets.mesh(id) ? (assets.updateMesh(id, std::move(data), false) ? id : 0) : assets.addMesh(path, std::format("Tiles {}", m.number), std::move(data), false);
                };
                MeshData data;
                for (i32 y = grid.y0; y < grid.y0 + grid.height; ++y)
                    for (i32 x = grid.x0; x < grid.x0 + grid.width; ++x)
                        if (const u16 t = grid.get(x, y); t && t <= count) frameMesh(*a, flatOf(*a, t - 1), t - 1, { static_cast<f32>(x) * w, static_cast<f32>(y) * h, 0.0f }, false, false, data);
                store("", std::move(data), m.mesh);
                if (tm.solid) store("solid", tileCollision(grid, s, tm.thickness), m.solid);
                else m.solid = 0;
            }
            show(e, m.mesh, materialOf(assets, *a, tm.color, 0.0f), a->sheet->castShadows);
            tm.solidMesh = m.solid;
            if (m.solid)
            {
                if (!reg.has<ColliderComponent>(e)) reg.emplace<ColliderComponent>(e);
                ColliderComponent& c = reg.get<ColliderComponent>(e);
                c.shape   = ColliderShape::Mesh;
                c.mesh.id = m.solid;
            }
        }
        if (m_frame % 64 == 0) std::erase_if(m_of, [&](const auto& it) { if (it.second.seen + 2 >= m_frame) return false; m_free.push_back(it.second.number); return true; });
        m_ms = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - began).count();
    }

    // =================================================================================
    // Questions
    // =================================================================================
    bool tileAt(const Scene& scene, const content::AssetDatabase& assets, EntityId map, const DVec3& place, i32& x, i32& y)
    {
        const TileMapComponent* tm = scene.registry().tryGet<TileMapComponent>(map);
        const content::SpriteAsset* a = tm ? assets.sprite(tm->sheet.id) : nullptr;
        if (!a || !a->sheet) return false;
        const TransformComponent& t = scene.registry().get<TransformComponent>(map);
        const Vec3 p = t.world.withTranslation({}).inverse().transformVector((place - t.worldPosition).toFloat());
        x = static_cast<i32>(std::floor(p.x / tileSize(*a->sheet)));
        y = static_cast<i32>(std::floor(p.y * a->sheet->pixelsPerMetre / static_cast<f32>(a->sheet->frameHeight)));
        return true;
    }
    const TileKind* tileKindAt(const Scene& scene, const content::AssetDatabase& assets, EntityId map, const DVec3& place)
    {
        i32 x = 0, y = 0;
        if (!tileAt(scene, assets, map, place, x, y)) return nullptr;
        const TileMapComponent& tm = scene.registry().get<TileMapComponent>(map);
        const u16 t = TileGrid::decode(tm.tiles).get(x, y);
        return t ? assets.sprite(tm.sheet.id)->sheet->tile(t - 1) : nullptr;
    }

    // =================================================================================
    // Self-test
    // =================================================================================
    std::string checkSprites()
    {
        // ---- outlines: what is cut out covers exactly what is opaque ----
        u32 seed = 7;
        const auto rnd = [&] { seed = seed * 1664525u + 1013904223u; return static_cast<f32>(seed >> 8) / 16777216.0f; };
        for (u32 round = 0; round < 60; ++round)
        {
            const u32 w = 3 + round % 14, h = 3 + round % 9;
            std::vector<u8> img(static_cast<usize>(w) * h * 4, 0);
            const f32 full = 0.25f + 0.65f * rnd();
            f32 want = 0.0f;
            for (u32 i = 0; i < w * h; ++i) if (rnd() < full) { img[i * 4 + 3] = 255; want += 1.0f; }
            const FlatMesh m = cutOut({ img.data(), w, h }, 0, 0, w, h, 0.5f, true);
            f32 area = 0.0f;
            std::vector<f32> cover(static_cast<usize>(w) * h, 0.0f);
            for (usize i = 0; i < m.indices.size(); i += 3)
            {
                const Vec2 &a = m.points[m.indices[i]], &b = m.points[m.indices[i + 1]], &c = m.points[m.indices[i + 2]];
                const f32 t = cross(a, b, c) * 0.5f;
                if (t < 0.0f) return std::format("picture {}: a triangle looks away", round);
                area += t;
                for (u32 k = 0; k < w * h; ++k)
                {
                    const Vec2 p{ static_cast<f32>(k % w) + 0.4871f, static_cast<f32>(k / w) + 0.5237f };
                    if (cross(a, b, p) > 0 && cross(b, c, p) > 0 && cross(c, a, p) > 0) cover[k] += 1.0f;
                }
            }
            if (std::abs(area - want) > 0.01f) return std::format("picture {}: {:.2f} pixels cut out of {:.0f}", round, area, want);
            for (u32 k = 0; k < w * h; ++k) if (cover[k] != (img[k * 4 + 3] ? 1.0f : 0.0f)) return std::format("picture {}: pixel {}, {} is covered {} times", round, k % w, k / w, cover[k]);
        }
        {
            // A soft ring: as large as it should be, with few corners.
            constexpr u32 n = 128;
            std::vector<u8> img(n * n * 4, 0);
            for (u32 y = 0; y < n; ++y)
                for (u32 x = 0; x < n; ++x)
                {
                    const f32 r = std::sqrt((x + 0.5f - 64) * (x + 0.5f - 64) + (y + 0.5f - 64) * (y + 0.5f - 64));
                    img[(y * n + x) * 4 + 3] = static_cast<u8>(std::clamp((std::min)(50.0f - r, r - 25.0f) + 0.5f, 0.0f, 1.0f) * 255.0f);
                }
            const FlatMesh m = cutOut({ img.data(), n, n }, 0, 0, n, n, 0.5f, false);
            f32 area = 0.0f;
            for (usize i = 0; i < m.indices.size(); i += 3) area += cross(m.points[m.indices[i]], m.points[m.indices[i + 1]], m.points[m.indices[i + 2]]) * 0.5f;
            const f32 want = kPi * (50.0f * 50.0f - 25.0f * 25.0f);
            if (std::abs(area / want - 1.0f) > 0.01f || m.points.size() > 120) return std::format("a ring: {:.0f} of {:.0f} pixels with {} corners", area, want, m.points.size());
        }

        // ---- sheets ----
        std::string error;
        SpriteSheet s;
        s.image = "a.png"; s.frameWidth = 16; s.frameHeight = 16; s.margin = 1; s.spacing = 2; s.pixelsPerMetre = 16; s.lit = false;
        s.animations = { { "Walk", { 3, 4, 5, 4 }, 8.0f, true }, { "Die", { 9 }, 4.0f, false } };
        s.tiles = { { 0, TileShape::Full, "Stone" }, { 1, TileShape::SlopeUp }, { 2, TileShape::SlopeDown }, { 3, TileShape::LowerHalf }, { 4, TileShape::Platform } };
        for (i32 i = 0; i < 16; ++i) s.tiles.push_back({ 64 + i % 4 + i / 4 * 8, TileShape::Full });
        s.edges = { { "Grass", 64 } };
        const auto back = readSpriteSheet(writeSpriteSheet(s), error);
        if (!back || writeSpriteSheet(*back) != writeSpriteSheet(s) || back->animations[0].frames != s.animations[0].frames || back->tiles[4].shape != TileShape::Platform) return "a sheet does not come back as it was: " + error;
        if (readSpriteSheet("{}", error)) return "anything passes for a sheet";
        if (s.columns(145) != 8 || s.rows(37) != 2) return std::format("{} columns, {} rows", s.columns(145), s.rows(37));

        // ---- maps ----
        TileGrid g;
        g.set(5, -3, 7); g.set(-2, 4, 9); g.set(0, 0, 1);
        if (const TileGrid r = TileGrid::decode(g.encode()); r.get(5, -3) != 7 || r.get(-2, 4) != 9 || r.get(0, 0) != 1 || r.get(1, 1) != 0 || r.get(99, 99) != 0 || r.cells != g.cells) return "a map does not come back as it was";
        g.set(5, -3, 0); g.set(-2, 4, 0); g.trim();
        if (g.width != 1 || g.height != 1 || g.get(0, 0) != 1) return "trimming a map";
        if (!TileGrid::decode("1 2 x").cells.empty() || !TileGrid::decode("").cells.empty()) return "a broken map";

        TileGrid e;
        for (i32 y = 0; y < 3; ++y) for (i32 x = 0; x < 3; ++x) paintTile(e, s, 8, x, y, 1, 0);
        const auto maskOf = [&](i32 x, i32 y) { const i32 f = e.get(x, y) - 1 - 64; return f % 8 + f / 8 * 4; };
        if (maskOf(1, 1) != 15 || maskOf(0, 0) != 3 || maskOf(2, 2) != 12 || maskOf(1, 0) != 11) return std::format("edges: {} {} {} {}", maskOf(1, 1), maskOf(0, 0), maskOf(2, 2), maskOf(1, 0));
        paintTile(e, s, 8, 1, 1, 0, 0);
        if (e.get(1, 1) || maskOf(1, 0) != 10) return "edges after taking one away";
        paintTile(e, s, 8, 2, 3, 2, -1); paintTile(e, s, 8, -1, 0, 2, -1);  // slopes on it and beside it
        if (maskOf(2, 2) != 13 || maskOf(0, 0) != 11) return std::format("ground beside slopes: {} {}", maskOf(2, 2), maskOf(0, 0));

        // ---- what is solid ----
        TileGrid c;
        for (i32 x = 0; x < 6; ++x) c.set(x, 0, 1);           // a floor of six
        c.set(1, 1, 2); c.set(2, 1, 1); c.set(3, 1, 3);       // up, flat, down
        c.set(5, 1, 4); c.set(0, 4, 5); c.set(1, 4, 5);       // half a step; a platform
        const MeshData m = tileCollision(c, s, 1.0f);
        f32 up = 0.0f, platform = 0.0f, length = 0.0f;
        Vec3 all{};
        for (usize i = 0; i + 2 < m.indices.size(); i += 3)
        {
            const Vertex &p = m.vertices[m.indices[i]], &q = m.vertices[m.indices[i + 1]], &r = m.vertices[m.indices[i + 2]];
            const Vec3 n = Vec3::cross(q.position - p.position, r.position - p.position) * 0.5f;
            if (Vec3::dot(n, p.normal) <= 0.0f) return "a wall of a map looks inwards";
            if (p.tangent.w == physics::kFromAboveMark) { platform += n.length(); continue; }
            all += n;
            length += n.length();
            if (p.normal.y > 0.99f) up += n.length();
        }
        // Around the outside: 6 below, 1 + 1.5 at the sides, on top 1 (left) + 1 (middle) + 1 (between) + 1 (half step), 0.5 inside of the step, and two slopes.
        const f32 want = 6.0f + 1.0f + 1.5f + 4.0f + 0.5f + 2.0f * std::sqrt(2.0f);
        if (all.length() > 1e-3f || std::abs(up - 4.0f) > 1e-3f || std::abs(platform - 2.0f) > 1e-3f || std::abs(length - want) > 1e-3f) return std::format("around a map: {:.3f} of {:.3f} m, {:.3f} m floor, {:.3f} m platform, open by {:.4f}", length, want, up, platform, all.length());
        return {};
    }
}
