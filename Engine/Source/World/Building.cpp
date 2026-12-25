#include <Acheron/World/Building.h>
#include <Acheron/Content/TextureCooker.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Physics/CollisionShapes.h>
#include <Acheron/World/LargeTerrain.h>
#include <Acheron/World/Terrain.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>

namespace acheron::world
{
    using content::MeshData;
    using content::Vertex;

    // =================================================================================
    // Rays
    // =================================================================================
    SurfaceRays::SurfaceRays(const Scene& scene, std::span<const EntityId> without) { collect(scene, nullptr, nullptr, without); }
    SurfaceRays::SurfaceRays(const Scene& scene, const DVec3& low, const DVec3& high, std::span<const EntityId> without) { collect(scene, &low, &high, without); }

    void SurfaceRays::collect(const Scene& scene, const DVec3* low, const DVec3* high, std::span<const EntityId> without)
    {
        m_scene = &scene;
        const ecs::Registry& reg = scene.registry();
        reg.each<MeshRendererComponent, TransformComponent>([&](EntityId e, const MeshRendererComponent& mr, const TransformComponent& t) {
            if (!mr.visible || mr.hiddenHere || mr.shown == ~0ull || reg.has<SkinnedMeshComponent>(e)) return;
            const content::MeshAsset* mesh = scene.mesh(mr.mesh.id);
            if (!mesh || mesh->skinned || mesh->cpuIndices.size() < 3) return;
            Item it{ e, nullptr, t.world.withTranslation({}), {}, t.worldPosition, {} };
            it.bounds = mesh->bounds.transformed(it.world);
            if (low)
                for (i32 i = 0; i < 3; ++i)
                    if (it.position[i] + it.bounds.max[i] < (*low)[i] || it.position[i] + it.bounds.min[i] > (*high)[i]) return;
            for (const EntityId w : without) if (w == e || scene.isAncestor(w, e)) return;
            it.inverse = it.world.inverse();
            it.mesh    = physics::collisionMeshOf(*mesh);
            if (it.mesh) m_items.push_back(std::move(it));
        });
    }

    bool SurfaceRays::cast(const DVec3& from, const Vec3& direction, f32 reach, SurfaceHit& hit) const
    {
        f32 best = reach;
        bool found = false;
        for (const Item& it : m_items)
        {
            const Vec3 at = (from - it.position).toFloat();
            f32 a = 0.0f, b = best;
            for (i32 i = 0; i < 3; ++i)
            {
                const f32 d = std::abs(direction[i]) > 1e-9f ? direction[i] : 1e-9f;
                const f32 s = (it.bounds.min[i] - 1e-3f - at[i]) / d, t = (it.bounds.max[i] + 1e-3f - at[i]) / d;
                a = (std::max)(a, (std::min)(s, t));
                b = (std::min)(b, (std::max)(s, t));
            }
            if (a > b) continue;
            const Vec3 o = it.inverse.transformVector(at), d = it.inverse.transformVector(direction);  // `d` keeps its length: distances stay those of the world
            const physics::CollisionMesh& m = *it.mesh;
            m.tree.ray(o, d, best, 0.0f, [&](u32 triangle, f32& far_) {
                const Vec3 &n = m.normals[triangle], &p = m.points[m.indices[triangle * 3]], &q = m.points[m.indices[triangle * 3 + 1]], &r = m.points[m.indices[triangle * 3 + 2]];
                const f32 towards = Vec3::dot(n, d);
                if (towards > -1e-9f) return;  // its back
                const f32 t = Vec3::dot(n, p - o) / towards;
                if (t < 0.0f || t >= far_) return;
                const Vec3 x = o + d * t;
                const f32 u = Vec3::dot(Vec3::cross(q - p, x - p), n), v = Vec3::dot(Vec3::cross(r - q, x - q), n), w = Vec3::dot(Vec3::cross(p - r, x - r), n);
                const f32 e = 1e-7f;
                if (!((u >= -e && v >= -e && w >= -e) || (u <= e && v <= e && w <= e))) return;
                far_  = t;
                found = true;
                hit.entity = it.entity;
                hit.normal = Vec3{ Vec3::dot(n, it.inverse.transformVector({ 1, 0, 0 })), Vec3::dot(n, it.inverse.transformVector({ 0, 1, 0 })), Vec3::dot(n, it.inverse.transformVector({ 0, 0, 1 })) }.normalized();
            });
        }
        m_scene->registry().each<TerrainComponent, TransformComponent>([&](EntityId e, const TerrainComponent& tc, const TransformComponent& t) {
            Vec3 at{};
            if (!raycastTerrain(tc, t.world, from.toFloat(), direction, at)) return;
            const f32 d = (DVec3(at) - from).toFloat().length();
            if (d >= best) return;
            best       = d;
            found      = true;
            hit.entity = e;
            hit.normal = sampleTerrainNormal(tc, t.world, at.x, at.z);
        });
        m_scene->registry().each<LargeTerrainComponent, TransformComponent>([&](EntityId e, const LargeTerrainComponent& tc, const TransformComponent& t) {
            f32 d = 0.0f;
            if (!tc.store || !raycastLargeTerrain(tc, t, from, direction, best, d) || d >= best) return;
            best       = d;
            found      = true;
            hit.entity = e;
            f32 h = 0.0f;
            const DVec3 at = from + DVec3(direction * d);
            if (!sampleSceneTerrain(*m_scene, at.x, at.z, h, hit.normal)) hit.normal = { 0, 1, 0 };
        });
        if (found)
        {
            hit.distance = best;
            hit.point    = from + DVec3(direction) * static_cast<f64>(best);
        }
        return found;
    }

    bool SurfaceRays::ground(const DVec3& at, SurfaceHit& hit) const
    {
        if (f32 height = 0.0f; sampleSceneTerrain(*m_scene, at.x, at.z, height, hit.normal))
        {
            hit.entity = ecs::kNullEntity;
            hit.point  = { at.x, height, at.z };
            return true;
        }
        f64 best = 1e30;
        DVec3 from = at + DVec3{ 0, 20, 0 };  // what is higher is a roof
        SurfaceHit h;
        for (u32 i = 0; i < 16 && cast(from, { 0, -1, 0 }, 1000.0f, h); ++i)
        {
            const f64 off = std::abs(h.point.y - at.y);
            if (off >= best) break;  // only further from here on
            best = off;
            hit  = h;
            from = h.point - DVec3{ 0, 1e-3, 0 };
        }
        return best < 1e29;
    }

