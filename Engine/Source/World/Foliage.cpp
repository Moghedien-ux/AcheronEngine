#include <Acheron/World/Foliage.h>
#include <Acheron/World/Building.h>
#include <Acheron/World/Terrain.h>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace acheron::world
{
    using namespace content;

    namespace
    {
        u32 xorshift(u32& s)
        {
            s ^= s << 13; s ^= s >> 17; s ^= s << 5;
            return s;
        }
        f32 rand01(u32& s) { return static_cast<f32>(xorshift(s) & 0xFFFFFFu) / 16777215.0f; }

        MeshData makeGrassClump()
        {
            MeshData m{};
            constexpr u32 kBlades = 7;
            u32 rng = 0x1234567u;
            for (u32 b = 0; b < kBlades; ++b)
            {
                const f32 ang = (static_cast<f32>(b) / kBlades) * kTwoPi + rand01(rng) * 0.4f;
                const f32 r = 0.06f + rand01(rng) * 0.16f;
                const f32 cx = std::cos(ang) * r, cz = std::sin(ang) * r;
                const f32 h = 0.45f + rand01(rng) * 0.40f;
                const f32 w = 0.055f;
                const f32 lean = 0.14f + rand01(rng) * 0.12f;
                const Vec3 side{ -std::sin(ang), 0, std::cos(ang) };
                const Vec3 out{ std::cos(ang), 0, std::sin(ang) };

                const u32 base = static_cast<u32>(m.vertices.size());
                // Double-sided tapered 3-segment blade with upward-biased normals (lush backlit look)
                for (u32 seg = 0; seg <= 3; ++seg)
                {
                    const f32 t = static_cast<f32>(seg) / 3.0f;
                    const f32 bw = w * (1.0f - t * 0.85f);
                    const Vec3 c = Vec3{ cx, t * h, cz } + out * (t * t * lean);
                    const Vec3 n = (Vec3{ 0, 1.0f, 0 } + out * 0.35f).normalized();
                    Vertex vL{}, vR{};
                    vL.position = c - side * bw; vL.normal = n; vL.uv = { 0.0f, 1.0f - t };
                    vR.position = c + side * bw; vR.normal = n; vR.uv = { 1.0f, 1.0f - t };
                    m.vertices.push_back(vL);
                    m.vertices.push_back(vR);
                }
                for (u32 seg = 0; seg < 3; ++seg)
                {
                    const u32 a = base + seg * 2;
                    // Front & back faces so blades are visible from every angle
                    m.indices.insert(m.indices.end(), { a, a + 2, a + 1, a + 1, a + 2, a + 3 });
                    m.indices.insert(m.indices.end(), { a, a + 1, a + 2, a + 1, a + 3, a + 2 });
                }
            }
            computeTangents(m);
            return m;
        }

        MeshData makePineTree()
        {
            MeshData m{};
            auto addConeTier = [&](f32 y0, f32 y1, f32 r0, f32 r1, u32 segs) {
                const u32 base = static_cast<u32>(m.vertices.size());
                for (u32 i = 0; i <= segs; ++i)
                {
                    const f32 u = static_cast<f32>(i) / segs;
                    const f32 a = u * kTwoPi;
                    const f32 ca = std::cos(a), sa = std::sin(a);
                    const Vec3 n = Vec3(ca, 0.45f, sa).normalized();
                    Vertex v0{}, v1{};
                    v0.position = { ca * r0, y0, sa * r0 }; v0.normal = n; v0.uv = { u, 1.0f };
                    v1.position = { ca * r1, y1, sa * r1 }; v1.normal = n; v1.uv = { u, 0.0f };
                    m.vertices.push_back(v0);
                    m.vertices.push_back(v1);
                }
                for (u32 i = 0; i < segs; ++i)
                {
                    const u32 k = base + i * 2;
                    m.indices.insert(m.indices.end(), { k, k + 1, k + 2, k + 2, k + 1, k + 3 });
                }
            };
            addConeTier(0.0f, 1.3f, 0.22f, 0.14f, 10);   // trunk
            addConeTier(1.0f, 2.7f, 1.45f, 0.25f, 12);   // lower boughs
            addConeTier(2.1f, 3.8f, 1.15f, 0.18f, 12);   // mid boughs
            addConeTier(3.2f, 4.8f, 0.80f, 0.02f, 12);   // crown
            fixWindingToNormals(m);
            computeTangents(m);
            return m;
        }

        MeshData makeBush()
        {
            MeshData m = primitives::sphere(14, 10);
            for (Vertex& v : m.vertices)
            {
                const f32 bump = 1.0f + 0.18f * std::sin(v.position.x * 9.0f) * std::cos(v.position.z * 9.0f);
                v.position = { v.position.x * 1.4f * bump, (v.position.y + 0.42f) * 0.95f * bump, v.position.z * 1.4f * bump };
                v.normal = (v.position - Vec3{ 0, 0.2f, 0 }).normalized();
            }
            fixWindingToNormals(m);
            computeTangents(m);
            return m;
        }

        MeshData makeBoulder()
        {
            MeshData m = primitives::sphere(14, 10);
            for (Vertex& v : m.vertices)
            {
                const f32 d = 1.0f + 0.22f * std::sin(v.position.x * 6.5f + 0.7f) * std::sin(v.position.y * 5.2f)
                                   + 0.14f * std::cos(v.position.z * 7.1f);
                v.position = { v.position.x * 1.3f * d, (v.position.y + 0.35f) * 0.85f * d, v.position.z * 1.15f * d };
            }
            computeNormals(m);
            fixWindingToNormals(m);
            computeTangents(m);
            return m;
        }

        // T12.3: a stone worn by water. Soft large shape, a few flat faces, fine pits. About 5000 triangles.
        MeshData makeRiverRock()
        {
            MeshData m = primitives::sphere(64, 40);
            const auto hash = [](i32 x, i32 y, i32 z) {
                u32 h = static_cast<u32>(x) * 73856093u ^ static_cast<u32>(y) * 19349663u ^ static_cast<u32>(z) * 83492791u;
                h = (h ^ (h >> 13)) * 1274126177u;
                return static_cast<f32>((h ^ (h >> 16)) & 0xFFFFu) / 65535.0f;
            };
            const auto noise = [&](Vec3 p) {
                const i32 x = static_cast<i32>(std::floor(p.x)), y = static_cast<i32>(std::floor(p.y)), z = static_cast<i32>(std::floor(p.z));
                const auto ease = [](f32 t) { return t * t * (3.0f - 2.0f * t); };
                const f32 u = ease(p.x - static_cast<f32>(x)), v = ease(p.y - static_cast<f32>(y)), w = ease(p.z - static_cast<f32>(z));
                f32 sum = 0.0f;
                for (i32 c = 0; c < 8; ++c)
                    sum += hash(x + (c & 1), y + ((c >> 1) & 1), z + (c >> 2)) * ((c & 1) ? u : 1.0f - u) * ((c & 2) ? v : 1.0f - v) * ((c & 4) ? w : 1.0f - w);
                return sum * 2.0f - 1.0f;
            };
            const Vec4 faces[7] = { { 0.8f, 0.5f, 0.3f, 0.80f }, { -0.7f, 0.6f, 0.4f, 0.84f }, { 0.1f, 0.97f, -0.2f, 0.78f }, { 0.3f, 0.2f, -0.93f, 0.82f },
                                    { -0.5f, 0.1f, -0.85f, 0.86f }, { -0.2f, 0.3f, 0.93f, 0.80f }, { 0.9f, -0.1f, -0.4f, 0.88f } };
            for (Vertex& v : m.vertices)
            {
                const Vec3 n = v.position.normalized();
                f32 r = 1.0f;
                for (const Vec4& f : faces)       // planes cut the ball, with a rounded edge
                {
                    const f32 along = Vec3::dot(n, Vec3{ f.x, f.y, f.z }.normalized());
                    if (along > 0.2f) { const f32 cut = f.w / along, h = std::clamp(0.5f + 0.5f * (cut - r) / 0.10f, 0.0f, 1.0f); r = cut + (r - cut) * h - 0.10f * h * (1.0f - h); }
                }
                r += 0.085f * noise(n * 2.1f + Vec3{ 7.3f, 1.9f, 4.1f }) + 0.035f * noise(n * 5.3f) + 0.014f * noise(n * 13.0f) + 0.006f * noise(n * 27.0f);
                v.position = { n.x * r * 0.65f, (n.y * r + 0.7f) * 0.42f, n.z * r * 0.58f };
            }
            computeNormals(m);
            fixWindingToNormals(m);
            computeTangents(m);
            return m;
        }

        u64 foliageHash(const FoliageComponent& fc)
        {
            u64 h = gfx::hashCombine(fc.mesh.id, fc.instanceCount);
            h = gfx::hashCombine(h, fc.seed);
            h = gfx::hashCombine(h, fc.alignToNormal ? 1u : 0u);
            f32 vals[6] = { fc.scatterRadius, fc.minScale, fc.maxScale, fc.maxSlopeDegrees, fc.minHeight, fc.maxHeight };
            for (f32 v : vals) { u32 b = 0; std::memcpy(&b, &v, 4); h = gfx::hashCombine(h, b); }
            return h;
        }
    }

    namespace
    {
        struct StoredPlant { Vec3 place; u16 turn, size; i16 upX, upZ; };  // size in 1/1000, `up` leans it
        static_assert(sizeof(StoredPlant) == 20);

        void readPlants(FoliageComponent& fc)
        {
            const auto value = [](char c) -> u32 { return c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62u : c == '/' ? 63u : 0u; };
            std::vector<u8> bytes;
            bytes.reserve(fc.places.size() / 4 * 3);
            for (usize i = 0; i + 4 <= fc.places.size(); i += 4)
            {
                const u32 v = (value(fc.places[i]) << 18) | (value(fc.places[i + 1]) << 12) | (value(fc.places[i + 2]) << 6) | value(fc.places[i + 3]);
                bytes.push_back(static_cast<u8>(v >> 16));
                if (fc.places[i + 2] != '=') bytes.push_back(static_cast<u8>(v >> 8));
                if (fc.places[i + 3] != '=') bytes.push_back(static_cast<u8>(v));
            }
            fc.instanceWorlds.clear();
            for (usize i = 0; i + sizeof(StoredPlant) <= bytes.size() && fc.instanceWorlds.size() < kMaxFoliageInstances; i += sizeof(StoredPlant))
            {
                StoredPlant p;
                std::memcpy(&p, bytes.data() + i, sizeof(p));
                if (!std::isfinite(p.place.x + p.place.y + p.place.z)) continue;
                Quat turn = Quat::fromAxisAngle({ 0, 1, 0 }, static_cast<f32>(p.turn) / 65536.0f * kTwoPi);
                const f32 ux = static_cast<f32>(p.upX) / 32767.0f, uz = static_cast<f32>(p.upZ) / 32767.0f;
                const Vec3 up{ ux, std::sqrt((std::max)(1.0f - ux * ux - uz * uz, 0.0f)), uz };
                if (const Vec3 axis = Vec3::cross({ 0, 1, 0 }, up); axis.lengthSq() > 1e-10f) turn = (Quat::fromAxisAngle(axis.normalized(), std::acos(std::clamp(up.y, -1.0f, 1.0f))) * turn).normalized();
                const f32 size = static_cast<f32>(p.size) * 0.001f;
                fc.instanceWorlds.push_back(Mat4::trs(p.place, turn, { size, size, size }));
            }
        }
    }

    BuiltinFoliageIds registerBuiltinFoliage(AssetDatabase& assets)
    {
        BuiltinFoliageIds ids{};
        ids.grassMesh   = assets.addMesh("builtin://mesh/grass_clump", "Grass Clump", makeGrassClump(), false);
        ids.pineMesh    = assets.addMesh("builtin://mesh/pine_tree", "Pine Tree", makePineTree(), true);
        ids.bushMesh    = assets.addMesh("builtin://mesh/bush", "Shrub Bush", makeBush(), false);
        ids.boulderMesh = assets.addMesh("builtin://mesh/boulder", "Mossy Boulder", makeBoulder(), false);

        (void)assets.addMesh("builtin://mesh/river_rock", "River Rock", makeRiverRock(), false);

        auto mat = [&](const char* name, Vec3 col, f32 rough, u32 flags) {
            MaterialAsset ma{};
            ma.name      = name;
            ma.baseColor = col;
            ma.metallic  = 0.0f;
            ma.roughness = rough;
            ma.flags     = flags;
            return assets.addMaterial(std::string("builtin://material/") + name, std::move(ma));
        };
        ids.grassMaterial = mat("Grass Foliage", { 0.22f, 0.48f, 0.14f }, 0.72f, 2u);
        {
            // T11.4: thin blades that glow when the sun is behind them. The Grass component brings its own colours.
            MaterialAsset ma{};
            ma.name             = "Grass Blades";
            ma.baseColor        = { 0.23f, 0.34f, 0.075f };
            ma.metallic         = 0.0f;
            ma.roughness        = 0.45f;
            ma.shadingModel     = ShadingModel::TwoSidedFoliage;
            ma.subsurfaceColor  = { 0.42f, 0.55f, 0.12f };
            ma.subsurfaceRadius = 0.8f;
            (void)assets.addMaterial("builtin://material/Grass Blades", std::move(ma));
        }
        ids.pineMaterial  = mat("Pine Foliage",  { 0.13f, 0.31f, 0.14f }, 0.78f, 2u);
        ids.rockMaterial  = mat("Mossy Rock",    { 0.36f, 0.37f, 0.33f }, 0.88f, 0u);
        (void)mat("River Rock", { 0.135f, 0.128f, 0.115f }, 0.62f, 0u);
        return ids;
    }

    void updateSceneFoliage(Scene& scene)
    {
        scene.registry().each<FoliageComponent, TransformComponent>([&](ecs::EntityId, FoliageComponent& fc, TransformComponent& tr) {
            if (fc.painted)  // T25.3
            {
                if (fc.instanceOrigin != tr.worldPosition) { fc.instanceOrigin = tr.worldPosition; ++fc.revision; }
                fc.generatedHash = 0;
                if (!fc.dirty) { if (fc.places.empty() && !fc.instanceWorlds.empty()) storePlants(fc); return; }  // scattered ones that are painted from now on
                fc.dirty = false;
                readPlants(fc);
                ++fc.revision;
                return;
            }
            const u64 h = foliageHash(fc);
            if (!fc.dirty && fc.generatedHash == h) return;

            fc.instanceWorlds.clear();
            const u32 count = (std::min)(fc.instanceCount, kMaxFoliageInstances);
            fc.instanceWorlds.reserve(count);

            const DVec3 center = tr.worldPosition;  // T10.1: instances are stored relative to it
            fc.instanceOrigin = center;
            const f32 minNormalY = std::cos(std::clamp(fc.maxSlopeDegrees, 0.0f, 89.0f) * kDegToRad);
            u32 rng = fc.seed ? fc.seed : 1337u;

            for (u32 i = 0; i < count; ++i)
            {
                const f32 ang = rand01(rng) * kTwoPi;
                const f32 rad = std::sqrt(rand01(rng)) * fc.scatterRadius;
                const f32 ox  = std::cos(ang) * rad;
                const f32 oz  = std::sin(ang) * rad;

                f32 wy = static_cast<f32>(center.y);
                Vec3 n{ 0, 1, 0 };
                (void)sampleSceneTerrain(scene, center.x + ox, center.z + oz, wy, n);
                if (wy < fc.minHeight || wy > fc.maxHeight) continue;
                if (n.y < minNormalY) continue;

                const f32 yaw = rand01(rng) * kTwoPi;
                const f32 sc  = fc.minScale + (fc.maxScale - fc.minScale) * rand01(rng);
                Quat rot = Quat::fromAxisAngle({ 0, 1, 0 }, yaw);
                if (fc.alignToNormal && n.y < 0.9995f)
                {
                    const Vec3 axis = Vec3::cross({ 0, 1, 0 }, n);
                    if (axis.lengthSq() > 1e-6f)
                    {
                        const f32 tilt = std::acos(std::clamp(n.y, -1.0f, 1.0f)) * 0.65f;
                        rot = (Quat::fromAxisAngle(axis.normalized(), tilt) * rot).normalized();
                    }
                }
                fc.instanceWorlds.push_back(Mat4::trs({ ox, static_cast<f32>(wy - center.y), oz }, rot, { sc, sc, sc }));
            }
            fc.generatedHash = h;
            ++fc.revision;
            fc.dirty = false;
        });
    }

    u32 paintPlants(FoliageComponent& fc, const SurfaceRays* rays, const PlantBrush& brush, u32& chance)
    {
        const Vec3 centre = (brush.at - fc.instanceOrigin).toFloat();
        if (brush.erase)
        {
            const usize gone = std::erase_if(fc.instanceWorlds, [&](const Mat4& m) { return (m.getTranslation() - centre).lengthSq() <= brush.radius * brush.radius; });
            if (gone) ++fc.revision;
            return static_cast<u32>(gone);
        }
        if (!rays) return 0;
        std::vector<Vec3> near_;  // those that a new one could be too close to
        const f32 around = brush.radius + brush.spacing;
        for (const Mat4& m : fc.instanceWorlds) if (const Vec3 p = m.getTranslation(); (p - centre).lengthSq() < around * around) near_.push_back(p);
        const f32 minNormalY = std::cos(std::clamp(fc.maxSlopeDegrees, 0.0f, 180.0f) * kDegToRad);
        const Vec3 side = Vec3::cross(brush.normal, std::abs(brush.normal.y) < 0.9f ? Vec3{ 0, 1, 0 } : Vec3{ 1, 0, 0 }).normalized(), other = Vec3::cross(brush.normal, side);
        chance = chance ? chance : 0x51A7F00Du;
        u32 made = 0;
        for (u32 i = 0; i < brush.tries && fc.instanceWorlds.size() < kMaxFoliageInstances; ++i)
        {
            const f32 a = rand01(chance) * kTwoPi, r = std::sqrt(rand01(chance)) * brush.radius;
            SurfaceHit hit;
            const f32 above = brush.radius + 1.0f;
            if (!rays->cast(brush.at + DVec3((side * std::cos(a) + other * std::sin(a)) * r + brush.normal * above), -brush.normal, above * 2.0f, hit)) continue;
            if (hit.normal.y < minNormalY) continue;
            const Vec3 p = (hit.point - fc.instanceOrigin).toFloat();
            if (std::ranges::any_of(near_, [&](const Vec3& n) { return (n - p).lengthSq() < brush.spacing * brush.spacing; })) continue;
            Quat turn = Quat::fromAxisAngle({ 0, 1, 0 }, rand01(chance) * kTwoPi);
            if (fc.alignToNormal)
                if (const Vec3 axis = Vec3::cross({ 0, 1, 0 }, hit.normal); axis.lengthSq() > 1e-8f)
                    turn = (Quat::fromAxisAngle(axis.normalized(), std::acos(std::clamp(hit.normal.y, -1.0f, 1.0f))) * turn).normalized();
            const f32 size = fc.minScale + (fc.maxScale - fc.minScale) * rand01(chance);
            fc.instanceWorlds.push_back(Mat4::trs(p, turn, { size, size, size }));
            near_.push_back(p);
            ++made;
        }
        if (made) ++fc.revision;
        return made;
    }

    void storePlants(FoliageComponent& fc)
    {
        std::vector<u8> bytes(fc.instanceWorlds.size() * sizeof(StoredPlant));
        for (usize i = 0; i < fc.instanceWorlds.size(); ++i)
        {
            const Mat4& m = fc.instanceWorlds[i];
            const Vec3 x = m.transformVector({ 1, 0, 0 }), y = m.transformVector({ 0, 1, 0 });
            const f32 size = y.length();
            const Vec3 up = y / (std::max)(size, 1e-6f);
            StoredPlant p{ m.getTranslation(), 0, static_cast<u16>(std::clamp(size * 1000.0f, 1.0f, 65535.0f) + 0.5f), static_cast<i16>(std::lround(up.x * 32767.0f)), static_cast<i16>(std::lround(up.z * 32767.0f)) };
            // The turn is what is left when the lean is taken back
            Vec3 flat = x;
            if (const Vec3 axis = Vec3::cross(up, { 0, 1, 0 }); axis.lengthSq() > 1e-10f) flat = Quat::fromAxisAngle(axis.normalized(), std::acos(std::clamp(up.y, -1.0f, 1.0f))).rotate(x);
            const f32 turn = std::atan2(-flat.z, flat.x) / kTwoPi;
            p.turn = static_cast<u16>(static_cast<i32>(std::lround((turn - std::floor(turn)) * 65536.0f)) & 0xFFFF);
            std::memcpy(bytes.data() + i * sizeof(StoredPlant), &p, sizeof(p));
        }
        static constexpr char kLetters[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        fc.places.clear();
        fc.places.reserve((bytes.size() + 2) / 3 * 4);
        for (usize i = 0; i < bytes.size(); i += 3)
        {
            const u32 n = static_cast<u32>((std::min)(bytes.size() - i, usize{ 3 }));
            const u32 v = (bytes[i] << 16) | ((n > 1 ? bytes[i + 1] : 0u) << 8) | (n > 2 ? bytes[i + 2] : 0u);
            for (u32 k = 0; k < 4; ++k) fc.places.push_back(k <= n ? kLetters[(v >> (18 - 6 * k)) & 63] : '=');
        }
        fc.painted = true;
        fc.dirty   = false;
    }

    void nearPlantTrunks(const Scene& scene, const DVec3& at, f32 reach, std::vector<Scene::Trunk>& out)
    {
        scene.registry().each<FoliageComponent>([&](ecs::EntityId, const FoliageComponent& fc) {
            if (!fc.painted || fc.trunkRadius <= 0.0f) return;
            const Vec3 eye = (at - fc.instanceOrigin).toFloat();
            for (const Mat4& m : fc.instanceWorlds)
            {
                const Vec3 p = m.getTranslation(), d = p - eye;
                if (d.x * d.x + d.z * d.z > reach * reach || std::abs(d.y) > reach + 30.0f) continue;
                const f32 size = m.transformVector({ 0, 1, 0 }).length();
                out.push_back({ fc.instanceOrigin + DVec3(p), fc.trunkRadius * size, fc.trunkHeight * size });
            }
        });
    }

    std::string checkPlants()
    {
        content::MeshAsset cube;
        const MeshData d = primitives::cube();
        cube.cpuVertices = d.vertices;
        cube.cpuIndices  = d.indices;
        for (const Vertex& v : d.vertices) cube.bounds.expand(v.position);
        Scene s;
        s.setMeshes([&](u64) { return &cube; });
        for (const f32 lean : { 0.0f, 30.0f })  // flat ground and a slope beside it
        {
            const EntityId g = s.createEntity("Ground");
            s.transform(g).position = { lean > 0.0f ? 30.0 : 0.0, 0.0, 50000.0 };
            s.transform(g).scale    = { 20, 1, 20 };
            s.transform(g).rotation = Quat::fromEulerDegrees({ 0, 0, lean });
            s.registry().emplace<MeshRendererComponent>(g).mesh.id = 1;
        }
        const EntityId wood = s.createEntity("Wood");
        s.transform(wood).position = { 1, 0, 50001.0 };
        s.updateTransforms();
        FoliageComponent& fc = s.registry().emplace<FoliageComponent>(wood);
        fc.painted     = true;
        fc.trunkRadius = 0.2f;
        updateSceneFoliage(s);
        const SurfaceRays rays(s);
        u32 chance = 7;
        PlantBrush brush{ { 0, 0.5, 50000.0 } };
        brush.radius = 5.0f;
        brush.spacing = 1.0f;
        for (u32 i = 0; i < 200; ++i) (void)paintPlants(fc, &rays, brush, chance);
        const usize flat = fc.instanceWorlds.size();
        if (flat < 45 || flat > 75) return std::format("{} plants in a circle of 5 m, 1 m apart", flat);  // random, tightest packing by chance: about 0.7 of the area in discs of 1 m
        brush.at = { 30, 0.577, 50000.0 };
        brush.normal = Quat::fromEulerDegrees({ 0, 0, 30 }).rotate({ 0, 1, 0 });
        for (u32 i = 0; i < 50; ++i) (void)paintPlants(fc, &rays, brush, chance);
        const usize all = fc.instanceWorlds.size();
        if (all < flat + 30) return std::format("{} plants on a slope", all - flat);
        if (Vec3::dot(fc.instanceWorlds.back().transformVector({ 0, 1, 0 }).normalized(), brush.normal) < 0.9999f) return "plants do not lean with the slope";
        for (usize i = 0; i < all; ++i) for (usize k = 0; k < i; ++k)
            if ((fc.instanceWorlds[i].getTranslation() - fc.instanceWorlds[k].getTranslation()).length() < 0.999f) return "two plants are too close";

        storePlants(fc);
        const std::vector<Mat4> was = fc.instanceWorlds;
        fc.instanceWorlds.clear();
        fc.dirty = true;
        updateSceneFoliage(s);
        if (fc.instanceWorlds.size() != all) return std::format("{} of {} plants came back", fc.instanceWorlds.size(), all);
        for (usize i = 0; i < all; ++i)
            for (const Vec3& p : { Vec3{ 0, 0, 0 }, Vec3{ 1, 0, 0 }, Vec3{ 0, 1, 0 }, Vec3{ 0, 0, 1 } })
                if (const f32 off = (was[i].transformPoint(p) - fc.instanceWorlds[i].transformPoint(p)).length(); off > 2e-3f) return std::format("a plant is {:.4f} m off after loading", off);

        std::vector<Scene::Trunk> trunks;
        nearPlantTrunks(s, { 0, 0, 50000.0 }, 8.0f, trunks);
        if (trunks.size() != flat || std::abs(trunks[0].base.y - 0.5) > 1e-3) return std::format("{} trunks near by", trunks.size());
        brush.at     = { 0, 0.5, 50000.0 };
        brush.radius = 6.0f;
        brush.erase  = true;
        if (paintPlants(fc, nullptr, brush, chance) != flat) return "the eraser";
        return {};
    }
}