    // =================================================================================
    // Curves: cubic pieces with centripetal Catmull-Rom tangents (no loops or cusps between uneven points)
    // =================================================================================
    namespace
    {
        Vec3 hermite(const SplineCurve::Knot& a, const SplineCurve::Knot& b, f32 u)
        {
            const f32 u2 = u * u, u3 = u2 * u;
            return a.place * (2 * u3 - 3 * u2 + 1) + a.out * (u3 - 2 * u2 + u) + b.place * (3 * u2 - 2 * u3) + b.in * (u3 - u2);
        }
        Vec3 slope(const SplineCurve::Knot& a, const SplineCurve::Knot& b, f32 u)
        {
            const f32 u2 = u * u;
            return a.place * (6 * u2 - 6 * u) + a.out * (3 * u2 - 4 * u + 1) + b.place * (6 * u - 6 * u2) + b.in * (3 * u2 - 2 * u);
        }
        Quat along(const Vec3& forward, const Vec3& up)
        {
            const Quat q = Quat::fromAxisAngle({ 0, 1, 0 }, std::atan2(forward.x, forward.z)) * Quat::fromAxisAngle({ 1, 0, 0 }, -std::asin(std::clamp(forward.y, -1.0f, 1.0f)));
            const Vec3 x = q.rotate({ 1, 0, 0 }), y = q.rotate({ 0, 1, 0 });
            return (q * Quat::fromAxisAngle({ 0, 0, 1 }, std::atan2(-Vec3::dot(up, x), Vec3::dot(up, y)))).normalized();
        }
    }

    void SplineCurve::finish(std::span<const u8> corners)
    {
        const u32 n = static_cast<u32>(knots.size());
        sums.assign(1, 0.0f);
        length = 0.0f;
        if (n < 2) return;
        if (n < 3) closed = false;
        const auto sharp = [&](u32 i) { return i < corners.size() && corners[i] != 0; };
        for (u32 i = 0; i < n; ++i)
        {
            const bool first = !closed && i == 0, last = !closed && i == n - 1;
            const Vec3 &p = knots[i].place, before = p - knots[(i + n - 1) % n].place, after = knots[(i + 1) % n].place - p;
            if (first || last || sharp(i)) { knots[i].in = before; knots[i].out = after; continue; }
            const f32 a = (std::max)(std::sqrt(before.length()), 1e-3f), b = (std::max)(std::sqrt(after.length()), 1e-3f);
            const Vec3 t = before / a - (before + after) / (a + b) + after / b;
            knots[i].in  = t * a;
            knots[i].out = t * b;
        }
        if (!closed)  // the ends bend like what comes next
        {
            const auto end = [&](Vec3 way, const Vec3& next) { return (way * 3.0f - next) * 0.5f; };
            if (n > 2 && !sharp(0)) knots[0].out = end(knots[1].place - knots[0].place, knots[1].in);
            if (n > 2 && !sharp(n - 1)) knots[n - 1].in = end(knots[n - 1].place - knots[n - 2].place, knots[n - 2].out);
        }
        for (u32 s = 0; s < parts(); ++s)
        {
            const Knot &a = knots[s], &b = knots[(s + 1) % n];
            Vec3 was = a.place;
            for (u32 k = 1; k <= kSteps; ++k)
            {
                const Vec3 now = hermite(a, b, static_cast<f32>(k) / kSteps);
                length += (now - was).length();
                sums.push_back(length);
                was = now;
            }
        }
    }

    SplineCurve::Point SplineCurve::at(f32 distance) const
    {
        Point out{};
        if (parts() == 0) { if (!knots.empty()) out.position = knots[0].place; return out; }
        if (closed && length > 0.0f) { distance = std::fmod(distance, length); if (distance < 0.0f) distance += length; }
        distance = std::clamp(distance, 0.0f, length);
        const usize k = std::clamp<usize>(static_cast<usize>(std::ranges::upper_bound(sums, distance) - sums.begin()), 1, sums.size() - 1);
        const f32 piece = sums[k] - sums[k - 1], in = piece > 1e-7f ? (distance - sums[k - 1]) / piece : 0.0f;
        const u32 part = static_cast<u32>(k - 1) / kSteps;
        const f32 u = (static_cast<f32>((k - 1) % kSteps) + in) / kSteps;
        const Knot &a = knots[part], &b = knots[(part + 1) % knots.size()];
        out.position = hermite(a, b, u);
        Vec3 way = slope(a, b, u);
        if (way.lengthSq() < 1e-10f) way = b.place - a.place;
        if (way.lengthSq() < 1e-10f) way = { 0, 0, 1 };
        out.forward = way.normalized();
        const f32 soft = u * u * (3.0f - 2.0f * u);
        out.width = a.width + (b.width - a.width) * soft;
        out.right = Vec3::cross({ 0, 1, 0 }, out.forward);
        out.right = out.right.lengthSq() > 1e-6f ? out.right.normalized() : Vec3{ 1, 0, 0 };
        out.up    = Vec3::cross(out.forward, out.right).normalized();
        if (const f32 roll = a.roll + (b.roll - a.roll) * soft; roll != 0.0f)
        {
            const f32 c = std::cos(roll), s = std::sin(roll);
            const Vec3 r = out.right, y = out.up;
            out.right = r * c - y * s;
            out.up    = y * c + r * s;
        }
        return out;
    }

    f32 SplineCurve::nearest(const Vec3& place) const
    {
        f32 best = 0.0f, bestD = 1e30f;
        const u32 n = static_cast<u32>(knots.size());
        for (u32 s = 0; s < parts(); ++s)
        {
            Vec3 was = knots[s].place;
            for (u32 k = 1; k <= kSteps; ++k)
            {
                const Vec3 now = hermite(knots[s], knots[(s + 1) % n], static_cast<f32>(k) / kSteps), way = now - was;
                const f32 t = std::clamp(Vec3::dot(place - was, way) / (std::max)(way.lengthSq(), 1e-12f), 0.0f, 1.0f), d = (was + way * t - place).lengthSq();
                if (d < bestD) { bestD = d; const usize i = static_cast<usize>(s) * kSteps + k; best = sums[i - 1] + (sums[i] - sums[i - 1]) * t; }
                was = now;
            }
        }
        return best;
    }

    SplineCurve splineOf(const Scene& scene, EntityId spline)
    {
        SplineCurve c;
        const auto* s = scene.isValid(spline) ? scene.registry().tryGet<SplineComponent>(spline) : nullptr;
        if (!s) return c;
        std::vector<u8> corners;
        for (const EntityId e : scene.childrenOf(spline))
            if (const auto* p = scene.registry().tryGet<SplinePointComponent>(e))
            {
                const TransformComponent& t = scene.registry().get<TransformComponent>(e);
                c.knots.push_back({ t.position.toFloat(), {}, {}, p->width, p->rollDegrees * kDegToRad });
                corners.push_back(p->corner);
            }
        c.closed = s->closed;
        c.finish(corners);
        return c;
    }

    EntityId splineAbove(const Scene& scene, EntityId e)
    {
        for (; scene.isValid(e); e = scene.parentOf(e)) if (scene.registry().has<SplineComponent>(e)) return e;
        return ecs::kNullEntity;
    }

    bool splinePointInWorld(const Scene& scene, EntityId spline, f32 distance, DVec3& place, Vec3& forward, Vec3& up)
    {
        const SplineCurve c = splineOf(scene, spline);
        if (c.parts() == 0) return false;
        const SplineCurve::Point p = c.at(distance);
        const TransformComponent& t = scene.registry().get<TransformComponent>(spline);
        place   = t.worldPosition + DVec3(t.world.transformVector(p.position));
        forward = t.world.transformVector(p.forward).normalized();
        up      = t.world.transformVector(p.up).normalized();
        return true;
    }

    void updateSplineFollowers(Scene& scene, f32 dt)
    {
        scene.registry().each<SplineFollowerComponent, TransformComponent>([&](EntityId e, SplineFollowerComponent& f, TransformComponent& t) {
            if (scene.localPlayer() > 0 && scene.registry().has<NetworkComponent>(e)) return;  // T25.8
            const EntityId spline = scene.find(f.spline);
            if (!f.moving || !scene.isValid(spline)) return;
            const SplineCurve c = splineOf(scene, spline);
            if (c.parts() == 0) return;
            f.distance += f.speed * (f.back ? -dt : dt);
            f.arrived = false;
            if (c.closed && f.atEnd != SplineEnd::Return) { f.distance = std::fmod(f.distance, c.length); if (f.distance < 0.0f) f.distance += c.length; }
            else if (f.distance > c.length || f.distance < 0.0f)
            {
                const bool high = f.distance > c.length;
                f.arrived = true;
                if (f.atEnd == SplineEnd::Again) f.distance = high ? 0.0f : c.length;
                else if (f.atEnd == SplineEnd::Return) { f.distance = high ? 2.0f * c.length - f.distance : -f.distance; f.back = !f.back; f.distance = std::clamp(f.distance, 0.0f, c.length); }
                else { f.distance = high ? c.length : 0.0f; f.moving = false; }
            }
            const SplineCurve::Point p = c.at(f.distance);
            const TransformComponent& st = scene.registry().get<TransformComponent>(spline);
            const DVec3 place = st.worldPosition + DVec3(st.world.transformVector(p.position + p.right * f.offset.x + p.up * f.offset.y + p.forward * f.offset.z));
            const Vec3 up = f.upright ? Vec3{ 0, 1, 0 } : st.world.transformVector(p.up).normalized();
            Vec3 way = st.world.transformVector(p.forward).normalized();
            if (f.upright) { way.y = 0.0f; way = way.lengthSq() > 1e-6f ? way.normalized() : Vec3{ 0, 0, 1 }; }
            const EntityId parent = scene.parentOf(e);
            Quat turn = along(way, up);
            if (scene.isValid(parent))
            {
                const TransformComponent& pt = scene.registry().get<TransformComponent>(parent);
                const Mat4 inverse = pt.world.withTranslation({}).inverse();
                t.position = DVec3(inverse.transformVector((place - pt.worldPosition).toFloat()));
                turn = along(inverse.transformVector(way).normalized(), inverse.transformVector(up).normalized());
            }
            else t.position = place;
            if (f.turns) t.rotation = turn;
        });
    }

    // =================================================================================
    // Meshes
    // =================================================================================
    namespace
    {
        struct Maker
        {
            MeshData mesh;
            f32 tile{ 2.0f };  // m that the texture covers

            // Corners in order around the face; texture directions `u` and `v` in metres
            void face(std::initializer_list<Vec3> corners, const Vec3& n, const Vec3& u, const Vec3& v)
            {
                const u32 base = static_cast<u32>(mesh.vertices.size());
                for (const Vec3& p : corners)
                {
                    Vertex x{};
                    x.position = p;
                    x.normal   = n;
                    x.tangent  = Vec4(u, Vec3::dot(Vec3::cross(n, u), v) < 0.0f ? -1.0f : 1.0f);
                    x.uv       = { Vec3::dot(p, u) / tile, Vec3::dot(p, v) / tile };
                    mesh.vertices.push_back(x);
                }
                for (u32 i = 2; i < corners.size(); ++i) mesh.indices.insert(mesh.indices.end(), { base, base + i - 1, base + i });
            }
            void face(std::initializer_list<Vec3> corners, const Vec3& n)
            {
                const Vec3 u = std::abs(n.y) > 0.99f ? Vec3{ 1, 0, 0 } : Vec3::cross({ 0, 1, 0 }, n).normalized();
                face(corners, n, u, Vec3::cross(u, n).y > 0.0f ? -Vec3::cross(u, n) : std::abs(n.y) > 0.99f ? Vec3{ 0, 0, -1 } : Vec3::cross(u, n));
            }
        };

        // A slab with holes: cells between all edges of the openings, filled or not
        void slab(Maker& m, const Vec3& size, std::span<const BlockOpening> openings)
        {
            const i32 thin = openings.empty() ? 2 : size.y <= size.z && size.y <= size.x ? 1 : size.x < size.z ? 0 : 2;
            const i32 across = thin == 0 ? 2 : 0, rise = thin == 1 ? 2 : 1;  // the two directions of the plane with the openings
            const f32 lowA = -size[across] * 0.5f, highA = size[across] * 0.5f, lowB = rise == 1 ? 0.0f : -size.z * 0.5f, highB = rise == 1 ? size.y : size.z * 0.5f;
            const f32 lowT = thin == 1 ? 0.0f : -size[thin] * 0.5f, highT = lowT + size[thin];
            std::vector<f32> as{ lowA, highA }, bs{ lowB, highB };
            for (const BlockOpening& o : openings)
            {
                for (const f32 a : { o.x - o.width * 0.5f, o.x + o.width * 0.5f }) if (a > lowA + 1e-3f && a < highA - 1e-3f) as.push_back(a);
                for (const f32 b : { o.y, o.y + o.height }) if (b > lowB + 1e-3f && b < highB - 1e-3f) bs.push_back(b);
            }
            const auto tidy = [](std::vector<f32>& v) { std::ranges::sort(v); v.erase(std::unique(v.begin(), v.end(), [](f32 a, f32 b) { return b - a < 1e-3f; }), v.end()); };
            tidy(as);
            tidy(bs);
            const i32 na = static_cast<i32>(as.size()) - 1, nb = static_cast<i32>(bs.size()) - 1;
            std::vector<u8> filled(static_cast<usize>(na) * nb, 1);
            for (i32 j = 0; j < nb; ++j) for (i32 i = 0; i < na; ++i)
            {
                const f32 a = (as[i] + as[i + 1]) * 0.5f, b = (bs[j] + bs[j + 1]) * 0.5f;
                for (const BlockOpening& o : openings) if (std::abs(a - o.x) < o.width * 0.5f && b > o.y && b < o.y + o.height) filled[static_cast<usize>(j) * na + i] = 0;
            }
            const auto full = [&](i32 i, i32 j) { return i >= 0 && j >= 0 && i < na && j < nb && filled[static_cast<usize>(j) * na + i]; };
            const auto at = [&](f32 a, f32 b, f32 t) { Vec3 p; p[across] = a; p[rise] = b; p[thin] = t; return p; };
            Vec3 ea{}, eb{}, et{};
            ea[across] = 1; eb[rise] = 1; et[thin] = 1;
            for (i32 j = 0; j < nb; ++j) for (i32 i = 0; i < na; ++i)
            {
                if (!full(i, j)) continue;
                const f32 a0 = as[i], a1 = as[i + 1], b0 = bs[j], b1 = bs[j + 1];
                m.face({ at(a0, b0, highT), at(a1, b0, highT), at(a1, b1, highT), at(a0, b1, highT) }, et);
                m.face({ at(a0, b0, lowT), at(a1, b0, lowT), at(a1, b1, lowT), at(a0, b1, lowT) }, -et);
                if (!full(i - 1, j)) m.face({ at(a0, b0, lowT), at(a0, b1, lowT), at(a0, b1, highT), at(a0, b0, highT) }, -ea);
                if (!full(i + 1, j)) m.face({ at(a1, b0, lowT), at(a1, b1, lowT), at(a1, b1, highT), at(a1, b0, highT) }, ea);
                if (!full(i, j - 1)) m.face({ at(a0, b0, lowT), at(a1, b0, lowT), at(a1, b0, highT), at(a0, b0, highT) }, -eb);
                if (!full(i, j + 1)) m.face({ at(a0, b1, lowT), at(a1, b1, lowT), at(a1, b1, highT), at(a0, b1, highT) }, eb);
            }
        }
    }

    MeshData blockMesh(const BlockComponent& block, std::span<const BlockOpening> openings)
    {
        Maker m;
        m.tile = (std::max)(block.tile, 0.01f);
        const Vec3 s = Vec3::max(block.size, Vec3(0.01f));
        const f32 x = s.x * 0.5f, z = s.z * 0.5f;
        switch (block.shape)
        {
        case BlockShape::Box: slab(m, s, openings); break;
        case BlockShape::Stairs:  // up towards +z
        {
            const i32 n = std::clamp(block.steps > 0 ? block.steps : static_cast<i32>(std::lround(s.y / 0.18f)), 1, 200);
            const f32 rise = s.y / static_cast<f32>(n), run = s.z / static_cast<f32>(n);
            for (i32 i = 0; i < n; ++i)
            {
                const f32 y0 = rise * static_cast<f32>(i), y1 = rise * static_cast<f32>(i + 1), z0 = -z + run * static_cast<f32>(i), z1 = z0 + run;
                m.face({ { -x, y0, z0 }, { x, y0, z0 }, { x, y1, z0 }, { -x, y1, z0 } }, { 0, 0, -1 });
                m.face({ { -x, y1, z0 }, { x, y1, z0 }, { x, y1, z1 }, { -x, y1, z1 } }, { 0, 1, 0 });
                m.face({ { -x, 0, z0 }, { -x, y1, z0 }, { -x, y1, z1 }, { -x, 0, z1 } }, { -1, 0, 0 });
                m.face({ { x, 0, z0 }, { x, y1, z0 }, { x, y1, z1 }, { x, 0, z1 } }, { 1, 0, 0 });
            }
            m.face({ { -x, 0, z }, { x, 0, z }, { x, s.y, z }, { -x, s.y, z } }, { 0, 0, 1 });
            m.face({ { -x, 0, -z }, { x, 0, -z }, { x, 0, z }, { -x, 0, z } }, { 0, -1, 0 });
            break;
        }
        case BlockShape::Ramp:  // up towards +z
            m.face({ { -x, 0, -z }, { x, 0, -z }, { x, s.y, z }, { -x, s.y, z } }, Vec3{ 0, s.z, -s.y }.normalized());
            m.face({ { -x, 0, -z }, { -x, s.y, z }, { -x, 0, z } }, { -1, 0, 0 });
            m.face({ { x, 0, -z }, { x, s.y, z }, { x, 0, z } }, { 1, 0, 0 });
            m.face({ { -x, 0, z }, { x, 0, z }, { x, s.y, z }, { -x, s.y, z } }, { 0, 0, 1 });
            m.face({ { -x, 0, -z }, { x, 0, -z }, { x, 0, z }, { -x, 0, z } }, { 0, -1, 0 });
            break;
        case BlockShape::Roof:  // the ridge along x
            m.face({ { -x, 0, -z }, { x, 0, -z }, { x, s.y, 0 }, { -x, s.y, 0 } }, Vec3{ 0, z, -s.y }.normalized());
            m.face({ { -x, 0, z }, { x, 0, z }, { x, s.y, 0 }, { -x, s.y, 0 } }, Vec3{ 0, z, s.y }.normalized());
            m.face({ { -x, 0, -z }, { -x, s.y, 0 }, { -x, 0, z } }, { -1, 0, 0 });
            m.face({ { x, 0, -z }, { x, s.y, 0 }, { x, 0, z } }, { 1, 0, 0 });
            m.face({ { -x, 0, -z }, { x, 0, -z }, { x, 0, z }, { -x, 0, z } }, { 0, -1, 0 });
            break;
        case BlockShape::Column:
        {
            const u32 n = static_cast<u32>(std::clamp(block.sides, 3, 96));
            const bool round_ = n > 9;
            const auto place = [&](u32 i, f32 y) { const f32 a = kTwoPi * static_cast<f32>(i % n) / static_cast<f32>(n); return Vec3{ std::cos(a) * x, y, std::sin(a) * z }; };
            const f32 around = kPi * (x + z);
            for (u32 i = 0; i < n; ++i)
            {
                const Vec3 a = place(i, 0), b = place(i + 1, 0), up{ 0, s.y, 0 }, flat = Vec3::cross(up, b - a).normalized() * (Vec3::dot(Vec3::cross(up, b - a), a + b) < 0 ? -1.0f : 1.0f);
                const u32 base = static_cast<u32>(m.mesh.vertices.size());
                m.face({ a, b, b + up, a + up }, flat);
                for (u32 k = 0; k < 4; ++k)
                {
                    Vertex& v = m.mesh.vertices[base + k];
                    v.uv = { around * static_cast<f32>(i + (k == 1 || k == 2)) / static_cast<f32>(n) / m.tile, -v.position.y / m.tile };
                    if (round_) v.normal = Vec3{ v.position.x / (x * x), 0, v.position.z / (z * z) }.normalized();
                }
                m.face({ Vec3{ 0, s.y, 0 }, a + up, b + up }, { 0, 1, 0 });
                m.face({ Vec3{}, a, b }, { 0, -1, 0 });
            }
            break;
        }
        }
        content::fixWindingToNormals(m.mesh);
        return std::move(m.mesh);
    }

    std::vector<BlockOpening> openingsOf(const Scene& scene, EntityId block)
    {
        std::vector<BlockOpening> out;
        const Vec3 size = scene.registry().get<BlockComponent>(block).size;
        const bool flat = size.y <= size.z && size.y <= size.x, side = !flat && size.x < size.z;
        for (const EntityId e : scene.childrenOf(block))
            if (const auto* o = scene.registry().tryGet<BlockOpeningComponent>(e))
            {
                const Vec3 p = scene.registry().get<TransformComponent>(e).position.toFloat();
                out.push_back({ side ? p.z : p.x, flat ? p.z - o->height * 0.5f : p.y, o->width, o->height });
            }
        return out;
    }

    MeshData splineMesh(const SplineCurve& curve, const SplineMeshComponent& how, const content::MeshAsset* piece, const GroundBelow& ground)
    {
        constexpr usize kMostVertices = 600'000;
        MeshData m;
        const f32 from = std::clamp(how.start, 0.0f, curve.length), to = (std::max)(curve.length - (std::max)(how.end, 0.0f), from), reach = to - from;
        if (curve.parts() == 0 || reach < 0.01f) return m;
        const auto carry = [&](Vec3 p, f32 above) { if (f32 h = 0.0f; ground && ground(p, h)) p.y = h + above; return p; };

        if (how.fill == SplineFill::Ribbon)
        {
            const f32 step = std::clamp(how.detail, 0.05f, 20.0f), tile = (std::max)(how.tile, 0.01f);
            const u32 rings = (std::min)(static_cast<u32>(std::ceil(reach / step)), 20000u) + 1, wide = ground ? std::clamp(static_cast<u32>(std::ceil(how.width / step)), 1u, 16u) + 1 : 2;
            const bool thick = how.thickness > 0.0f;
            const u32 across = wide + (thick ? 4 : 0);  // left and right side: two each
            m.vertices.reserve(static_cast<usize>(rings) * across);
            for (u32 r = 0; r < rings; ++r)
            {
                const f32 along_ = reach * static_cast<f32>(r) / static_cast<f32>(rings - 1);
                const SplineCurve::Point p = curve.at(curve.closed && r + 1 == rings && reach >= curve.length ? 0.0f : from + along_);
                const f32 half = how.width * p.width * 0.5f;
                const auto edge = [&](f32 side) { return carry(p.position + p.right * (side * half + how.offset.x) + p.up * how.offset.y, how.offset.y); };
                const auto put = [&](const Vec3& at, const Vec3& n, f32 u) {
                    Vertex v{};
                    v.position = at;
                    v.normal   = n;
                    v.uv       = { u, along_ / tile };
                    m.vertices.push_back(v); };
                for (u32 k = 0; k < wide; ++k)
                {
                    const f32 side = -1.0f + 2.0f * static_cast<f32>(k) / static_cast<f32>(wide - 1);
                    put(edge(side), p.up, how.stretch ? (side + 1.0f) * 0.5f : (side * half) / tile);
                }
                if (thick)
                    for (const f32 side : { -1.0f, 1.0f })
                    {
                        const Vec3 top = edge(side);
                        put(top, p.right * side, 0.0f);
                        put(top - p.up * how.thickness, p.right * side, how.thickness / tile);
                    }
            }
            const auto strip = [&](u32 a, u32 b) {
                for (u32 r = 0; r + 1 < rings; ++r)
                {
                    const u32 i = r * across;
                    m.indices.insert(m.indices.end(), { i + a, i + across + a, i + b, i + b, i + across + a, i + across + b });
                } };
            for (u32 k = 0; k + 1 < wide; ++k) strip(k, k + 1);
            if (thick) { strip(wide, wide + 1); strip(wide + 2, wide + 3); }
            if (ground)  // normals of the ground it lies on, from its neighbours
                for (u32 r = 0; r < rings; ++r) for (u32 k = 0; k < wide; ++k)
                {
                    const auto at = [&](u32 rr, u32 kk) { return m.vertices[static_cast<usize>(rr) * across + kk].position; };
                    const Vec3 a = at((std::min)(r + 1, rings - 1), k) - at(r ? r - 1 : 0, k), b = at(r, (std::min)(k + 1, wide - 1)) - at(r, k ? k - 1 : 0);
                    const Vec3 n = Vec3::cross(a, b);
                    if (n.lengthSq() > 1e-12f) m.vertices[static_cast<usize>(r) * across + k].normal = n.normalized() * (n.y < 0.0f ? -1.0f : 1.0f);
                }
        }
        else
        {
            if (!piece || piece->cpuVertices.empty()) return m;
            const Quat turn = Quat::fromEulerDegrees(how.turn);
            const Vec3 inverse{ 1.0f / how.scale.x, 1.0f / how.scale.y, 1.0f / how.scale.z };
            AABB box{};
            for (const Vertex& v : piece->cpuVertices) box.expand(turn.rotate(v.position * how.scale));
            const usize one = piece->cpuVertices.size();
            const f32 long_ = (std::max)(box.max.z - box.min.z, 1e-3f);
            const auto add = [&](auto&& place) {  // place(position and normal and tangent of the piece) -> moved ones
                const u32 base = static_cast<u32>(m.vertices.size());
                for (Vertex v : piece->cpuVertices)
                {
                    Vec3 t = turn.rotate((Vec3{ v.tangent.x, v.tangent.y, v.tangent.z } * how.scale).normalized());
                    v.position = turn.rotate(v.position * how.scale);
                    v.normal   = turn.rotate((v.normal * inverse).normalized());
                    place(v.position, v.normal, t);
                    v.tangent = Vec4(t, v.tangent.w);
                    m.vertices.push_back(v);
                }
                for (const u32 i : piece->cpuIndices) m.indices.push_back(base + i); };
            const u32 most = static_cast<u32>((std::max<usize>)(kMostVertices / one, 1));
            if (how.fill == SplineFill::Bend)
            {
                const f32 wanted = how.spacing > 0.0f ? how.spacing : long_;
                const u32 n = std::clamp(static_cast<u32>(std::lround(reach / wanted)), 1u, most);
                const f32 each = reach / static_cast<f32>(n);
                for (u32 i = 0; i < n; ++i)
                    add([&](Vec3& p, Vec3& nn, Vec3& t) {
                        const SplineCurve::Point c = curve.at(from + each * (static_cast<f32>(i) + (p.z - box.min.z) / long_));
                        const auto way = [&](const Vec3& v) { return c.right * v.x + c.up * v.y + c.forward * v.z; };
                        const Vec3 base = carry(c.position, 0.0f);
                        p  = base + c.right * (p.x + how.offset.x) + c.up * (p.y + how.offset.y);
                        nn = way({ nn.x, nn.y, nn.z * long_ / each }).normalized();
                        t  = way(t).normalized(); });
            }
            else
            {
                const f32 wanted = (std::max)(how.spacing > 0.0f ? how.spacing : long_, 0.01f);
                const u32 gaps = (std::max)(static_cast<u32>(std::lround(reach / wanted)), 1u), n = (std::min)(curve.closed ? gaps : gaps + 1, most);
                u32 rng = how.seed * 2654435761u + 1u;
                const auto chance = [&] { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return static_cast<f32>(rng & 0xFFFFFFu) / 8388607.5f - 1.0f; };
                for (u32 i = 0; i < n; ++i)
                {
                    const SplineCurve::Point c = curve.at(from + reach * static_cast<f32>(i) / static_cast<f32>(gaps) + how.offset.z);
                    Vec3 way = c.forward, up = c.up;
                    if (how.upright) { way.y = 0.0f; way = way.lengthSq() > 1e-6f ? way.normalized() : Vec3{ 0, 0, 1 }; up = { 0, 1, 0 }; }
                    const Quat q = along(way, up) * Quat::fromAxisAngle({ 0, 1, 0 }, chance() * how.turnChance * kDegToRad);
                    const f32 size = (std::max)(1.0f + chance() * how.scaleChance, 0.05f);
                    const Vec3 at = carry(c.position + c.right * how.offset.x + up * how.offset.y, how.offset.y);
                    add([&](Vec3& p, Vec3& nn, Vec3& t) { p = at + q.rotate(p * size); nn = q.rotate(nn); t = q.rotate(t); });
                }
            }
            return m;
        }
        content::fixWindingToNormals(m);
        content::computeTangents(m);
        return m;
    }

    // =================================================================================
    // The meshes of a scene
    // =================================================================================
    void BuildMeshes::update(Scene& scene, content::AssetDatabase& assets, bool editing)
    {
        const auto began = std::chrono::steady_clock::now();
        ++m_frame;
        m_used = 0;
        ecs::Registry& reg = scene.registry();
        std::vector<EntityId> todo;
        reg.each<BlockComponent>([&](EntityId e, const BlockComponent&) { todo.push_back(e); });
        reg.each<SplineMeshComponent>([&](EntityId e, const SplineMeshComponent&) { todo.push_back(e); });
        if (todo.empty()) { m_ms = 0.0; return; }
        const u64 groundNow = editing ? scene.revision() : 0;

        for (const EntityId e : todo)
        {
            ++m_used;
            const u64 uuid = scene.uuid(e);
            const BlockComponent* block = reg.tryGet<BlockComponent>(e);
            u64 hash = 0xB10C;
            const auto mix = [&](const auto& v) { hash = content::hashBytes(&v, sizeof(v), hash); };
            std::vector<BlockOpening> openings;
            SplineCurve curve;
            const SplineMeshComponent* sm = nullptr;
            const content::MeshAsset* piece = nullptr;
            EntityId spline = ecs::kNullEntity;
            bool grounded = false;
            if (block)
            {
                openings = openingsOf(scene, e);
                mix(block->shape); mix(block->size); mix(block->steps); mix(block->sides); mix(block->tile);
                for (const BlockOpening& o : openings) mix(o);
            }
            else
            {
                sm     = &reg.get<SplineMeshComponent>(e);
                spline = splineAbove(scene, e);
                if (spline != ecs::kNullEntity) curve = splineOf(scene, spline);
                piece  = assets.mesh(sm->mesh.id);
                for (const SplineCurve::Knot& k : curve.knots) { mix(k.place); mix(k.in); mix(k.out); mix(k.width); mix(k.roll); }
                mix(curve.closed); mix(sm->mesh.id); mix(piece ? piece->revision : 0ull);
                mix(sm->fill); mix(sm->width); mix(sm->thickness); mix(sm->detail); mix(sm->tile); mix(sm->stretch); mix(sm->spacing); mix(sm->offset); mix(sm->turn);
                mix(sm->scale); mix(sm->turnChance); mix(sm->scaleChance); mix(sm->upright); mix(sm->start); mix(sm->end); mix(sm->seed); mix(sm->onGround);
                grounded = sm->onGround && spline != ecs::kNullEntity;
                if (grounded) { mix(scene.transform(spline).worldPosition); mix(groundNow); }
                if (e != spline && spline != ecs::kNullEntity) { mix(scene.transform(e).position); mix(scene.transform(e).rotation); mix(scene.transform(e).scale); }
            }

            if (block)
            {
                auto at = m_shapeOf.find(hash);
                if (at == m_shapeOf.end())
                {
                    u32 free = static_cast<u32>(m_shapes.size());
                    for (u32 i = 0; i < m_shapes.size(); ++i) if (m_shapes[i].seen + 2 < m_frame) { free = i; break; }  // of blocks that are gone
                    if (free == m_shapes.size()) m_shapes.emplace_back();
                    else m_shapeOf.erase(m_shapes[free].hash);
                    Shape& s = m_shapes[free];
                    s.hash = hash;
                    at     = m_shapeOf.emplace(hash, free).first;
                    const std::string path = std::format("generated://building/block/{}", free);
                    const u64 id = content::AssetDatabase::idFromPath(path);
                    MeshData data = blockMesh(*block, openings);
                    ++m_made;
                    if (data.vertices.empty()) s.mesh = 0;
                    else s.mesh = assets.mesh(id) ? (assets.updateMesh(id, std::move(data), false) ? id : 0) : assets.addMesh(path, std::format("Block {}", free), std::move(data), false);
                }
                Shape& s = m_shapes[at->second];
                s.seen = m_frame;
                if (!reg.has<MeshRendererComponent>(e)) reg.emplace<MeshRendererComponent>(e);
                MeshRendererComponent& mr = reg.get<MeshRendererComponent>(e);
                if (mr.mesh.id != s.mesh) mr.mesh.id = s.mesh;
                continue;
            }

            auto it = m_of.find(uuid);
            if (it == m_of.end())
            {
                u32 at = static_cast<u32>(m_slots.size());
                for (u32 i = 0; i < m_slots.size(); ++i) if (m_slots[i].seen + 2 < m_frame) { at = i; break; }  // of an entity that is gone
                if (at == m_slots.size()) m_slots.emplace_back();
                else m_of.erase(m_slots[at].uuid);
                m_slots[at].uuid = uuid;
                m_slots[at].hash = m_slots[at].data = 0;
                it = m_of.emplace(uuid, at).first;
            }
            Slot& slot = m_slots[it->second];
            slot.seen = m_frame;
            if (!reg.has<MeshRendererComponent>(e)) reg.emplace<MeshRendererComponent>(e);
            MeshRendererComponent& mr = reg.get<MeshRendererComponent>(e);
            if (slot.hash != hash)
            {
                slot.hash = hash;
                MeshData data;
                {
                    GroundBelow ground;
                    std::unique_ptr<SurfaceRays> rays;
                    if (grounded && curve.parts() > 0)
                    {
                        const TransformComponent& t = scene.transform(spline);
                        AABB box{};
                        for (f32 d = 0.0f; d < curve.length + 1.0f; d += 1.0f) box.expand(t.world.transformVector(curve.at(d).position));
                        const f64 more = sm->width * 2.0 + 5.0;
                        std::vector<EntityId> without{ spline };  // nor what moves
                        reg.each<RigidBodyComponent>([&](EntityId m, const RigidBodyComponent&) { without.push_back(m); });
                        reg.each<SplineFollowerComponent>([&](EntityId m, const SplineFollowerComponent&) { without.push_back(m); });
                        rays = std::make_unique<SurfaceRays>(scene, t.worldPosition + DVec3(box.min) - DVec3{ more, 1000, more }, t.worldPosition + DVec3(box.max) + DVec3{ more, 1000, more }, without);
                        ground = [&rays, &t, inverse = t.world.withTranslation({}).inverse()](const Vec3& place, f32& height) {
                            SurfaceHit hit;
                            if (!rays->ground(t.worldPosition + DVec3(t.world.transformVector(place)), hit)) return false;
                            height = inverse.transformVector((hit.point - t.worldPosition).toFloat()).y;
                            return true; };
                    }
                    data = splineMesh(curve, *sm, piece, ground);
                    if (e != spline && !data.vertices.empty())  // from the space of the curve to its own
                    {
                        const TransformComponent &st = scene.transform(spline), &t = scene.transform(e);
                        const Mat4 to = st.world.withTranslation((st.worldPosition - t.worldPosition).toFloat()) * t.world.withTranslation({}).inverse();
                        for (Vertex& v : data.vertices)
                        {
                            v.position = to.transformPoint(v.position);
                            v.normal   = to.transformVector(v.normal).normalized();
                            v.tangent  = Vec4(to.transformVector({ v.tangent.x, v.tangent.y, v.tangent.z }).normalized(), v.tangent.w);
                        }
                    }
                }
                u64 now = content::hashBytes(data.vertices.data(), data.vertices.size() * sizeof(Vertex));
                now = content::hashBytes(data.indices.data(), data.indices.size() * sizeof(u32), now);
                if (data.vertices.empty()) slot.mesh = 0;
                else if (slot.mesh != 0 && slot.data == now) {}  // the ground changed elsewhere
                else
                {
                    const std::string path = std::format("generated://building/{}", it->second);
                    const u64 id = content::AssetDatabase::idFromPath(path);
                    slot.data = now;
                    ++m_made;
                    slot.mesh = assets.mesh(id) ? (assets.updateMesh(id, std::move(data), false) ? id : 0) : assets.addMesh(path, std::format("Built {}", it->second), std::move(data), false);
                }
            }
            if (mr.mesh.id != slot.mesh) mr.mesh.id = slot.mesh;
        }
        m_ms = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - began).count();
    }

    // =================================================================================
    // Self-test
    // =================================================================================
    std::string checkBuilding()
    {
        // ---- the curve ----
        {
            SplineCurve line;
            line.knots = { { { 0, 0, 0 } }, { { 0, 0, 4 } }, { { 0, 0, 10 } } };
            line.finish({});
            const Vec3 at = line.at(7.0f).position;
            if (std::abs(line.length - 10.0f) > 1e-3f || (at - Vec3{ 0, 0, 7 }).length() > 0.02f) return std::format("a straight curve: {:.3f} m long, 7 m at {:.3f}", line.length, at.z);
            SplineCurve ring;
            for (u32 i = 0; i < 12; ++i) ring.knots.push_back({ { 10.0f * std::cos(kTwoPi * i / 12.0f), 0, 10.0f * std::sin(kTwoPi * i / 12.0f) } });
            ring.closed = true;
            ring.finish({});
            f32 off = 0.0f, uneven = 0.0f, turned = 0.0f;
            Vec3 was = ring.at(0).position;
            for (u32 i = 1; i <= 200; ++i)
            {
                const SplineCurve::Point p = ring.at(ring.length * i / 200.0f);
                off    = (std::max)(off, std::abs(p.position.length() - 10.0f));
                uneven = (std::max)(uneven, std::abs((p.position - was).length() - ring.length / 200.0f));
                turned = (std::max)(turned, std::abs(Vec3::dot(p.forward, p.position.normalized())));
                was    = p.position;
            }
            if (std::abs(ring.length - kTwoPi * 10.0f) > 0.1f || off > 0.03f || uneven > 0.002f || turned > 0.02f) return std::format("a ring: {:.3f} m, {:.4f} off, uneven by {:.5f}, {:.4f} turned", ring.length, off, uneven, turned);
            if (std::abs(ring.nearest({ 20, 0, 0 })) > 0.05f && std::abs(ring.nearest({ 20, 0, 0 }) - ring.length) > 0.05f) return "the nearest point of a ring";
            const f32 quarter = ring.nearest({ 0, 3, 14 });
            if (std::abs(quarter - ring.length * 0.25f) > 0.05f) return std::format("a quarter of the ring is at {:.3f}", quarter);
            for (const Vec3& d : { Vec3{ 0, 0, 1 }, Vec3{ 1, 0, 0 }, Vec3{ 0.5f, 0.6f, -0.4f }.normalized() })
            {
                const Vec3 r = Vec3::cross({ 0, 1, 0 }, d).normalized(), u = Vec3::cross(d, r);
                const Quat q = along(d, u);
                if ((q.rotate({ 0, 0, 1 }) - d).length() > 1e-3f || (q.rotate({ 0, 1, 0 }) - u).length() > 1e-3f) return "a turn along a curve";
            }
        }

        // ---- meshes: closed, outwards, with the volume they should have ----
        const auto volumeOf = [](const MeshData& m, std::string& fault) {
            f64 v = 0.0;
            Vec3 area{};
            for (usize i = 0; i + 2 < m.indices.size(); i += 3)
            {
                const Vertex &a = m.vertices[m.indices[i]], &b = m.vertices[m.indices[i + 1]], &c = m.vertices[m.indices[i + 2]];
                const Vec3 n = Vec3::cross(b.position - a.position, c.position - a.position);
                area += n;
                v += static_cast<f64>(Vec3::dot(a.position, n)) / 6.0;
                if (Vec3::dot(n, a.normal) < 0.0f != Vec3::dot(Vec3::cross(m.vertices[m.indices[1]].position - m.vertices[m.indices[0]].position, m.vertices[m.indices[2]].position - m.vertices[m.indices[0]].position), m.vertices[m.indices[0]].normal) < 0.0f) fault = "a face looks inwards";
            }
            if (area.length() > 1e-2f) fault = std::format("not closed ({:.4f})", area.length());
            return std::abs(v);
        };
        struct Want { BlockComponent block; std::vector<BlockOpening> openings; f64 volume; const char* name; };
        std::vector<Want> wants;
        const auto want = [&](const char* name, BlockShape shape, const Vec3& size, f64 volume, std::vector<BlockOpening> openings = {}) {
            BlockComponent b{};
            b.shape = shape; b.size = size; b.steps = 10; b.sides = 6;
            wants.push_back({ b, std::move(openings), volume, name }); };
        want("box", BlockShape::Box, { 2, 3, 4 }, 24.0);
        want("wall with a door and a window", BlockShape::Box, { 6, 3, 0.2f }, (18.0 - 2.0 - 1.2) * 0.2, { { -1.5f, 0.0f, 1.0f, 2.0f }, { 1.5f, 1.0f, 1.2f, 1.0f } });
        want("wall the other way", BlockShape::Box, { 0.2f, 3, 6 }, (18.0 - 2.0) * 0.2, { { -1.5f, 0.0f, 1.0f, 2.0f } });
        want("floor with a hole", BlockShape::Box, { 6, 0.2f, 5 }, (30.0 - 2.0) * 0.2, { { 0.0f, -1.0f, 1.0f, 2.0f } });
        want("windows that overlap", BlockShape::Box, { 6, 3, 0.2f }, (18.0 - 1.75) * 0.2, { { 0.0f, 1.0f, 1.0f, 1.0f }, { 0.5f, 1.5f, 1.0f, 1.0f } });
        want("stairs", BlockShape::Stairs, { 1, 2, 3 }, 3.3);
        want("ramp", BlockShape::Ramp, { 1, 2, 3 }, 3.0);
        want("roof", BlockShape::Roof, { 5, 2, 3 }, 15.0);
        want("column", BlockShape::Column, { 2, 3, 2 }, 3.0 * 2.598076);
        for (const Want& w : wants)
        {
            const MeshData m = blockMesh(w.block, w.openings);
            std::string fault;
            const f64 v = volumeOf(m, fault);
            if (!fault.empty()) return std::format("{}: {}", w.name, fault);
            if (std::abs(v - w.volume) > 1e-3 * w.volume) return std::format("{}: {:.4f} m3 in place of {:.4f}", w.name, v, w.volume);
        }

        // ---- along a curve ----
        content::MeshAsset cube;
        {
            MeshData d = content::primitives::cube();
            cube.cpuVertices = d.vertices;
            cube.cpuIndices  = d.indices;
            for (const Vertex& v : d.vertices) cube.bounds.expand(v.position);
        }
        SplineCurve bend;
        for (u32 i = 0; i <= 6; ++i) bend.knots.push_back({ { 10.0f * std::sin(kHalfPi * i / 6.0f), 0, 10.0f * std::cos(kHalfPi * i / 6.0f) } });
        bend.finish({});
        SplineMeshComponent how{};
        how.fill    = SplineFill::Bend;
        how.spacing = 0.5f;
        std::string fault;
        const MeshData rail = splineMesh(bend, how, &cube, {});
        if (const f64 v = volumeOf(rail, fault); !fault.empty() || std::abs(v - bend.length) > 0.02 * bend.length) return std::format("a bent rail: {:.3f} m3 on {:.3f} m {}", v, bend.length, fault);
        how.fill    = SplineFill::Copies;
        how.spacing = 2.0f;
        const MeshData posts = splineMesh(bend, how, &cube, {});
        if (posts.vertices.size() != cube.cpuVertices.size() * 9) return std::format("{} posts on {:.2f} m", posts.vertices.size() / cube.cpuVertices.size(), bend.length);
        how.fill  = SplineFill::Ribbon;
        how.width = 3.0f;
        how.thickness = 0.0f;
        const MeshData road = splineMesh(bend, how, nullptr, [](const Vec3& p, f32& h) { h = p.x * 0.1f; return true; });
        f64 area = 0.0;
        for (usize i = 0; i + 2 < road.indices.size(); i += 3)
        {
            const Vertex &a = road.vertices[road.indices[i]], &b = road.vertices[road.indices[i + 1]], &c = road.vertices[road.indices[i + 2]];
            area += Vec3::cross(b.position - a.position, c.position - a.position).length() * 0.5;
            if (std::abs(a.position.y - a.position.x * 0.1f - how.offset.y) > 1e-3f || a.normal.y < 0.98f) return "a road does not lie on the ground";
        }
        if (std::abs(area - bend.length * 3.0 * 1.005) > 0.3) return std::format("a road covers {:.2f} m2 at {:.2f} m", area, bend.length);

        // ---- rays and followers in a scene ----
        Scene s;
        s.setMeshes([&](u64) { return &cube; });
        const EntityId box = s.createEntity("Box"), under = s.createEntity("Under", box);
        s.transform(box).position = { 100000.0, 1.0, 5.0 };
        s.transform(box).scale    = { 2, 1, 2 };
        s.transform(box).rotation = Quat::fromEulerDegrees({ 0, 45, 0 });
        s.registry().emplace<MeshRendererComponent>(box).mesh.id = 1;
        s.registry().emplace<MeshRendererComponent>(under).mesh.id = 1;
        s.transform(under).position = { 0, 3, 0 };
        s.updateTransforms();
        SurfaceHit hit;
        const SurfaceRays all(s);
        if (!all.cast({ 100000.3, 9, 5.2 }, { 0, -1, 0 }, 100, hit) || hit.entity != under || std::abs(hit.point.y - 4.5) > 1e-3 || hit.normal.y < 0.999f) return "a ray from above";
        if (all.cast({ 100000.3, 9, 5.2 }, { 0, -1, 0 }, 4.4f, hit)) return "a ray that is too short";
        if (!all.ground({ 100000.3, 1.0, 5.2 }, hit) || std::abs(hit.point.y - 1.5) > 1e-3 || !all.ground({ 100000.3, 4.1, 5.2 }, hit) || std::abs(hit.point.y - 4.5) > 1e-3) return "the ground closest to a place";
        const EntityId without[] = { under };
        const SurfaceRays fewer(s, without);
        if (!fewer.cast({ 100000.3, 9, 5.2 }, { 0, -1, 0 }, 100, hit) || hit.entity != box || std::abs(hit.point.y - 1.5) > 1e-3) return "a ray without the upper box";
        if (!fewer.cast({ 100000.0, 1, 15 }, { 0, 0, -1 }, 100, hit) || std::abs(hit.point.z - (5.0 + std::sqrt(2.0))) > 2e-2 || std::abs(hit.normal.y) > 1e-3f) return std::format("a ray from the side: z {:.3f}", hit.point.z);

        const EntityId way = s.createEntity("Way"), cart = s.createEntity("Cart");
        s.registry().emplace<SplineComponent>(way);
        s.transform(way).position = { 5, 0, 0 };
        for (u32 i = 0; i < 3; ++i) { const EntityId p = s.createEntity("Point", way); s.transform(p).position = { 0, 0, 5.0 * i }; s.registry().emplace<SplinePointComponent>(p); }
        SplineFollowerComponent& f = s.registry().emplace<SplineFollowerComponent>(cart);
        f.spline.uuid = s.uuid(way);
        f.speed       = 4.0f;
        f.atEnd       = SplineEnd::Return;
        s.updateTransforms();
        for (u32 i = 0; i < 180; ++i) updateSplineFollowers(s, 1.0f / 60.0f);  // 12 m on a way of 10
        const DVec3 at = s.transform(cart).position;
        if ((at - DVec3{ 5, 0, 8 }).length() > 0.05 || !f.back) return std::format("a cart stands at {:.2f}, {:.2f}", at.x, at.z);
        return {};
    }
}
